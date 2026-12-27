#pragma once
/* WiFi: домашняя сеть и временный переход на точку ZephCore-OTA. */
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define OTA_SSID "ZephCore-OTA"
#define LOCAL_SSID "ZephCore Updater"

typedef struct { uint8_t bssid[6]; int8_t rssi; } net_ap_t;

esp_err_t net_init(void);
bool net_wait(uint32_t ms);
int net_scan_ota(net_ap_t *out, int max);
/* Уйти с роутера на точку узла; возврат - net_go_home() в любом случае. */
bool net_join_ota(const uint8_t bssid[6]);
void net_go_home(void);
/* Сейчас на точке узла, а не у роутера. */
bool net_on_node(void);
/* Есть адрес. Можно звать и до net_init(). */
bool net_connected(void);
/* Был ли адрес от роутера хоть раз после включения. */
bool net_was_up(void);
/* Автономный режим: своя сеть LOCAL_SSID с паролем cfg()->ap_pass, роутер не ищем. */
bool net_local(void);
bool net_local_start(void);
int net_local_clients(void);
/* Поискать роутер ms миллисекунд. Нашёлся - своя сеть закрывается. */
bool net_local_try_home(uint32_t ms);
/* Растёт с каждым отключением от WiFi: соединения, открытые раньше, уже ненадёжны. */
uint32_t net_epoch(void);
/* Код последнего отключения (wifi_err_reason_t). */
int net_last_reason(void);
