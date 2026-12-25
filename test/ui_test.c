/* cc -Wall -Wextra -fsanitize=address,undefined -I main test/ui_test.c main/ui.c -o test/ui_test
 * test/ui_test [папка] - рисует все экраны, в папку кладёт их картинками PPM */
#include "ui.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint16_t px[UI_W * UI_H + 2];
static const char *s_dir;

static int lit(void)
{
	int n = 0;

	for (int i = 0; i < UI_W * UI_H; i++) {
		n += px[i] != 0;
	}
	return n;
}

static void shot(const char *name, const ui_t *u)
{
	char path[256];

	px[UI_W * UI_H] = 0x5AA5; /* за край картинки не пишем */
	ui_render(u, px);
	assert(px[UI_W * UI_H] == 0x5AA5);
	assert(lit() >= UI_W * 26); /* шапка есть всегда */
	if (!s_dir) {
		return;
	}
	snprintf(path, sizeof(path), "%s/%s.ppm", s_dir, name);
	FILE *f = fopen(path, "wb");

	assert(f);
	fprintf(f, "P6 %d %d 255\n", UI_W, UI_H);
	for (int i = 0; i < UI_W * UI_H; i++) {
		int c = (px[i] >> 8 | px[i] << 8) & 0xFFFF;

		fputc((c >> 11) << 3, f), fputc((c >> 5 & 63) << 2, f), fputc((c & 31) << 3, f);
	}
	fclose(f);
}

int main(int argc, char **argv)
{
	ui_t b = { .mode = UI_ROUTER, .tg = UI_TG_UP, .ssid = "HomeWiFi_5G", .addr = "http://192.168.1.105",
		   .ver = "1.5.1-dev", .pct = -1, .batt = 82 }, u;

	s_dir = argc > 1 ? argv[1] : NULL;
	shot("01-router", &b);
	u = b, u.mode = UI_LOCAL, u.clients = 1, u.batt = 12;
	strcpy(u.ssid, "ZephCore Updater"), strcpy(u.pass, "zephcore"), strcpy(u.addr, "http://192.168.4.1");
	shot("02-local", &u);
	u.mode = UI_SETUP, u.usb = true;
	strcpy(u.ssid, "ZephCore-Updater-Config");
	shot("03-setup", &u);
	u = b, u.mode = UI_CONNECTING;
	shot("04-connecting", &u);
	u = b, u.busy = true, u.pct = 45;
	strcpy(u.text, "⏳ Заливаю прошивку…");
	shot("05-flash", &u);
	u.pct = 100, u.batt = 100;
	strcpy(u.text, "Узел 2 из 5: Репитер на балконе\n\n⏳ Заливаю прошивку… и ещё много слов, которые не поместятся");
	shot("06-flash-long", &u);
	u = b, u.busy = true;
	strcpy(u.text, "🔗 Подключаюсь к узлу и перевожу его в OTA, это до полутора минут…");
	shot("07-ota", &u);
	u = b, u.result = UI_OK;
	strcpy(u.text, "✅ Репитер балкон обновлён, узел перезагрузился");
	shot("08-ok", &u);
	u.result = UI_ERROR;
	strcpy(u.text, "❌ Узел не отвечает. Подойди ближе и повтори");
	shot("09-error", &u);
	u = b, u.hold = UI_HOLD_PRESSED;
	shot("10-hold", &u);
	u.hold = UI_HOLD_AUTO;
	shot("11-hold-auto", &u);
	u.hold = UI_HOLD_WIPE;
	shot("12-hold-wipe", &u);
	u = b, u.mode = UI_NODE, strcpy(u.ssid, "ZephCore-OTA");
	shot("13-node", &u);

	/* Неудобные строки: длинное слово, одни эмодзи, битый UTF-8, полный буфер */
	u = b, u.busy = true;
	memset(u.text, 'W', sizeof(u.text) - 1);
	shot("20-long-word", &u);
	strcpy(u.text, "🔗🔗 \n\n ");
	shot("21-emoji", &u);
	strcpy(u.text, "\xD0 \xF0\x9F \xFF конец \xD0");
	shot("22-broken", &u);
	for (size_t i = 0; i + 2 < sizeof(u.text); i += 2) {
		memcpy(u.text + i, "Ж", 3);
	}
	shot("23-full", &u);
	u = b, u.text[0] = 0;
	memset(u.ssid, 'S', 32), u.ssid[32] = 0;
	u.mode = UI_LOCAL;
	shot("24-ssid", &u);
	puts("ui: ок");
}
