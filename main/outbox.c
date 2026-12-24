#include "outbox.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "esp_log.h"

#ifndef OUTBOX_PATH
#define OUTBOX_PATH "/lib/.outbox" /* файлы с точки в списке прошивок не видны */
#endif
#define SEP "\n\n➖➖➖\n\n"

static const char *TAG = "outbox";
static char s_text[3500]; /* с заголовком помещается в одно сообщение Telegram (4096) */

bool outbox_any(void) { return s_text[0] != 0; }
const char *outbox_text(void) { return s_text; }

void outbox_load(void)
{
	FILE *f = fopen(OUTBOX_PATH, "rb");
	size_t n = f ? fread(s_text, 1, sizeof(s_text) - 1, f) : 0;

	s_text[n] = 0;
	if (f) {
		fclose(f);
	}
}

/* Через временное имя: обрыв питания не испортит прежний файл. */
static bool save(void)
{
	FILE *f = fopen(OUTBOX_PATH ".tmp", "wb");
	bool ok = f && fputs(s_text, f) >= 0;

	if (f && fclose(f) != 0) {
		ok = false;
	}
	return ok && rename(OUTBOX_PATH ".tmp", OUTBOX_PATH) == 0;
}

void outbox_add(const char *text)
{
	const size_t sep = strlen(SEP), len = strlen(text);

	if (!len || len >= sizeof(s_text)) {
		return;
	}
	while (s_text[0] && strlen(s_text) + sep + len >= sizeof(s_text)) {
		const char *next = strstr(s_text, SEP);

		if (next) {
			memmove(s_text, next + sep, strlen(next + sep) + 1);
		} else {
			s_text[0] = 0;
		}
	}
	if (s_text[0]) {
		strcat(s_text, SEP);
	}
	strcat(s_text, text);
	if (!save()) {
		ESP_LOGW(TAG, "не записалось, помню до перезагрузки");
	}
}

void outbox_clear(void)
{
	s_text[0] = 0;
	unlink(OUTBOX_PATH);
}
