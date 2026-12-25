#include "chat.h"

#include <stdio.h>
#include <string.h>

#include "cfg.h"
#include "net.h"
#include "nodes.h"
#include "outbox.h"
#include "tg.h"

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define SLOTS 4
#define TRIES 5 /* раз в 5 секунд: после WiFi OTA домашняя сеть поднимается не сразу */

typedef struct {
	char text[1700];
	uint32_t job, ver;
	bool result, keep;
	bool lost; /* отправить не вышло, ждёт chat_save() */
} slot_t;

static const char *TAG = "chat";
EXT_RAM_BSS_ATTR static slot_t s_q[SLOTS]; /* первым уходит s_q[0] */
static int s_n;
static uint32_t s_job, s_ver;
static SemaphoreHandle_t s_mx;

static void lock(void) { xSemaphoreTake(s_mx, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_mx); }

static void drop_first(void)
{
	s_n--;
	memmove(&s_q[0], &s_q[1], s_n * sizeof(s_q[0]));
}

static bool put(const char *text, bool result, bool keep)
{
	bool ok = true;

	lock();
	slot_t *s = s_n ? &s_q[s_n - 1] : NULL;

	if (!s || s->job != s_job || s->result) {
		ok = s_n < SLOTS;
		s = ok ? &s_q[s_n++] : NULL;
	}
	if (s) {
		strlcpy(s->text, text, sizeof(s->text));
		s->job = s_job;
		s->ver = ++s_ver;
		s->result = result;
		s->keep = keep;
		s->lost = false;
	}
	unlock();
	return ok;
}

void chat_begin(void) { s_job++; }

void chat_say(const char *text)
{
	if (s_mx && tg_online()) {
		put(text, false, false);
	}
}

void chat_result(const char *text, bool keep)
{
	if (!cfg()->tg) {
		return;
	}
	if (!(s_mx && tg_online() && put(text, true, keep)) && keep) {
		outbox_add(text);
	}
}

void chat_flush(uint32_t ms)
{
	for (uint32_t t = 0; s_mx && s_n && t < ms; t += 100) {
		vTaskDelay(pdMS_TO_TICKS(100));
	}
}

void chat_save(void)
{
	if (!s_mx || !s_n || !s_q[0].lost || !op_try(OP_SYS, 0)) {
		return;
	}
	lock();
	if (s_n && s_q[0].lost) {
		outbox_add(s_q[0].text);
		drop_first();
	}
	unlock();
	op_end();
}

static void chat_task(void *arg)
{
	EXT_RAM_BSS_ATTR static slot_t now;
	uint32_t job = 0;
	int msg = 0, tries = 0;

	for (;;) {
		lock();
		const bool any = s_n && !s_q[0].lost;

		if (any) {
			now = s_q[0];
		}
		unlock();
		if (!any) {
			vTaskDelay(pdMS_TO_TICKS(100));
			continue;
		}
		if (now.job != job) {
			job = now.job;
			msg = tries = 0;
		}
		bool ok = false;

		if (net_connected() && !net_on_node() && tg_online()) {
			ok = msg && tg_edit(msg, now.text, NULL);
			if (!ok) {
				msg = tg_send(now.text, NULL);
				ok = msg != 0;
			}
		}
		tries = ok ? 0 : tries + 1;
		lock();
		if (s_q[0].ver != now.ver) {
			tries = 0; /* пока отправляли, текст обновился: шлём новый */
		} else if (ok || (!now.result && tries >= TRIES)) {
			drop_first();
			tries = 0;
		} else if (tries >= TRIES) {
			ESP_LOGW(TAG, "итог не дошёл");
			if (now.keep) {
				s_q[0].lost = true;
			} else {
				drop_first();
			}
			tries = 0;
		}
		unlock();
		if (!ok) {
			vTaskDelay(pdMS_TO_TICKS(5000));
		}
	}
}

void chat_start(void)
{
	s_mx = xSemaphoreCreateMutex();
	/* Приоритет ниже заданий: сначала работа, потом рассказ о ней. */
	if (s_mx && xTaskCreateWithCaps(chat_task, "chat", 12288, NULL, 4, NULL, MALLOC_CAP_SPIRAM) != pdPASS) {
		ESP_LOGE(TAG, "нет памяти: отчётов в чате не будет");
		vSemaphoreDelete(s_mx);
		s_mx = NULL;
	}
}
