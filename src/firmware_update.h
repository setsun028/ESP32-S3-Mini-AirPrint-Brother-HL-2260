#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "airprint.h"
#include "esp_netif.h"

void firmware_update_init(bool (*network)(esp_netif_ip_info_t *), bool (*busy)(void));
bool firmware_update_active(void);
void firmware_update_confirmed(void);
bool firmware_update_http(airprint_http_t *h, const char *method, const char *path);
int firmware_update_feature(void *ctx, char *buf, size_t size);

// Also used by the existing debug-mode updater.
const char *firmware_image_check(const uint8_t *image, size_t size);
