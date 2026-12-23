#pragma once
/* Индикация на RGB-светодиоде платы (WS2812). */
typedef enum {
	LED_SETUP,      /* радуга: страница настройки */
	LED_CONNECTING, /* жёлтый мигает: нет WiFi или Telegram */
	LED_IDLE,       /* зелёный, короткая вспышка раз в 3 с: жду команд */
	LED_DOWNLOAD,   /* белый дышит: качаю файл */
	LED_SCAN,       /* синий дышит: ищу узлы */
	LED_FLASH,      /* фиолетовый мигает: идёт заливка, не выключать */
	LED_OK,         /* зелёный 10 с, потом сам LED_IDLE */
	LED_ERROR,      /* красный 10 с, потом сам LED_IDLE */
} led_mode_t;

void led_init(void);
void led_set(led_mode_t mode);
