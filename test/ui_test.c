/* cc -Wall -Wextra -fsanitize=address,undefined -I main test/ui_test.c main/ui.c main/ui_text.c main/qrcodegen.c main/fw_pkg.c -o test/ui_test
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
		   .ver = "1.5.1-dev", .pct = -1, .found = -1, .batt = 82 }, u;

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
	/* Батарейка: пустая, полная, на зарядке, заряд неизвестен */
	static const int LEVEL[] = { 0, 5, 30, 31, 60, 100, -1 };

	for (int i = 0; i < 14; i++) {
		char name[16];

		u = b, u.batt = LEVEL[i % 7], u.usb = i >= 7;
		snprintf(name, sizeof(name), "50-batt-%02d", i);
		shot(name, &u);
	}
	/* Поиск, скачивание, меню */
	u = b, u.busy = true, u.job = UI_SCAN, u.found = 2, u.tick = 20;
	strcpy(u.text, "🔍 Ищу узлы рядом, около 10 секунд…");
	shot("30-scan", &u);
	u.found = -1, u.job = UI_DOWNLOAD, u.pct = 63, u.usb = true;
	strcpy(u.text, "⬇️ Скачиваю xiao_nrf52840-repeater-OTA-cb056ec58.zip…");
	shot("31-download", &u);
	static ui_item_t it[8] = {
		{ "Найти узлы", 0 }, { "Узлы рядом: 3", 0 }, { "Прошить несколько", 0 }, { "Прошивки в памяти: 8", 0 },
		{ "Последний релиз", 0 }, { "Журнал: 12", 0 }, { "Обновлятор", 0 }, { "Закрыть", 0 } };
	static ui_item_t nd[4] = { { "OTA: XIAO nRF52840 · 4F:2A", UI_DOT_GREEN }, { "OTA: Репитер балкон · RAK4631 · 11:22", UI_DOT_YELLOW },
		{ "ShadoW T1000-E", UI_DOT_RED }, { "Искать снова", 0 } };
	ui_menu_t m = { .title = "МЕНЮ", .items = it, .n = 8 };

	u = b, u.menu = &m;
	shot("40-menu", &u);
	m.sel = 6;
	shot("41-menu-down", &u);
	m = (ui_menu_t){ .title = "УЗЛЫ РЯДОМ", .items = nd, .n = 4, .sel = 1 };
	shot("42-nodes", &u);
	for (u.tick = 0; u.tick < 300; u.tick++) { /* бегущая строка */
		shot("43-nodes-moving", &u);
	}
	u.tick = 45;
	shot("43-nodes-moving", &u);
	static ui_item_t yn[2] = { { "Нет", 0 }, { "Да, залить", 0 } };
	{ /* всё, что узнали о компаньоне: пункт прокручивается до конца */
		static ui_item_t bt[] = { { "Дача", UI_DOT_GREEN },
			{ "MeshCore-Дача на крыше · T1000-E · v1.18.3-zephcore · 🔋 78% (3.95v)", UI_DOT_YELLOW } };

		m = (ui_menu_t){ .title = "УЗЛЫ РЯДОМ", .items = bt, .n = 2, .sel = 1 };
		shot("70-batt", &u);
		for (int k = 0; k < 6; k++) {
			char nm[16];

			u.tick += 25;
			snprintf(nm, sizeof(nm), "71-batt-%d", k);
			shot(nm, &u);
		}
		u.tick -= 150;
	}
	{ /* загрузчик: красный пункт */
		static ui_item_t w[] = { { "⚠️ ThinkNode M6 · загрузчик 0.9.2", 0, true }, { "ThinkNode M6 · репитер", UI_DOT_GREEN, false },
			{ "⚠️ XIAO nRF52840 · загрузчик", 0, true } }, y[] = { { "Нет", 0, false }, { "Да, я уверен", 0, true } };

		m = (ui_menu_t){ .title = "ПАМЯТЬ", .items = w, .n = 3 };
		shot("72-boot", &u);
		m = (ui_menu_t){ .title = "ТОЧНО?", .items = y, .n = 2, .sel = 1, .note = "⚠️ Не отключай узел: может не включиться" };
		shot("73-boot-sure", &u);
	}
	m = (ui_menu_t){ .title = "ТОЧНО?", .items = yn, .n = 2, .sel = 1, .note = "XIAO nRF52840 · репитер\nв Репитер балкон на крыше дома" };
	shot("44-confirm", &u);
	m.n = 1, m.sel = 0;
	memset(m.note, 'Q', sizeof(m.note) - 1);
	shot("45-note", &u);
	u.busy = true, u.stopping = true, u.pct = 12, u.job = UI_FLASH;
	strcpy(u.text, "📋 Узел 1 из 3: Репитер ⏳ Заливаю прошивку…");
	shot("46-stopping", &u);
	/* QR-коды и новые прошивки */
	static char q[2][UI_QR];
	static ui_item_t qi[2] = { { "1. WiFi", 0 }, { "2. Вход", 0 } };

	ui_wifi_qr(q[0], UI_QR, "ZephCore Updater", "a;b\\c:d\"e,f");
	assert(!strcmp(q[0], "WIFI:T:WPA;S:ZephCore Updater;P:a\\;b\\\\c\\:d\\\"e\\,f;;"));
	ui_wifi_qr(q[0], UI_QR, "ZephCore Updater", "zephcore");
	strcpy(q[1], "http://192.168.1.33");
	m = (ui_menu_t){ .items = qi, .n = 2, .qr = q };
	u = b, u.menu = &m;
	shot("60-qr-wifi", &u);
	m.sel = 1;
	shot("61-qr-page", &u);
	u = b, u.mode = UI_SETUP;
	char pass[65];
	memset(pass, ';', 64), pass[64] = 0;
	ui_wifi_qr(u.qr, UI_QR, "ZephCore-Updater-Config", pass);
	shot("62-qr-longest", &u);
	ui_wifi_qr(u.qr, UI_QR, "ZephCore-Updater-Config", "zephcore");
	shot("63-qr-setup", &u);
	u = b, u.sleeping = true;
	shot("65-sleep", &u);
	static const struct { int64_t s; const char *t; } UP[] = {
		{ 0, "меньше минуты" }, { 59, "меньше минуты" }, { 60, "1 мин" }, { 3599, "59 мин" }, { 3600, "1 ч 0 мин" },
		{ 86399, "23 ч 59 мин" }, { 86400, "1 д 0 ч" }, { 183600, "2 д 3 ч" },
	};
	for (size_t i = 0; i < sizeof(UP) / sizeof(UP[0]); i++) {
		char up[32];

		ui_uptime(up, sizeof(up), UP[i].s);
		assert(!strcmp(up, UP[i].t));
	}
	u = b, u.leaving = true, u.uptime = 86399;
	shot("66-leaving", &u);
	u.low = true, u.batt = 5;
	shot("66-low", &u);
	u = b, u.leaving = u.reboot = true;
	shot("66-reboot", &u);
	u = b, u.busy = true, u.denied = true, u.pct = 12, u.job = UI_FLASH;
	strcpy(u.text, "Заливаю прошивку");
	shot("67-denied", &u);
	u = b, u.outdated = 3;
	shot("64-outdated", &u);
	strcpy(u.fresh, "1.6.2");
	shot("68-fresh", &u);
	u.mode = UI_LOCAL, strcpy(u.fresh, "10.20.30-beta.4");
	shot("69-fresh-long", &u);
	/* Все сообщения о ходе дела помещаются: до 3 строк по 24 знака */
	static const char *const WORK[] = {
		"🔍 Ищу узлы рядом, около 10 секунд…", "🔗 Подключаюсь к узлу Репитер балкон на крыше дома и узнаю плату…",
		"🔋 Спрашиваю заряд, узел 2 из 3: MeshCore-Дача…",
		"⏳ Обновляю себя…", "⬇️ Скачиваю обновлятор 1.5.1…", "⏳ Подключаюсь к узлу по BLE…",
		"🔗 Подключаюсь к узлу и перевожу его в OTA, это до полутора минут…",
		"🕐 Выставляю компаньону часы и отправляю advert…", "⏳ Готово, проверяю, запустился ли узел…",
		"⏳ Ушёл на точку узла, пару минут меня не будет в сети…", "⏳ Заливаю прошивку…",
		"↩️ Возвращаю узел без прошивки…", "🔍 Смотрю последний релиз…", "📶 Ищу роутер, около 15 секунд…",
		"🔍 Проверяю обновления…", "⬆️ Загружаю thinknode_m3-companion-OTA-f2d631bf1.zip…",
		"⬇️ Скачиваю lilygo_techo-companion-433-OTA-f2d631bf1.zip…", "💾 Достаю из памяти t1000_e-companion-OTA-f2d631bf1.zip…",
		"🧹 Стираю всё, не выключай плату…", "💾 Сохраняю в память rak4631-repeater-OTA-f2d631bf1.zip…",
		"🔍 В памяти прошивки нет, смотрю релиз…", "⬇️ Сохраняю релиз, 3 из 8\nxiao_nrf52840-repeater-OTA-f2d631bf1.zip",
		"🧠 Отвечаю на вопрос в Telegram…",
	};
	static const char *const RES[] = {
		"✅ Залито, компаньон запустился, версия v1.17.1-zephcore.\n\n🕐 Часы выставил, 📡 advert на всю сеть отправил.",
		"✅ Залито, компаньон запустился, версия v1.17.1-zephcore.\n\n🪫 24% (3.46v)\n🕐 Часы выставил, 📡 advert на всю сеть отправил.",
		"✅ Залито, компаньон запустился, версия v1.18.4-zephcore.\n\n🔋 100% (4.18v) ⚡\n🕐 Часы выставил, 📡 advert на всю сеть отправил.",
		"✅ Залито, компаньон запустился.\n\n⚠️ Часы и advert: не вижу узел в эфире",
		"✅ Очередь: прошито 1 из 1\n\n✅ ShadoW T1000-E\n\nПроверь версии через удалённый CLI.",
		"❌ Очередь: прошито 1 из 3, остановился на ошибке\n\n✅ Балкон\n❌ ShadoW M8\n⏸ Гараж\n\n❌ PIN не подошёл. Проверь его в узле (get pin) и в настройках обновлятора\n\nУзел не тронут, работает как раньше.\n\n⏸ Эти узлы не тронуты.",
		"✅ Очередь: прошито 1 из 1\n\n✅ Балкон\n     🔋 78% (3.95v)\n\nПроверь версии через удалённый CLI.",
		"✅ Очередь: прошито 1 из 1\n\n✅ Балкон\n\nПрошиты, но часы и advert не удались:\n⚠️ Балкон: advert отправил, но часы узел не принял",
		"❌ Не смог подключиться к узлу. Отключи его от телефона и подойди ближе\n\nУзел не тронут, работает как раньше.",
		"❌ Весь релиз не поместится: нужно 3760 КБ, есть 3000 КБ.\nСохрани нужные файлы по одному или удали лишние.",
		"✅ Подключился к роутеру",
	};
	char t[256], full[300];

	for (int i = 0; i < 2 * (int)(sizeof(WORK) / sizeof(WORK[0])); i++) {
		const int k = i / 2;

		snprintf(full, sizeof(full), "%s%s", i % 2 ? "📋 Узел 2 из 3: Репитер балкон на крыше дома\n\n" : "", WORK[k]);
		ui_short(t, sizeof(t), full, false);
		int rows = 1, cols = 0;

		for (const char *c = t; *c; c++) {
			cols = *c == '\n' ? 0 : cols + ((*c & 0xC0) != 0x80);
			rows += *c == '\n';
			assert(cols <= 27); /* эмодзи с пробелом не рисуются */
		}
		assert(rows <= 3);
		if (i < 2 || k == 5 || k == 15 || k == 20) {
			printf("%s\n--\n", t);
		}
		if (i == 2 || i == 11 || i == 30 || i == 40) {
			char name[24];

			u = b, u.busy = true, u.job = i < 30 ? UI_WORK : UI_DOWNLOAD, u.pct = i < 30 ? -1 : 40;
			strcpy(u.text, t);
			snprintf(name, sizeof(name), "70-work-%02d", i);
			shot(name, &u);
		}
	}
	for (int i = 0; i < (int)(sizeof(RES) / sizeof(RES[0])); i++) {
		char name[24];

		u = b, u.result = RES[i][1] == '\x9d' ? UI_ERROR : UI_OK; /* ❌ */
		ui_short(u.text, sizeof(u.text), RES[i], true);
		snprintf(name, sizeof(name), "71-result-%d", i);
		shot(name, &u);
	}
	for (size_t n = 1; n < 40; n++) { /* короткий буфер не портит память */
		ui_short(t, n, RES[3], true);
		ui_short(t, n, WORK[1], false);
	}
	puts("ui: ок");
}
