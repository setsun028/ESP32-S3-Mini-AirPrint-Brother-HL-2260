#include "firmware_update.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_app_format.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "local_config.h"
#include "mbedtls/constant_time.h"
#include "mbedtls/sha256.h"
#include "nvs.h"

#define IMAGE_PREFIX "s3mini-xp58ts-"
#define OTA_BLOCK_SIZE 4096
#define UPLOAD_DEADLINE_US (150LL * 1000000)
#define DESC_OFFSET (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t))

static const char *TAG = "firmware_update";
static atomic_bool s_active;
static atomic_bool s_pending;
static bool (*s_net)(esp_netif_ip_info_t *info);
static bool (*s_busy)(void);
static unsigned s_boot_id;
static unsigned char s_key_hash[32];
static const esp_partition_t *s_running, *s_target;

static bool version_valid(const esp_app_desc_t *app)
{
    const char *v = app->version;
    return memchr(v, '\0', sizeof(app->version)) &&
           !strncmp(v, IMAGE_PREFIX, strlen(IMAGE_PREFIX)) &&
           strspn(v, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-") == strlen(v);
}

const char *firmware_image_check(const uint8_t *image, size_t size)
{
    if (size < DESC_OFFSET + sizeof(esp_app_desc_t))
        return "image too small";
    const esp_image_header_t *ih = (const esp_image_header_t *)image;
    if (ih->magic != ESP_IMAGE_HEADER_MAGIC)
        return "not an ESP firmware image (use firmware.bin, not the .elf)";
    if (ih->chip_id != ESP_CHIP_ID_ESP32S3)
        return "image is not for the ESP32-S3";
    const esp_app_desc_t *d = (const esp_app_desc_t *)(image + DESC_OFFSET);
    if (d->magic_word != ESP_APP_DESC_MAGIC_WORD)
        return "image has no app description";
    if (strncmp(d->project_name, esp_app_get_description()->project_name, sizeof(d->project_name)))
        return "image is from another project";
    return NULL;
}

void firmware_update_init(bool (*network)(esp_netif_ip_info_t *), bool (*busy)(void))
{
    if (!version_valid(esp_app_get_description()))
        return;
    nvs_handle_t store;
    if (nvs_open("firmware_ota", NVS_READWRITE, &store) != ESP_OK)
        return;
    size_t n = sizeof(s_key_hash);
    esp_err_t loaded = nvs_get_blob(store, "key_hash", s_key_hash, &n);
    if (loaded == ESP_ERR_NVS_NOT_FOUND) {
        const char *seed = OTA_UPDATE_KEY_SHA256;
        if (strlen(seed) == 64 && strspn(seed, "0123456789abcdefABCDEF") == 64) {
            for (size_t i = 0; i < sizeof(s_key_hash); i++) {
                char hex[3] = {seed[i * 2], seed[i * 2 + 1], 0};
                s_key_hash[i] = (unsigned char)strtoul(hex, NULL, 16);
            }
            loaded = nvs_set_blob(store, "key_hash", s_key_hash, sizeof(s_key_hash));
            if (loaded == ESP_OK)
                loaded = nvs_commit(store);
        }
    }
    nvs_close(store);
    if (loaded != ESP_OK || n != sizeof(s_key_hash))
        return;
    s_boot_id = (unsigned)esp_random();
    s_running = esp_ota_get_running_partition();
    s_target = esp_ota_get_next_update_partition(NULL);
    esp_ota_img_states_t state;
    atomic_store(&s_pending, s_running && esp_ota_get_state_partition(s_running, &state) == ESP_OK &&
                 state == ESP_OTA_IMG_PENDING_VERIFY);
    s_busy = busy;
    s_net = network;
}

bool firmware_update_active(void)
{
    return atomic_load(&s_active);
}

void firmware_update_confirmed(void)
{
    atomic_store(&s_pending, false);
}

int firmware_update_feature(void *ctx, char *buf, size_t size)
{
    return snprintf(buf, size, "%s", s_net ? "true" : "false");
}

static bool allowed_lan(airprint_http_t *h)
{
    esp_netif_ip_info_t ip;
    if (!s_net(&ip) || !airprint_http_on_ipv4_lan(h, ip.ip.addr, ip.netmask.addr))
        return false;
    const char *host = airprint_http_host(h);
    char ipv4[16], name[96];
    snprintf(ipv4, sizeof(ipv4), IPSTR, IP2STR(&ip.ip));
    snprintf(name, sizeof(name), "%s.local", HOSTNAME);
    const char *end = strchr(host, ':');
    size_t n = end ? (size_t)(end - host) : strlen(host);
    return (strlen(ipv4) == n && !memcmp(host, ipv4, n)) ||
           (strlen(name) == n && !strncasecmp(host, name, n));
}

static bool authorized(airprint_http_t *h)
{
    const char *header = airprint_http_authorization(h);
    const char *prefix = "Bearer ";
    size_t prefix_len = strlen(prefix);
    if (strncmp(header, prefix, prefix_len))
        return false;
    const char *key = header + prefix_len;
    size_t key_len = strlen(key);
    unsigned char hash[32];
    return key_len >= 32 && key_len <= 64 && mbedtls_sha256((const unsigned char *)key, key_len, hash, 0) == 0 &&
           mbedtls_ct_memcmp(hash, s_key_hash, sizeof(hash)) == 0;
}

static void json(airprint_http_t *h, const char *status, const char *body)
{
    airprint_http_send_ex(h, status, "application/json", "Cache-Control: no-store\r\n", body, strlen(body));
}

static void error(airprint_http_t *h, const char *status, const char *code)
{
    char body[80];
    snprintf(body, sizeof(body), "{\"error\":\"%s\"}", code);
    json(h, status, body);
}

static const char *stage(airprint_http_t *h, const esp_partition_t *target, size_t size)
{
    uint8_t *buffer = heap_caps_malloc(OTA_BLOCK_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buffer)
        return "memory";
    const char *failure = NULL;
    esp_ota_handle_t ota = 0;
    int64_t deadline = esp_timer_get_time() + UPLOAD_DEADLINE_US;
    for (size_t done = 0; done < size;) {
        size_t remaining = size - done;
        size_t bytes = remaining < OTA_BLOCK_SIZE ? remaining : OTA_BLOCK_SIZE;
        if (esp_timer_get_time() >= deadline || airprint_http_read_body(h, buffer, bytes) != (int)bytes) {
            failure = "interrupted";
            break;
        }
        if (!done) {
            const esp_app_desc_t *desc = (const esp_app_desc_t *)(buffer + DESC_OFFSET);
            if (firmware_image_check(buffer, bytes) || !version_valid(desc)) {
                failure = "wrong-image";
                break;
            }
            if (esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &ota) != ESP_OK) {
                failure = "flash";
                break;
            }
        }
        if (esp_ota_write(ota, buffer, bytes) != ESP_OK) {
            failure = "flash";
            break;
        }
        done += bytes;
    }
    free(buffer);
    if (failure) {
        if (ota) esp_ota_abort(ota);
        return failure;
    }
    return esp_ota_end(ota) == ESP_OK ? NULL : "invalid-image";
}

static void status_get(airprint_http_t *h)
{
    char body[240];
    snprintf(body, sizeof(body), "{\"version\":\"%s\",\"partition\":\"%s\",\"boot\":\"%08x\","
             "\"pending\":%s,\"busy\":%s,\"maxBytes\":%lu}",
             esp_app_get_description()->version, s_running ? s_running->label : "", s_boot_id,
             atomic_load(&s_pending) ? "true" : "false", (firmware_update_active() || (s_busy && s_busy())) ? "true" : "false",
             s_target ? (unsigned long)s_target->size : 0UL);
    json(h, "200 OK", body);
}

typedef struct {
    airprint_http_t *http;
    size_t length;
    SemaphoreHandle_t done;
} upload_t;

// HTTP connections may have PSRAM stacks. The flash APIs require an internal
// stack, including when validating and selecting the new boot partition.
static void flash_task(void *arg)
{
    upload_t *upload = arg;
    airprint_http_t *h = upload->http;
    SemaphoreHandle_t done = upload->done;
    const char *failure = s_busy && s_busy() ? "busy" : stage(h, s_target, upload->length);
    if (!failure && s_busy && s_busy())
        failure = "busy";
    if (!failure && esp_ota_set_boot_partition(s_target) != ESP_OK)
        failure = "flash";
    if (failure) {
        ESP_LOGW(TAG, "Update rejected: %s", failure);
        error(h, !strcmp(failure, "busy") ? "409 Conflict" : "400 Bad Request", failure);
        atomic_store(&s_active, false);
    } else {
        char body[90];
        snprintf(body, sizeof(body), "{\"partition\":\"%s\",\"boot\":\"%08x\"}", s_target->label, s_boot_id);
        ESP_LOGI(TAG, "Firmware written to %s, restarting", s_target->label);
        json(h, "202 Accepted", body);
    }
    xSemaphoreGive(done);
    if (!failure) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_restart();
    }
    vTaskDelete(NULL);
}

bool firmware_update_http(airprint_http_t *h, const char *method, const char *path)
{
    if (!s_net || strcmp(path, "/api/firmware"))
        return false;
    if (!allowed_lan(h)) {
        error(h, "403 Forbidden", "lan-only");
    } else if (!strcmp(method, "GET")) {
        status_get(h);
    } else if (strcmp(method, "POST")) {
        error(h, "405 Method Not Allowed", "method");
    } else if (!authorized(h)) {
        error(h, "401 Unauthorized", "key");
    } else {
        int64_t length = airprint_http_body_length(h);
        if (!s_target || length < OTA_BLOCK_SIZE || length > s_target->size) {
            error(h, "400 Bad Request", "size");
        } else if (atomic_load(&s_pending) || atomic_exchange(&s_active, true)) {
            error(h, "409 Conflict", "busy");
        } else {
            SemaphoreHandle_t done = xSemaphoreCreateBinary();
            upload_t upload = {h, (size_t)length, done};
            if (!done || xTaskCreate(flash_task, "ota_flash", 6144, &upload, 4, NULL) != pdPASS) {
                error(h, "503 Service Unavailable", "memory");
                atomic_store(&s_active, false);
            } else {
                xSemaphoreTake(done, portMAX_DELAY);
            }
            if (done) vSemaphoreDelete(done);
        }
    }
    return true;
}
