#include "led.h"

#include <stdint.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "board.h"
#include "cfg.h"

#if !CONFIG_ZU_BOARD_STICKS3
#include "led_strip.h"

/* У ESP32-S3-DevKitC-1 светодиод на GPIO48 (v1.0) или GPIO38 (v1.1), у клонов тоже
 * по-разному. Оба вывода больше ничем не заняты, поэтому сигнал идёт на оба. */
static const int PINS[] = { 48, 38 };
#define NPINS (sizeof(PINS) / sizeof(PINS[0]))

static led_strip_handle_t s_led[NPINS];
#endif
#define MAX_LEVEL 40 /* из 255: на полной яркости WS2812 слепит */

static volatile led_mode_t s_mode = LED_CONNECTING;
static volatile int64_t s_since;

static volatile bool s_local;
static volatile led_hold_t s_hold;

void led_hold(led_hold_t h) { s_hold = h; }
led_hold_t led_get_hold(void) { return s_hold; }
led_mode_t led_get(void) { return s_mode; }

void led_set_local(bool on) { s_local = on; }

void led_set(led_mode_t mode)
{
	s_since = esp_timer_get_time();
	s_mode = mode;
}

/* Треугольник 0..MAX_LEVEL..0 */
static int breathe(uint32_t ms, uint32_t period)
{
	uint32_t p = ms % period, half = period / 2;

	return (p < half ? p : period - p) * MAX_LEVEL / half;
}

static void led_task(void *arg)
{
	int lr = -1, lg = -1, lb = -1;

	for (;;) {
		uint32_t ms = (uint32_t)((esp_timer_get_time() - s_since) / 1000);
		int r = 0, g = 0, b = 0, v;

		switch (s_mode) {
		case LED_SETUP:
			/* Радуга: круг за 3 с, один цвет плавно перетекает в следующий. */
			v = ms % 1000 * MAX_LEVEL / 1000;
			switch (ms / 1000 % 3) {
			case 0: r = MAX_LEVEL - v, g = v; break;
			case 1: g = MAX_LEVEL - v, b = v; break;
			case 2: b = MAX_LEVEL - v, r = v; break;
			}
			break;
		case LED_CONNECTING:
			r = g = ms % 1000 < 500 ? MAX_LEVEL / 2 : 0;
			break;
		case LED_IDLE:
			if (s_local) {
				g = b = ms % 2000 < 400 ? MAX_LEVEL / 2 : 0;
			} else {
				g = ms % 3000 < 80 ? MAX_LEVEL / 3 : 0;
			}
			break;
		case LED_DOWNLOAD:
			r = g = b = breathe(ms, 1200) / 2;
			break;
		case LED_SCAN:
			b = breathe(ms, 1600);
			break;
		case LED_FLASH:
			v = ms % 400 < 200 ? MAX_LEVEL : MAX_LEVEL / 8;
			r = v / 2;
			b = v;
			break;
		case LED_OK:
			g = MAX_LEVEL;
			break;
		case LED_ERROR:
			r = MAX_LEVEL;
			break;
		}
		if ((s_mode == LED_OK || s_mode == LED_ERROR) && ms > 10000) {
			led_set(LED_IDLE);
		}
		/* Выключен в настройках. Настройку и ответ на кнопку показываем всё равно: иначе не понять, когда отпускать. */
		if (!cfg()->led && s_mode != LED_SETUP) {
			r = g = b = 0;
		}
		if (s_hold != HOLD_NONE) {
			bool on = esp_timer_get_time() / 1000 % 200 < 100;

			r = g = b = 0;
			if (s_hold == HOLD_PRESSED) {
				r = g = b = MAX_LEVEL / 2;
			} else if (s_hold == HOLD_AUTO) {
				b = on ? MAX_LEVEL : 0;
			} else {
				r = on ? MAX_LEVEL : 0;
			}
		}
		if (r != lr || g != lg || b != lb) {
#if !CONFIG_ZU_BOARD_STICKS3
			for (size_t i = 0; i < NPINS; i++) {
				if (s_led[i]) {
					led_strip_set_pixel(s_led[i], 0, r, g, b);
					led_strip_refresh(s_led[i]);
				}
			}
#endif
			lr = r, lg = g, lb = b;
		}
		vTaskDelay(pdMS_TO_TICKS(20));
	}
}

void led_init(void)
{
#if !CONFIG_ZU_BOARD_STICKS3 /* там на GPIO38 и 48 подсветка и питание */
	for (size_t i = 0; i < NPINS; i++) {
		led_strip_config_t sc = {
			.strip_gpio_num = PINS[i], .max_leds = 1, .led_model = LED_MODEL_WS2812,
		};
		led_strip_rmt_config_t rc = { .resolution_hz = 10 * 1000 * 1000 };

		/* Без индикации работать можно, поэтому ошибка не фатальна. */
		if (led_strip_new_rmt_device(&sc, &rc, &s_led[i]) != ESP_OK) {
			s_led[i] = NULL;
			ESP_LOGW("led", "GPIO%d не завёлся", PINS[i]);
		}
	}
#endif
	led_set(LED_CONNECTING);
	xTaskCreate(led_task, "led", 3072, NULL, 3, NULL);
}
