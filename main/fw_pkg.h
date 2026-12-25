#pragma once
/* Разбор пакетов прошивок ZephCore. Без зависимостей от ESP-IDF: тестируется на Маке. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef FW_SELF_NAME /* для других плат задаёт main/CMakeLists.txt */
#define FW_SELF_NAME "zephcore-updater"
#endif

typedef enum { FW_NONE, FW_NRF_ZIP, FW_ESP_BIN, FW_SELF } fw_kind_t;
typedef enum { BOARD_MATCH, BOARD_MISMATCH, BOARD_UNKNOWN } board_match_t;

/* Чтение куска файла; true при успехе. */
typedef bool (*fw_read_fn)(void *ctx, uint32_t off, void *buf, uint32_t len);

typedef struct {
	fw_kind_t kind;
	char name[96];      /* имя файла */
	char board[40];     /* первая часть имени: xiao_nrf52840 */
	uint32_t img_off;   /* где в файле лежит образ */
	uint32_t img_size;
	uint8_t dat[64];    /* init-пакет nRF DFU */
	uint32_t dat_len;
	uint16_t softdevice;
} fw_info_t;

/* NULL при успехе, иначе текст ошибки для пользователя. */
const char *fw_pkg_parse(const char *name, uint32_t size, fw_read_fn rd, void *ctx,
			 fw_info_t *out);

/* Версия из "zephcore-updater-1.2.0.bin" -> "1.2.0"; false, если имя другое или плата не наша. */
bool fw_self_version(const char *name, char *out, size_t len);
/* Новее ли версия a, чем b (числа через точку). */
bool fw_ver_newer(const char *a, const char *b);
/* Умеем ли заливать файл с таким именем. */
bool fw_name_supported(const char *name);
/* Одна и та же прошивка разных сборок: плата, роль и вариант совпадают. */
bool fw_same_line(const char *a, const char *b);
/* Подпись для кнопки: "xiao_nrf52840-repeater-OTA-1.zip" -> "XIAO nRF52840 · репитер". */
void fw_name_label(const char *name, char *out, size_t len);
/* Название платы по BLE-имени загрузчика: "4631_DFU" -> "RAK4631"; NULL, если незнакомо. */
const char *fw_dfu_model(const char *dfu_name);
/* То же по одному имени файла, до скачивания. Незнакомый загрузчик - false. */
bool fw_name_fits_dfu(const char *name, const char *dfu_name);
#define FW_MAMA "M3-MAMA" /* профиль ThinkNode M3, файлы с "-mama" в имени */
/* Плату назвала сама прошивка: "T1000-E" -> "t1000_e"; NULL, если это не наша nRF52. */
const char *fw_nrf_board(const char *board_name);
bool fw_esp_board(const char *board_name);
/* Файл именно для этой платы (роль любая). */
bool fw_name_fits_board(const char *name, const char *board_name);
/* Загрузчик точно от другой платы. board - начало имени файла. */
bool fw_dfu_conflict(const char *board, const char *dfu_name);
/* Файл для ESP32-узла. Плату он сообщит только после подключения. */
bool fw_name_is_esp(const char *name);
/* Подходит ли прошивка загрузчику с таким BLE-именем (XIAO_DFU). */
board_match_t fw_match_dfu(const fw_info_t *fw, const char *dfu_name);
/* Подходит ли прошивка узлу с таким "board" в /identity. */
board_match_t fw_match_identity(const fw_info_t *fw, const char *board_name);
