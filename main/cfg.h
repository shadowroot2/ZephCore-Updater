#pragma once
/* Настройки в NVS. Заполняются на странице настройки (portal.c). */
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define AP_PASS_DEFAULT "zephcore"
#define TZ_DEFAULT "Asia/Almaty"
#define TZ_MIN     (-12 * 60)
#define TZ_MAX     (14 * 60)
#define BLE_PIN_DEFAULT 123456 /* такой же, как в прошивке ZephCore */

typedef struct {
	char ssid[33];
	char pass[65];
	char token[80];
	int64_t admin;
	bool tg, web;      /* включённые сервисы, хотя бы один */
	bool svc_set;      /* сервисы уже выбирали на странице настройки */
	char web_pass[65];
	char ap_pass[65];  /* свои сети платы: настройка и автономный режим */
	uint32_t ble_pin;  /* PIN компаньонов, 6 цифр */
	bool ai;           /* ИИ-помощник включён */
	char ai_key[200];  /* ключ Gemini API */
	uint8_t bright;    /* яркость экрана, 10..100 % */
	bool sound;        /* сигнал после заливки, у StickS3 */
	bool led;          /* светодиод показывает, что делает плата */
	uint8_t sleep_min; /* сон от батареи после стольких минут без дела, 0 - не спать */
	int16_t tz;        /* часовой пояс, минут от UTC */
	char zone[24];     /* его имя из списка: Asia/Almaty; пусто - задан числом */
	bool verified; /* эти настройки уже работали */
} cfg_t;

/* Прочитать настройки. false - их нет, нужна страница настройки. */
bool cfg_load(void);
const cfg_t *cfg(void);
/* Сохранить настройки и стереть прошлую ошибку. У новых WiFi и бота verified = false. */
esp_err_t cfg_save(const cfg_t *c);
void cfg_set_verified(void);
/* Помощник включён, и ключ есть. */
bool cfg_ai(void);
esp_err_t cfg_set_ai(bool on);
esp_err_t cfg_set_bright(uint8_t pct);
esp_err_t cfg_set_sound(bool on);
esp_err_t cfg_set_led(bool on);
esp_err_t cfg_set_sleep(uint8_t min);
int cfg_tz(void); /* часовой пояс, минут от UTC */
/* Пояса на выбор, по возрастанию. Летнее время не учитываем. */
int cfg_zone_count(void);
const char *cfg_zone_name(int i);
int cfg_zone_find(const char *name); /* -1 - такого нет; регистр не важен */
/* "Asia/Almaty +5"; -1 - пояс, который стоит сейчас, может быть и "GMT +5:15" */
void cfg_zone_label(int i, char *out, uint32_t len);
void cfg_put_zone(cfg_t *c, int i); /* только в c, без записи */
esp_err_t cfg_set_zone(int i);
esp_err_t cfg_set_tz(int min); /* пояс числом */
/* При следующем включении сразу открыть свою сеть, не ища роутер. Запрос разовый. */
void cfg_request_solo(void);
bool cfg_take_solo(void);
/* Стереть WiFi, токен, ID и пароль. Подписи узлов остаются. */
esp_err_t cfg_erase(void);
/* Физически стереть весь NVS: настройки, подписи, метки. Обычное удаление оставляет старые
 * данные во flash. Сразу после этого нужна перезагрузка. */
esp_err_t cfg_wipe_flash(void);

/* Открыть страницу настройки после перезагрузки; err - причина для человека или "". */
void cfg_request_portal(const char *err);
/* Прочитать и снять запрос. */
bool cfg_take_portal_request(char *err, uint32_t err_len);
