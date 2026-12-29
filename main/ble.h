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
/* Сколько уже нашли, пока идёт поиск; -1 - не ищем. */
int ble_scan_found(void);
/* Что компаньон сообщил о себе по протоколу приложения. */
typedef struct {
	char board[41]; /* CONFIG_ZEPHCORE_BOARD_NAME: "T1000-E" */
	char ver[21];
	uint16_t mv;  /* напряжение аккумулятора, 0 - не сообщил */
	int8_t pct;   /* заряд в процентах, -1 - узел назвал только напряжение */
	bool chg;     /* подключён к зарядке; прежние прошивки об этом молчат */
} ble_comp_t;
/* Уже сопрягались с этим узлом после включения. */
bool ble_comp_known(const ble_dev_t *dev);
/* Подключиться к компаньону с PIN, как приложение, и спросить модель, версию и заряд. NULL при успехе. */
const char *ble_comp_info(const ble_dev_t *dev, uint32_t pin, ble_comp_t *out);
/* Выполнить start ota и дождаться загрузчика этого же узла: он попадёт в dfu.
 * board - ожидаемая плата, с другой команду не отправим. Пустая: сюда попадёт плата узла, а команду отправим,
 * только если ей подходит скачанный файл. *sent: узел мог уйти в OTA. */
const char *ble_comp_start_ota(const ble_dev_t *dev, uint32_t pin, char board[41], ble_dev_t *dfu,
			       bool *sent);
/* Залить OTA-пакет nRF52: прошивку или загрузчик. NULL при успехе. */
const char *ble_dfu_flash(const ble_dev_t *dev, ble_progress_fn progress);
/* Последний ble_dfu_flash() успел стереть прежнюю прошивку узла. */
bool ble_dfu_erased(void);
/* После заливки загрузчика: узел сам меняет его и возвращается в OTA. Дождаться и прочитать новую версию, она
 * будет в ble_dfu_bootloader(). back - узел с его новым адресом и именем. */
const char *ble_dfu_wait_boot(const ble_dev_t *dev, ble_dev_t *back);
/* Вывести загрузчик из DFU без прошивки: запустится старое приложение. */
const char *ble_dfu_leave(const ble_dev_t *dev);
/* Подождать запуска и проверить: true, если узел снова (или всё ещё) в загрузчике.
 * app, если не NULL: сюда попадёт этот же узел, запустившийся компаньоном; не увидели - addr_type 0xFF. */
bool ble_dfu_came_back(const ble_dev_t *dev, ble_dev_t *app);
/* Компаньон после прошивки: выставить часы и отправить advert на всю сеть. app - из
 * ble_dfu_came_back(). out - что он о себе сообщил, пусто - не ответил. NULL, если получилось всё. */
const char *ble_comp_hello(const ble_dev_t *dfu, ble_dev_t *app, uint32_t pin, ble_comp_t *out);
/* Версия загрузчика из последнего соединения или "". */
const char *ble_dfu_bootloader(void);
