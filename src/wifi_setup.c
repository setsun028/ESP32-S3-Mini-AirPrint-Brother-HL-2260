#include "sdkconfig.h"

#ifdef CONFIG_PRINT_TRIAL_AP

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "airprint.h"
#include "cJSON.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "local_config.h"
#include "nvs.h"
#include "wifi_setup.h"

#define SETUP_ADDRESS "192.168.4.1"
#define AP_GRACE_US (90LL * 1000000)
#define AP_FALLBACK_US (30LL * 1000000)
#define RETRY_US (12LL * 1000000)
#define SCAN_LIMIT 20

enum { HAS_IP = BIT0, DISCONNECTED = BIT1, AP_UP = BIT2 };
typedef enum { IDLE, CONNECTING, CONNECTED, FAILED, SAVE_FAILED } setup_state_t;
typedef struct {
    char ssid[33];
    char password[64];
} credentials_t;

static const char *TAG = "wifi_setup";
static EventGroupHandle_t s_events;
static QueueHandle_t s_requests;
static SemaphoreHandle_t s_operation;
static esp_netif_t *s_station;
static _Atomic setup_state_t s_state;
static char s_token[33];

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_AP_START)
        xEventGroupSetBits(s_events, AP_UP);
    else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STOP)
        xEventGroupClearBits(s_events, AP_UP);
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_events, HAS_IP);
        xEventGroupSetBits(s_events, DISCONNECTED);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP)
        xEventGroupClearBits(s_events, HAS_IP);
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP)
        xEventGroupSetBits(s_events, HAS_IP);
}

bool wifi_setup_station_info(esp_netif_ip_info_t *info)
{
    return s_events && (xEventGroupGetBits(s_events) & HAS_IP) &&
           esp_netif_get_ip_info(s_station, info) == ESP_OK && info->ip.addr;
}

static bool station_ip(char *out, size_t size)
{
    esp_netif_ip_info_t info;
    if (!wifi_setup_station_info(&info))
        return false;
    snprintf(out, size, IPSTR, IP2STR(&info.ip));
    return true;
}

static bool valid_credentials(const char *ssid, const char *password)
{
    size_t length = strlen(password);
    return *ssid && strlen(ssid) <= 32 && (length == 0 || (length >= 8 && length <= 63));
}

static credentials_t load_credentials(void)
{
    nvs_handle_t store;
    credentials_t saved = {0};
    if (nvs_open("print_wifi", NVS_READONLY, &store) == ESP_OK) {
        size_t size = sizeof(saved);
        esp_err_t err = nvs_get_blob(store, "network", &saved, &size);
        nvs_close(store);
        if (err != ESP_OK || size != sizeof(saved) || !memchr(saved.ssid, 0, sizeof(saved.ssid)) ||
            !memchr(saved.password, 0, sizeof(saved.password)) || !valid_credentials(saved.ssid, saved.password))
            memset(&saved, 0, sizeof(saved));
    }
    return saved;
}

static bool save_credentials(const credentials_t *credentials)
{
    nvs_handle_t store;
    if (nvs_open("print_wifi", NVS_READWRITE, &store) != ESP_OK)
        return false;
    esp_err_t err = nvs_set_blob(store, "network", credentials, sizeof(*credentials));
    if (err == ESP_OK)
        err = nvs_commit(store);
    nvs_close(store);
    return err == ESP_OK;
}

static bool connect_station(const credentials_t *credentials)
{
    wifi_config_t config = {0};
    memcpy(config.sta.ssid, credentials->ssid, strlen(credentials->ssid));
    memcpy(config.sta.password, credentials->password, strlen(credentials->password));
    config.sta.threshold.authmode = credentials->password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    config.sta.pmf_cfg.capable = true;

    xEventGroupClearBits(s_events, DISCONNECTED);
    if (esp_wifi_disconnect() == ESP_OK)
        xEventGroupWaitBits(s_events, DISCONNECTED, pdFALSE, pdFALSE, pdMS_TO_TICKS(1200));
    xEventGroupClearBits(s_events, HAS_IP | DISCONNECTED);
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &config);
    memset(&config, 0, sizeof(config));
    if (err != ESP_OK || esp_wifi_connect() != ESP_OK)
        return false;

    EventBits_t bits = xEventGroupWaitBits(s_events, HAS_IP | DISCONNECTED, pdFALSE, pdFALSE,
                                          pdMS_TO_TICKS(25000));
    wifi_ap_record_t router;
    if ((bits & HAS_IP) && esp_wifi_sta_get_ap_info(&router) == ESP_OK &&
        !strcmp((const char *)router.ssid, credentials->ssid))
        return true;
    esp_wifi_disconnect();
    return false;
}

static void connection_worker(void *arg)
{
    credentials_t saved = load_credentials();
    int64_t reconnect_at = 0, offline_since = esp_timer_get_time(), close_ap_at = 0;
    bool online = false;

    for (;;) {
        credentials_t requested;
        if (xQueueReceive(s_requests, &requested, pdMS_TO_TICKS(500)) == pdTRUE) {
            xSemaphoreTake(s_operation, portMAX_DELAY);
            if (connect_station(&requested)) {
                if (save_credentials(&requested)) {
                    saved = requested;
                    s_state = CONNECTED;
                    close_ap_at = esp_timer_get_time() + AP_GRACE_US;
                } else {
                    s_state = SAVE_FAILED;
                    close_ap_at = 0;
                }
            } else {
                s_state = FAILED;
                reconnect_at = esp_timer_get_time() + RETRY_US;
            }
            memset(&requested, 0, sizeof(requested));
            xSemaphoreGive(s_operation);
        }

        int64_t now = esp_timer_get_time();
        EventBits_t bits = xEventGroupGetBits(s_events);
        if (bits & HAS_IP) {
            if (!online && !close_ap_at && s_state != SAVE_FAILED)
                close_ap_at = now + AP_GRACE_US;
            online = true;
            if (close_ap_at && now >= close_ap_at && (bits & AP_UP) &&
                xSemaphoreTake(s_operation, 0) == pdTRUE) {
                if (s_state != CONNECTING && uxQueueMessagesWaiting(s_requests) == 0 &&
                    esp_wifi_set_mode(WIFI_MODE_STA) == ESP_OK)
                    close_ap_at = 0;
                xSemaphoreGive(s_operation);
            }
            continue;
        }
        if (online) {
            offline_since = now;
            close_ap_at = 0;
            online = false;
            if (s_state == CONNECTED)
                s_state = IDLE;
        }
        if (!(bits & AP_UP) && now - offline_since >= AP_FALLBACK_US)
            esp_wifi_set_mode(WIFI_MODE_APSTA);
        if (saved.ssid[0] && now >= reconnect_at && xSemaphoreTake(s_operation, 0) == pdTRUE) {
            if (s_state != CONNECTING && uxQueueMessagesWaiting(s_requests) == 0) {
                if (connect_station(&saved) && s_state != FAILED)
                    s_state = CONNECTED;
                reconnect_at = esp_timer_get_time() + RETRY_US;
            }
            xSemaphoreGive(s_operation);
        }
    }
}

esp_err_t wifi_setup_start(const char *hostname)
{
    if (strlen(WIFI_SSID) == 0 || strlen(WIFI_SSID) > 32 ||
        strlen(WIFI_PASSWORD) < 8 || strlen(WIFI_PASSWORD) > 63)
        return ESP_ERR_INVALID_ARG;

    s_events = xEventGroupCreate();
    s_requests = xQueueCreate(1, sizeof(credentials_t));
    s_operation = xSemaphoreCreateMutex();
    if (!s_events || !s_requests || !s_operation)
        return ESP_ERR_NO_MEM;

    s_station = esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();
    ESP_RETURN_ON_ERROR(esp_netif_set_hostname(s_station, hostname), TAG, "hostname");
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init), TAG, "init");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL), TAG, "Wi-Fi events");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL), TAG, "IP events");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "storage");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_APSTA), TAG, "mode");

    wifi_config_t ap = {0};
    ap.ap.ssid_len = strlen(WIFI_SSID);
    memcpy(ap.ap.ssid, WIFI_SSID, ap.ap.ssid_len);
    memcpy(ap.ap.password, WIFI_PASSWORD, strlen(WIFI_PASSWORD));
    ap.ap.channel = 6;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap.ap.max_connection = 4;
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &ap), TAG, "setup AP");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start");
    esp_wifi_set_ps(WIFI_PS_NONE);

    uint8_t random[16];
    esp_fill_random(random, sizeof(random));
    for (size_t i = 0; i < sizeof(random); i++)
        snprintf(s_token + i * 2, 3, "%02x", random[i]);

    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    sntp.start = false;
    sntp.renew_servers_after_new_IP = true;
    sntp.ip_event_to_renew = IP_EVENT_STA_GOT_IP;
    if (esp_netif_sntp_init(&sntp) == ESP_OK)
        esp_netif_sntp_start();
    return xTaskCreate(connection_worker, "wifi_setup", 4096, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

bool wifi_setup_available(void)
{
    return s_events && (xEventGroupGetBits(s_events) & (HAS_IP | AP_UP));
}

bool wifi_setup_get_ip(char *out, size_t size)
{
    if (size)
        out[0] = '\0';
    if (!s_events || !size)
        return false;
    if (station_ip(out, size))
        return true;
    if (!(xEventGroupGetBits(s_events) & AP_UP))
        return false;
    snprintf(out, size, "%s", SETUP_ADDRESS);
    return true;
}

static void reply(airprint_http_t *h, const char *status, const char *body)
{
    airprint_http_send_ex(h, status, "application/json", "Cache-Control: no-store\r\n", body, strlen(body));
}

static void json_reply(airprint_http_t *h, cJSON *value)
{
    char *body = cJSON_PrintUnformatted(value);
    reply(h, body ? "200 OK" : "503 Service Unavailable", body ? body : "{}");
    cJSON_free(body);
    cJSON_Delete(value);
}

static void scan_networks(airprint_http_t *h)
{
    if (xSemaphoreTake(s_operation, 0) != pdTRUE) {
        reply(h, "409 Conflict", "{}");
        return;
    }
    wifi_ap_record_t *records = calloc(SCAN_LIMIT, sizeof(*records));
    uint16_t count = SCAN_LIMIT;
    esp_err_t err = records ? esp_wifi_scan_start(NULL, true) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = esp_wifi_scan_get_ap_records(&count, records);
        if (err != ESP_OK)
            esp_wifi_clear_ap_list();
    }
    xSemaphoreGive(s_operation);
    cJSON *list = err == ESP_OK ? cJSON_CreateArray() : NULL;
    for (uint16_t i = 0; list && i < count; i++) {
        const char *ssid = (const char *)records[i].ssid;
        bool duplicate = false;
        for (uint16_t j = 0; j < i && !duplicate; j++)
            duplicate = !strcmp(ssid, (const char *)records[j].ssid);
        if (!*ssid || duplicate)
            continue;
        cJSON *network = cJSON_CreateObject();
        if (!network)
            break;
        cJSON_AddStringToObject(network, "ssid", ssid);
        cJSON_AddNumberToObject(network, "rssi", records[i].rssi);
        cJSON_AddBoolToObject(network, "secured", records[i].authmode != WIFI_AUTH_OPEN);
        cJSON_AddItemToArray(list, network);
    }
    free(records);
    json_reply(h, list);
}

static void submit_network(airprint_http_t *h)
{
    char buffer[768];
    int size = airprint_http_read_body(h, buffer, sizeof(buffer) - 1);
    if (size <= 0 || size >= sizeof(buffer) - 1) {
        reply(h, "400 Bad Request", "{}");
        return;
    }
    buffer[size] = '\0';
    cJSON *request = cJSON_ParseWithLengthOpts(buffer, size + 1, NULL, true);
    char *token = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, "token"));
    char *ssid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, "ssid"));
    char *password = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, "password"));
    const char *status = "400 Bad Request";
    if (token && !strcmp(token, s_token) && ssid && password && valid_credentials(ssid, password)) {
        status = "409 Conflict";
        if (xSemaphoreTake(s_operation, 0) == pdTRUE) {
            if (s_state != CONNECTING) {
                credentials_t credentials = {0};
                strcpy(credentials.ssid, ssid);
                strcpy(credentials.password, password);
                s_state = CONNECTING;
                if (xQueueSend(s_requests, &credentials, 0) == pdTRUE)
                    status = "202 Accepted";
                else
                    s_state = FAILED;
                memset(&credentials, 0, sizeof(credentials));
            }
            xSemaphoreGive(s_operation);
        }
    }
    if (password)
        memset(password, 0, strlen(password));
    cJSON_Delete(request);
    memset(buffer, 0, sizeof(buffer));
    reply(h, status, "{}");
}

bool wifi_setup_http(airprint_http_t *h, const char *method, const char *path)
{
    if (strncmp(path, "/api/wifi/", 10) != 0)
        return false;
    char local[16], ip[16] = "";
    const char *host = airprint_http_host(h);
    bool via_setup = (xEventGroupGetBits(s_events) & AP_UP) &&
                     airprint_http_local_ipv4(h, local) && !strcmp(local, SETUP_ADDRESS) &&
                     (!strcmp(host, SETUP_ADDRESS) || !strcmp(host, SETUP_ADDRESS ":80"));
    if (!strcmp(method, "GET") && !strcmp(path, "/api/wifi/status")) {
        cJSON *result = cJSON_CreateObject();
        if (result) {
            static const char *const states[] = {"idle", "connecting", "connected", "failed", "save-failed"};
            station_ip(ip, sizeof(ip));
            cJSON_AddStringToObject(result, "ip", ip);
            wifi_ap_record_t router;
            if (*ip && esp_wifi_sta_get_ap_info(&router) == ESP_OK)
                cJSON_AddStringToObject(result, "ssid", (const char *)router.ssid);
            cJSON_AddStringToObject(result, "state", states[s_state]);
            cJSON_AddBoolToObject(result, "setup", via_setup);
            if (via_setup)
                cJSON_AddStringToObject(result, "token", s_token);
        }
        json_reply(h, result);
    } else if (!via_setup) {
        reply(h, "403 Forbidden", "{}");
    } else if (!strcmp(method, "GET") && !strcmp(path, "/api/wifi/scan")) {
        scan_networks(h);
    } else if (!strcmp(method, "POST") && !strcmp(path, "/api/wifi/connect")) {
        submit_network(h);
    } else {
        reply(h, "404 Not Found", "{}");
    }
    return true;
}
#endif
