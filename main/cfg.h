#pragma once
/* Настройки в NVS. Заполняются на странице настройки (portal.c). */
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
	char ssid[33];
	char pass[65];
	char token[80];
	int64_t admin;
	bool verified; /* с этими настройками Telegram уже отвечал */
} cfg_t;

/* Прочитать настройки. false - их нет, нужна страница настройки. */
bool cfg_load(void);
const cfg_t *cfg(void);
/* Сохранить новые настройки (ещё не проверенные) и стереть прошлую ошибку. */
esp_err_t cfg_save(const cfg_t *c);
void cfg_set_verified(void);
/* Стереть WiFi, токен и ID. Подписи узлов остаются. */
esp_err_t cfg_erase(void);

/* Открыть страницу настройки после перезагрузки; err - причина для человека или "". */
void cfg_request_portal(const char *err);
/* Прочитать и снять запрос. */
bool cfg_take_portal_request(char *err, uint32_t err_len);
