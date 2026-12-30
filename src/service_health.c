#include "service_health.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "firmware_update.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "service_health_policy.h"
#include "usb/usb_host.h"
#include "usb_printer.h"

#define HEALTH_PERIOD_MS 5000
#define RESTART_COOLDOWN_S 1800
#define STARTUP_GRACE_S 90
#define JOB_STALE_S 180
#define RESTART_MARKER 0x48525054u

static const char *TAG = "print_health";
static const char *const fault_names[] = {"none", "ipp", "usb-task", "usb-transfer", "usb-disconnect"};
static const char *const phase_names[] = {"monitoring", "checking", "waiting-job", "recovering", "cooldown"};
typedef enum { RECORD_NONE, RECORD_REPAIR, RECORD_RECOVERED, RECORD_RESTART, RECORD_COUNT } record_action_t;
static const char *const action_names[] = {"none", "repair", "recovered", "restart"};

typedef struct {
    uint32_t action, fault;
    int64_t at;
} record_t;

static RTC_NOINIT_ATTR uint32_t s_restart_marker;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static record_t s_last;
static health_fault_t s_fault;
static health_phase_t s_phase;
static atomic_bool s_started;
static bool (*s_protected_work)(void);
static atomic_bool s_busy, s_ready, s_usb_reset_running;

static uint32_t uptime_s(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000000);
}

static void load_last(void)
{
    nvs_handle_t nvs;
    if (nvs_open("print_health", NVS_READONLY, &nvs) != ESP_OK)
        return;
    record_t saved;
    size_t n = sizeof(saved);
    if (nvs_get_blob(nvs, "last", &saved, &n) == ESP_OK && n == sizeof(saved) &&
        saved.action < RECORD_COUNT && saved.fault < HEALTH_FAULT_COUNT)
        s_last = saved;
    nvs_close(nvs);
}

static void remember(health_fault_t fault, record_action_t action)
{
    time_t now = time(NULL);
    record_t record = {.action = action, .fault = fault, .at = now > 1600000000 ? now : 0};
    portENTER_CRITICAL(&s_lock);
    s_last = record;
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGW(TAG, "%s: %s", action_names[action], fault_names[fault]);
    nvs_handle_t nvs;
    if (nvs_open("print_health", NVS_READWRITE, &nvs) == ESP_OK) {
        if (nvs_set_blob(nvs, "last", &record, sizeof(record)) == ESP_OK)
            nvs_commit(nvs);
        nvs_close(nvs);
    }
}

static void reset_usb_port(void *arg)
{
    for (int i = 0; i < USB_PRINTER_SLOTS; i++)
        usb_printer_cancel(i);
    esp_err_t off = usb_host_lib_set_root_port_power(false);
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_err_t on = usb_host_lib_set_root_port_power(true);
    ESP_LOGI(TAG, "USB root port power cycle: off=%s, on=%s", esp_err_to_name(off), esp_err_to_name(on));
    atomic_store(&s_usb_reset_running, false);
    vTaskDelete(NULL);
}

static void repair(health_fault_t fault)
{
    if (fault == HEALTH_IPP) {
        airprint_recover_listener();
    } else if (!atomic_exchange(&s_usb_reset_running, true)) {
        if (xTaskCreate(reset_usb_port, "usb_recovery", 3072, NULL, 4, NULL) != pdPASS) {
            ESP_LOGE(TAG, "cannot start USB recovery task");
            atomic_store(&s_usb_reset_running, false);
        }
    }
}

static health_fault_t check(void)
{
#ifndef PRINTSERVER_QEMU_SELFTEST
    usb_health_t usb = usb_printer_health();
    if (usb == USB_HEALTH_DISCONNECT_STALLED)
        return HEALTH_USB_DISCONNECT;
    if (usb == USB_HEALTH_TRANSFER_STALLED)
        return HEALTH_USB_TRANSFER;
    if (usb == USB_HEALTH_TASK_STALLED || atomic_load(&s_usb_reset_running))
        return HEALTH_USB_TASK;
#endif
    return airprint_probe() ? HEALTH_OK : HEALTH_IPP;
}

static bool safe_to_recover(void)
{
    if (firmware_update_active() || (s_protected_work && s_protected_work()))
        return false;
    if (airprint_job_active())
        return !airprint_job_progress_recent(JOB_STALE_S);
    for (int i = 0; i < USB_PRINTER_SLOTS; i++) {
        if (usb_printer_job_active(i))
            return false;
    }
    return true;
}

static void monitor(void *arg)
{
    uint32_t reboot_after = uptime_s() + (s_restart_marker == RESTART_MARKER ? RESTART_COOLDOWN_S : STARTUP_GRACE_S);
    health_policy_t policy = {0};
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(HEALTH_PERIOD_MS));
        health_fault_t fault = check(), previous_fault = policy.fault;
        health_action_t action = health_step(&policy, fault, uptime_s(), reboot_after, safe_to_recover());
        atomic_store(&s_ready, fault == HEALTH_OK && policy.fault == HEALTH_OK);
        portENTER_CRITICAL(&s_lock);
        s_fault = policy.fault;
        s_phase = policy.phase;
        portEXIT_CRITICAL(&s_lock);
        if (action == HEALTH_REPAIR || action == HEALTH_RESTART) {
            atomic_store(&s_busy, true);
            // Repair may have been planned just as a job or OTA began.
            if (!safe_to_recover()) {
                policy.phase = HEALTH_WAITING;
                if (action == HEALTH_REPAIR) policy.attempted = false;
                atomic_store(&s_busy, false);
                continue;
            }
            if (action == HEALTH_RESTART) {
                remember(fault, RECORD_RESTART);
                s_restart_marker = RESTART_MARKER;
                esp_restart();
            }
            remember(fault, RECORD_REPAIR);
            repair(fault);
        } else if (action == HEALTH_RECOVERED) {
            remember(previous_fault, RECORD_RECOVERED);
        }
        atomic_store(&s_busy, policy.phase == HEALTH_RECOVERING);
    }
}

void service_health_start(bool (*protected_work)(void))
{
    s_protected_work = protected_work;
    load_last();
    if (esp_reset_reason() == ESP_RST_POWERON)
        s_restart_marker = 0;
    s_started = true;
    if (xTaskCreate(monitor, "print_health", 6144, NULL, 3, NULL) != pdPASS) {
        s_started = false;
        ESP_LOGE(TAG, "cannot start print service monitoring");
    }
}

bool service_health_ready(void)
{
    return atomic_load(&s_ready);
}

bool service_health_busy(void)
{
    return atomic_load(&s_busy);
}

const char *service_health_oled_title(void)
{
    portENTER_CRITICAL(&s_lock);
    health_fault_t fault = s_fault;
    health_phase_t phase = s_phase;
    portEXIT_CRITICAL(&s_lock);
    if (fault == HEALTH_OK)
        return NULL;
    if (phase == HEALTH_RECOVERING)
        return "RECOVERING";
    return fault == HEALTH_IPP ? "IPP CHECK" : "USB CHECK";
}

int service_health_feature(void *ctx, char *buf, size_t n)
{
    return snprintf(buf, n, "%s", atomic_load(&s_started) ? "true" : "false");
}

bool service_health_http(airprint_http_t *h, const char *method, const char *path)
{
    if (!s_started || strcmp(method, "GET") || strcmp(path, "/api/health"))
        return false;
    portENTER_CRITICAL(&s_lock);
    health_fault_t fault = s_fault;
    health_phase_t phase = s_phase;
    record_t last = s_last;
    portEXIT_CRITICAL(&s_lock);
    bool waiting_printer = true;
    for (int i = 0; i < USB_PRINTER_SLOTS; i++)
        waiting_printer &= !usb_printer_connected(i);
    char body[256];
    int n = snprintf(body, sizeof(body), "{\"phase\":\"%s\",\"fault\":\"%s\",\"waitingPrinter\":%s,"
                     "\"lastAction\":\"%s\",\"lastFault\":\"%s\",\"lastAt\":%lld}",
                     phase == HEALTH_MONITORING && !service_health_ready() ? "checking" : phase_names[phase],
                     fault_names[fault], waiting_printer ? "true" : "false", action_names[last.action],
                     fault_names[last.fault], (long long)last.at);
    airprint_http_send_ex(h, "200 OK", "application/json", "Cache-Control: no-store\r\n", body, (size_t)n);
    return true;
}
