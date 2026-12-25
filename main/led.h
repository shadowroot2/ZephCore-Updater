#pragma once
#include <stdbool.h>
/* Индикация на RGB-светодиоде платы (WS2812). У StickS3 его нет, режим показывает экран. */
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
led_mode_t led_get(void); /* экран показывает то же, что светодиод */

/* Ответ на кнопку BOOT. Показывается поверх обычного режима, пока её держат. */
typedef enum {
	HOLD_NONE,
	HOLD_PRESSED, /* ровный белый: нажатие вижу */
	HOLD_AUTO,    /* часто мигает синим: отпускай, начнётся автопрошивка */
	HOLD_WIPE,    /* часто мигает красным: отпустишь - настройки сотрутся */
} led_hold_t;
void led_hold(led_hold_t h);
led_hold_t led_get_hold(void);

/* Автономный режим: вспышка ожидания бирюзовая, а не зелёная. */
void led_set_local(bool on);
