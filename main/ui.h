#pragma once
/* Картинка для экрана 240x135. Без зависимостей от ESP-IDF: тестируется на Маке. */
#include <stdbool.h>
#include <stdint.h>

#define UI_W 240
#define UI_H 135

typedef enum {
	UI_SETUP,      /* открыта страница настройки */
	UI_CONNECTING, /* роутер настроен, но связи нет */
	UI_ROUTER,     /* подключён к роутеру */
	UI_LOCAL,      /* автономный режим, своя сеть */
	UI_NODE,       /* на время заливки ушли на точку узла */
} ui_mode_t;

typedef enum { UI_NONE, UI_OK, UI_ERROR } ui_result_t;
typedef enum { UI_TG_OFF, UI_TG_DOWN, UI_TG_UP } ui_tg_t;
typedef enum { UI_HOLD_NONE, UI_HOLD_PRESSED, UI_HOLD_AUTO, UI_HOLD_WIPE } ui_hold_t;

typedef struct {
	ui_mode_t mode;
	ui_hold_t hold;
	ui_result_t result;
	ui_tg_t tg;
	char ssid[33];
	char addr[24];
	char pass[16];  /* пароль своей сети; пусто - его сменили, не показываем */
	char ver[16];
	int clients;    /* сколько телефонов в своей сети */
	bool busy;
	char text[256]; /* что делается или чем кончилось */
	int pct;        /* -1 - без процентов */
	int batt;       /* проценты; -1 - неизвестно */
	bool usb;
} ui_t;

/* px: UI_W * UI_H точек RGB565, старший байт первый, как ждёт экран. */
void ui_render(const ui_t *u, uint16_t *px);
