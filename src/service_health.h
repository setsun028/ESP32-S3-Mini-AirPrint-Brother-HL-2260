#pragma once

#include "airprint.h"

// Protected work (such as a scan or a local test page) defers recovery.
void service_health_start(bool (*protected_work)(void));
bool service_health_ready(void);
bool service_health_busy(void);
const char *service_health_oled_title(void);
int service_health_feature(void *ctx, char *buf, size_t n);
bool service_health_http(airprint_http_t *h, const char *method, const char *path);
