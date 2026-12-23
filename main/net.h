#pragma once
/* WiFi: домашняя сеть и временный переход на точку ZephCore-OTA. */
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define OTA_SSID "ZephCore-OTA"

typedef struct { uint8_t bssid[6]; int8_t rssi; } net_ap_t;

esp_err_t net_init(void);
bool net_wait(uint32_t ms);
int net_scan_ota(net_ap_t *out, int max);
/* Уйти с роутера на точку узла; возврат - net_go_home() в любом случае. */
bool net_join_ota(const uint8_t bssid[6]);
void net_go_home(void);
/* Код последнего отключения (wifi_err_reason_t). */
int net_last_reason(void);
