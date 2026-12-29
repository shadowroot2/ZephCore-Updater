#pragma once
/* Картинка для экрана 240x135. Без зависимостей от ESP-IDF: тестируется на Маке. */
#include <stdbool.h>
#include <stddef.h>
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
/* Чем занят обновлятор: своя шапка и полоса, пока процентов нет. */
typedef enum { UI_WORK, UI_SCAN, UI_DOWNLOAD, UI_FLASH } ui_job_t;
#define UI_QR 220 /* самая длинная строка для QR-кода */
typedef enum { UI_DOT_NONE, UI_DOT_GREEN, UI_DOT_YELLOW, UI_DOT_RED } ui_dot_t;

typedef struct {
	char text[160]; /* длинный пункт под курсором прокручивается */
	uint8_t dot;    /* ui_dot_t */
	bool warn;      /* опасный пункт: красный */
} ui_item_t;

typedef struct {
	char title[40];
	char note[256]; /* пояснение над пунктами, может быть пустым */
	const ui_item_t *items;
	int n, sel;
	const char (*qr)[UI_QR]; /* не NULL - вместо пунктов QR-код выбранного: что в нём */
	unsigned since; /* tick, когда встали на этот пункт: длинная строка поедет не сразу */
} ui_menu_t;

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
	char fresh[16]; /* вышла новая версия обновлятора; пусто - нет */
	int clients;    /* сколько телефонов в своей сети */
	bool busy;
	char text[256]; /* что делается или чем кончилось */
	int pct;        /* -1 - без процентов */
	ui_job_t job;
	int outdated;   /* сколько узлов из журнала отстали от релиза */
	char qr[UI_QR]; /* не пусто - QR-код сети настройки вместо текста */
	int found;      /* сколько узлов уже нашли; -1 - не ищем */
	bool sleeping;  /* экран сейчас погаснет */
	bool leaving;   /* сейчас выключимся */
	int64_t uptime; /* сколько секунд проработали, для экрана выключения */
	bool reboot;    /* не выключаемся, а перезагружаемся */
	bool low;       /* выключаемся, потому что сел аккумулятор */
	bool denied;    /* просили выключить, а идёт дело */
	bool stopping;  /* очередь остановится после этого узла */
	const ui_menu_t *menu; /* NULL - меню закрыто */
	int batt;       /* проценты; -1 - неизвестно */
	bool usb;       /* питание от USB: рядом с процентами молния */
	unsigned tick;  /* растёт примерно 20 раз в секунду, двигает анимацию */
} ui_t;

/* px: UI_W * UI_H точек RGB565, старший байт первый, как ждёт экран. */
/* Строка QR-кода, по которой телефон подключится к WiFi. */
void ui_wifi_qr(char *out, size_t len, const char *ssid, const char *pass);
/* Сообщение для чата - коротко, чтобы поместилось на экран: result - итог дела, иначе его ход. */
void ui_uptime(char *out, size_t len, int64_t sec);
void ui_short(char *out, size_t len, const char *text, bool result);
void ui_render(const ui_t *u, uint16_t *px);
