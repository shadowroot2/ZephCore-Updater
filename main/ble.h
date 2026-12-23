#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
	uint8_t addr[6]; /* как в NimBLE: младший байт первый */
	uint8_t addr_type;
	int8_t rssi;
	bool dfu;        /* загрузчик, готов принимать прошивку */
	bool companion;  /* обычная прошивка компаньона */
	char name[32];
} ble_dev_t;

typedef void (*ble_progress_fn)(int percent);

void ble_init(void);
/* Поиск загрузчиков и компаньонов, самые близкие первыми. */
int ble_scan(ble_dev_t *out, int max, uint32_t ms);
/* Залить OTA-пакет nRF52. NULL при успехе. */
const char *ble_dfu_flash(const ble_dev_t *dev, ble_progress_fn progress);
/* Вывести загрузчик из DFU без прошивки: запустится старое приложение. */
const char *ble_dfu_leave(const ble_dev_t *dev);
/* Подождать запуска и проверить: true, если узел снова (или всё ещё) в загрузчике. */
bool ble_dfu_came_back(const ble_dev_t *dev);
/* Версия загрузчика из последнего соединения или "". */
const char *ble_dfu_bootloader(void);
