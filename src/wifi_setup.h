#pragma once

#include "airprint.h"
#include "esp_err.h"
#include "esp_netif.h"

esp_err_t wifi_setup_start(const char *hostname);
bool wifi_setup_station_info(esp_netif_ip_info_t *info);
bool wifi_setup_available(void);
bool wifi_setup_get_ip(char *out, size_t size);
bool wifi_setup_http(airprint_http_t *h, const char *method, const char *path);
