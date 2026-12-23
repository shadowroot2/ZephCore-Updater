#pragma once
/* Скачанная прошивка: лежит в разделе flash "fw", в память целиком не грузится. */
#include "esp_err.h"
#include "fw_pkg.h"

esp_err_t fw_store_init(void);
uint32_t fw_store_capacity(void);
esp_err_t fw_store_begin(uint32_t size);
esp_err_t fw_store_write(const void *data, uint32_t len);
/* Проверить скачанное; NULL при успехе. */
const char *fw_store_finish(const char *name);
/* NULL, если проверенной прошивки нет. */
const fw_info_t *fw_store_get(void);
bool fw_store_complete(void); /* записано столько, сколько обещали */
/* Забыть скачанное. */
void fw_store_clear(void);
/* Файл целиком, а не только образ внутри него. */
uint32_t fw_store_size(void);
esp_err_t fw_store_read_raw(uint32_t off, void *buf, uint32_t len);
/* Чтение образа (смещение от его начала). */
esp_err_t fw_store_read(uint32_t off, void *buf, uint32_t len);
/* Записать образ в свой второй слот и сделать загрузочным. NULL при успехе. */
const char *fw_store_self_update(void);
