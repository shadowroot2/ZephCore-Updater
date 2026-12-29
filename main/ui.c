#include "ui.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "font10x20.h"
#include "qrcodegen.h"

#define RGB(r, g, b) ((uint16_t)(((r) & 0xF8) << 8 | ((g) & 0xFC) << 3 | (b) >> 3))
#define BLACK  RGB(0, 0, 0)
#define WHITE  RGB(255, 255, 255)
#define GREY   RGB(150, 150, 150)
#define DARK   RGB(45, 45, 45)
#define GREEN  RGB(0, 150, 60)
#define CYAN   RGB(0, 130, 160)
#define AQUA   RGB(90, 220, 255)
#define YELLOW RGB(255, 210, 60)
#define AMBER  RGB(170, 105, 0)
#define VIOLET RGB(125, 50, 190)
#define BLUE   RGB(30, 80, 210)
#define RED    RGB(200, 30, 30)
/* Меню: почти чёрный фон и синий блок с белым текстом, как кнопка "Set Up Your Device". */
#define MC_BG    RGB(0x0A, 0x0A, 0x0F)
#define MC_BLUE  RGB(0x25, 0x39, 0x85)
#define MC_LINE  RGB(0x1E, 0x1E, 0x2D)
#define MC_TEXT  RGB(0xBE, 0xC4, 0xDA)
#define MC_HINT  RGB(0x70, 0x7E, 0xAF)

#define COLS (UI_W / FONT_W)
#define BAR  26
#define ROW(n) (BAR + 3 + (n) * 21) /* строки 0..4 */

static uint16_t *s_px;

static void fill(int x, int y, int w, int h, uint16_t c)
{
	c = (uint16_t)(c << 8 | c >> 8);
	for (int j = y; j < y + h && j < UI_H; j++) {
		for (int i = x; i < x + w && i < UI_W; i++) {
			s_px[j * UI_W + i] = c;
		}
	}
}

/* Следующий символ UTF-8. Битый байт даёт 0xFFFD, конец строки - 0. */
static uint32_t next(const char **p)
{
	const uint8_t *s = (const uint8_t *)*p;
	int n = s[0] < 0x80 ? 0 : (s[0] & 0xE0) == 0xC0 ? 1 : (s[0] & 0xF0) == 0xE0 ? 2
		: (s[0] & 0xF8) == 0xF0 ? 3 : -1;
	uint32_t c = n <= 0 ? s[0] : s[0] & (0x3F >> n);

	if (!s[0]) {
		return 0;
	}
	for (int i = 1; i <= n; i++) {
		if ((s[i] & 0xC0) != 0x80) {
			n = -1;
			break;
		}
		c = c << 6 | (s[i] & 0x3F);
	}
	*p += n < 0 ? 1 : n + 1;
	return n < 0 ? 0xFFFD : c;
}

static const uint16_t *glyph(uint32_t c)
{
	/* Из эмодзи рисуем только ⚡ (узел на зарядке) и ⚠ */
	static const uint16_t BOLT[FONT_H] = { [5] = 0x0600, 0x0C00, 0x1800, 0x3000, 0x7E00, 0x0C00, 0x1800, 0x3000, 0x6000, 0x4000 };
	static const uint16_t WARN[FONT_H] = { [5] = 0x0C00, 0x1E00, 0x1200, 0x3300, 0x2D00, 0x6D80, 0x4C80, 0xC0C0, 0x8C40, 0xFFC0 };
	int lo = 0, hi = FONT_N - 1;

	if (c == 0x26A1 || c == 0x26A0) {
		return c == 0x26A1 ? BOLT : WARN;
	}

	while (lo <= hi) {
		int m = (lo + hi) / 2;

		if (FONT_CODE[m] == c) {
			return FONT_BITS[m];
		}
		if (FONT_CODE[m] < c) {
			lo = m + 1;
		} else {
			hi = m - 1;
		}
	}
	return NULL;
}

/* В сообщениях для чата есть эмодзи, в шрифте их нет: пропускаем вместе с пробелом после них. */
static uint32_t next_shown(const char **p)
{
	bool skipped = false;

	for (;;) {
		uint32_t c = next(p);

		if (c == 0 || c == '\n') {
			return c;
		}
		if (c == 0xFE0F) { /* довесок к ⚠️: пробел после него нужен */
			continue;
		}
		if (!glyph(c)) {
			skipped = true;
		} else if (!(skipped && c == ' ')) {
			return c;
		}
	}
}

static int width(const char *s)
{
	int n = 0;

	while (next_shown(&s)) {
		n++;
	}
	return n;
}

/* Не больше max символов. Не поместилось - в конце многоточие. */
static void text(int x, int y, const char *s, int max, uint16_t color)
{
	int len = width(s);

	for (int i = 0; i < max; i++, x += FONT_W) {
		uint32_t c = next_shown(&s);

		if (!c) {
			return;
		}
		const uint16_t *g = glyph(i == max - 1 && len > max ? 0x2026 : c);

		for (int r = 0; g && r < FONT_H; r++) {
			for (int b = 0; b < FONT_W; b++) {
				if (g[r] & (0x8000 >> b)) {
					fill(x + b, y + r, 1, 1, color);
				}
			}
		}
	}
}

static int s_rows; /* сколько строк нарисовал последний wrap() */

static void line(int row, const char *s, uint16_t color) { text(0, ROW(row), s, COLS, color); }

/* Перенос по словам, не больше rows строк. */
static void wrap(int row, int rows, const char *s, uint16_t color)
{
	char out[COLS * 4 + 1];

	s_rows = 0;
	for (int end = row + rows; row < end; row++) {
		const char *p = s, *cut = NULL, *resume = NULL;
		size_t o = 0, o_cut = 0;
		int n = 0;
		uint32_t c;

		/* Пустые строки и пробелы в начале не показываем. */
		for (const char *q = p; (c = next_shown(&q)) == ' ' || c == '\n'; p = q) {
		}
		if (!c) {
			return;
		}
		s_rows++;
		if (row == end - 1) { /* последняя строка: остаток с многоточием */
			static char rest[256];

			snprintf(rest, sizeof(rest), "%s", p);
			for (char *q = rest; *q; q++) {
				*q = *q == '\n' ? ' ' : *q;
			}
			line(row, rest, color);
			return;
		}
		for (;;) {
			const char *q = p;

			c = next_shown(&q);
			if (c == 0 || c == '\n') {
				cut = p, resume = q, o_cut = o;
				break;
			}
			if (c == ' ') {
				cut = p, resume = q, o_cut = o;
			}
			if (n == COLS) {
				break;
			}
			/* Пишем символ заново в UTF-8: в шрифте нет ничего длиннее трёх байт. */
			if (c < 0x80) {
				out[o++] = (char)c;
			} else if (c < 0x800) {
				out[o++] = (char)(0xC0 | c >> 6);
				out[o++] = (char)(0x80 | (c & 0x3F));
			} else {
				out[o++] = (char)(0xE0 | c >> 12);
				out[o++] = (char)(0x80 | (c >> 6 & 0x3F));
				out[o++] = (char)(0x80 | (c & 0x3F));
			}
			n++;
			p = q;
		}
		if (!cut) { /* слово длиннее строки */
			o_cut = o;
			resume = p;
		}
		out[o_cut] = 0;
		line(row, out, color);
		s = resume;
	}
}

static void bolt(int x, int y, uint16_t color)
{
	static const uint8_t B[] = { 0x06, 0x0C, 0x18, 0x30, 0x7E, 0x0C, 0x18, 0x30, 0x60, 0x40 };

	for (int r = 0; r < (int)sizeof(B); r++) {
		for (int b = 0; b < 8; b++) {
			if (B[r] & 0x80 >> b) {
				fill(x + b, y + r, 1, 1, color);
			}
		}
	}
}

#define BATT_W 54 /* помещаются молния и "100%" */

/* Батарейка: заливка по уровню, проценты поверх, от USB ещё и молния. */
static void battery(const ui_t *u)
{
	const int x = UI_W - 4 - 3 - BATT_W, y = 2, h = BAR - 4, in = BATT_W - 4;
	const int pct = u->batt > 100 ? 100 : u->batt;
	const bool charge = u->usb && pct >= 0;
	char b[8] = "USB";

	if (pct < 0 && !u->usb) {
		return; /* заряд пока неизвестен */
	}
	fill(x, y, BATT_W, h, WHITE);
	fill(x + BATT_W, y + 6, 3, h - 12, WHITE);
	fill(x + 2, y + 2, in, h - 4, BLACK);
	if (pct >= 0) {
		snprintf(b, sizeof(b), "%d%%", pct);
		fill(x + 2, y + 2, in * pct / 100, h - 4,
		     pct <= 30 ? RED : GREEN);
	}
	const int n = (int)strlen(b), w = n * FONT_W + (charge ? 9 : 0);
	int tx = x + (BATT_W - w) / 2;

	if (charge) {
		bolt(tx, y + 6, YELLOW);
		tx += 9;
	}
	text(tx, y + 1, b, n, WHITE);
}

static void bar(const ui_t *u, const char *title, uint16_t color)
{
	fill(0, 0, UI_W, BAR, color);
	text(4, 3, title, (UI_W - 4 - BATT_W - 10) / FONT_W, WHITE);
	battery(u);
}

static void progress(int pct)
{
	char b[8];

	pct = pct > 100 ? 100 : pct;
	snprintf(b, sizeof(b), "%d%%", pct);
	fill(4, 108, 180, 18, DARK);
	fill(4, 108, 180 * pct / 100, 18, VIOLET);
	text(UI_W - 4 - (int)strlen(b) * FONT_W, 107, b, 4, WHITE);
}

/* Сколько осталось, неизвестно: отрезок бегает туда и обратно. */
static void sweep(unsigned tick, uint16_t color)
{
	const int run = UI_W - 8 - 50, p = (int)(tick * 5 % (2 * run));

	fill(4, 108, UI_W - 8, 18, DARK);
	fill(4 + (p < run ? p : 2 * run - p), 108, 50, 18, color);
}

/* Пункт под курсором длиннее строки: стоит секунду, едет, стоит, начинает сначала. */
static void moving(int x, int y, const char *s, int max, unsigned t, uint16_t color)
{
	const int extra = width(s) - max;
	int skip = 0;

	if (extra > 0) {
		const unsigned hold = 20, step = 4, total = 2 * hold + extra * step;

		t %= total;
		skip = t < hold ? 0 : t > hold + extra * step ? extra : (int)((t - hold) / step);
	}
	while (skip-- > 0) {
		next_shown(&s);
	}
	/* text() поставил бы многоточие: ограничиваем самой строкой. */
	char cut[96];
	const char *e = s;

	for (int i = 0; i < max && next_shown(&e); i++) {
	}
	snprintf(cut, sizeof(cut), "%.*s", (int)(e - s), s);
	text(x, y, cut, max, color);
}

void ui_wifi_qr(char *out, size_t len, const char *ssid, const char *pass)
{
	const char *part[] = { "WIFI:T:WPA;S:", ssid, ";P:", pass, ";;" };
	size_t n = 0;

	for (int i = 0; i < 5; i++) {
		for (const char *c = part[i]; *c && n + 2 < len; c++) {
			if (i % 2 && strchr("\\;,:\"", *c)) {
				out[n++] = '\\';
			}
			out[n++] = *c;
		}
	}
	out[n] = 0;
}

/* QR слева во всю высоту, пояснения справа. */
static void qr(const char *s, const char *const *hint, int n)
{
	enum { MAX_VER = 10 };
	static uint8_t code[qrcodegen_BUFFER_LEN_FOR_VERSION(MAX_VER)], tmp[sizeof(code)];
	static char cur[UI_QR];
	static bool ok;

	if (strcmp(cur, s) != 0) { /* считаем один раз, а не в каждом кадре */
		snprintf(cur, sizeof(cur), "%s", s);
		ok = qrcodegen_encodeText(s, tmp, code, qrcodegen_Ecc_LOW, 1, MAX_VER, qrcodegen_Mask_AUTO, true);
	}
	fill(0, 0, UI_H, UI_H, WHITE);
	if (ok) {
		const int size = qrcodegen_getSize(code), k = UI_H / (size + 4), at = (UI_H - size * k) / 2;

		for (int y = 0; y < size; y++) {
			for (int x = 0; x < size; x++) {
				if (qrcodegen_getModule(code, x, y)) {
					fill(at + x * k, at + y * k, k, k, BLACK);
				}
			}
		}
	}
	for (int i = 0; i < n; i++) {
		text(UI_H + 4, 3 + i * 22, hint[i], (UI_W - UI_H - 4) / FONT_W, i ? GREY : WHITE);
	}
}

static void menu(const ui_t *u)
{
	static const uint16_t DOT[] = { BLACK, RGB(0, 210, 90), YELLOW, RGB(240, 60, 60) };
	const ui_menu_t *m = u->menu;
	char b[24] = "";
	int row = 0;

	if (m->qr) {
		const char *hint[] = { m->items[m->sel].text, "наведи", "камеру", "", "синяя:",
				       m->sel < m->n - 1 ? "ещё код" : "закрыть" };

		qr(m->qr[m->sel], hint, sizeof(hint) / sizeof(hint[0]));
		return;
	}
	if (m->n > 1) {
		snprintf(b, sizeof(b), "%d/%d", m->sel + 1, m->n);
	}
	fill(0, 0, UI_W, UI_H, MC_BG);
	fill(0, BAR - 2, UI_W, 1, MC_LINE);
	text(4, 2, m->title, COLS - 1 - (int)strlen(b), WHITE);
	text(UI_W - 4 - (int)strlen(b) * FONT_W, 2, b, 8, MC_HINT);

	if (m->note[0]) { /* пунктам оставляем хотя бы две строки, если их столько есть */
		const int max = 4 - (m->n > 1 ? 2 : m->n);

		wrap(0, max, m->note, MC_TEXT);
		row = s_rows;
	}
	const int rows = 4 - row, top = m->sel >= rows ? m->sel - rows + 1 : 0;

	for (int i = top; i < m->n && i < top + rows; i++, row++) {
		const ui_item_t *it = &m->items[i];
		const int x = it->dot ? 14 : 2, max = (UI_W - x) / FONT_W;

		if (i == m->sel) {
			for (int k = 0; k < 21; k++) { /* скруглённые углы */
				static const uint8_t R[] = { 4, 2, 1, 1 };
				const int e = k < 21 - 1 - k ? k : 21 - 1 - k, in = e < 4 ? R[e] : 0;

				fill(in, ROW(row) - 1 + k, UI_W - 2 * in, 1, it->warn ? RED : MC_BLUE);
			}
			moving(x, ROW(row), it->text, max, u->tick - m->since, WHITE);
		} else {
			text(x, ROW(row), it->text, max, it->warn ? RGB(255, 100, 100) : MC_TEXT);
		}
		if (it->dot) {
			fill(3, ROW(row) + 6, 7, 7, DOT[it->dot]);
		}
	}
	text(15, ROW(4), "1: ↓  2: ↑  держи: ок", 21, MC_HINT);
}

/* Справа внизу: своя версия, а если вышла новая - она. */
static void version(const ui_t *u)
{
	char b[48];

	if (u->fresh[0]) {
		snprintf(b, sizeof(b), "Обновление: %s", u->fresh);
	} else {
		snprintf(b, sizeof(b), "v%s", u->ver);
	}
	const int w = width(b), n = w < COLS ? w : COLS - 1;

	text(UI_W - 2 - n * FONT_W, UI_H - FONT_H - 1, b, n, u->fresh[0] ? YELLOW : GREY);
}

void ui_render(const ui_t *u, uint16_t *px)
{
	static const struct { const char *title; uint16_t color; } MODE[] = {
		[UI_SETUP] = { "НАСТРОЙКА", BLUE },
		[UI_CONNECTING] = { "ИЩУ РОУТЕР", AMBER },
		[UI_ROUTER] = { "РОУТЕР", MC_BLUE },
		[UI_LOCAL] = { "АВТОНОМНО", CYAN },
		[UI_NODE] = { "СЕТЬ УЗЛА", VIOLET },
	}, JOB[] = {
		[UI_WORK] = { "РАБОТАЮ", VIOLET },
		[UI_SCAN] = { "ПОИСК", BLUE },
		[UI_DOWNLOAD] = { "СКАЧИВАНИЕ", CYAN },
		[UI_FLASH] = { "ЗАЛИВКА", VIOLET },
	};
	char b[64];

	s_px = px;
	fill(0, 0, UI_W, UI_H, BLACK);

	if (u->leaving && u->reboot) {
		bar(u, "ПЕРЕЗАГРУЗКА", DARK);
		line(1, "Сейчас вернусь", WHITE);
		return;
	}
	if (u->leaving) {
		bar(u, "ВЫКЛЮЧАЮСЬ", DARK);
		line(1, u->low ? "Аккумулятор сел," : "Включить: нажми", WHITE);
		line(2, u->low ? "подключи зарядку" : "кнопку питания", WHITE);
		char up[32], row[48];

		ui_uptime(up, sizeof(up), u->uptime);
		snprintf(row, sizeof(row), "Работал %s", up);
		line(4, row, WHITE);
		return;
	}
	if (u->sleeping) {
		bar(u, "СОН", DARK);
		line(1, "Нажми синюю кнопку,", WHITE);
		line(2, "чтобы проснуться", WHITE);
		return;
	}
	if (u->hold != UI_HOLD_NONE) {
		if (u->hold == UI_HOLD_PRESSED) {
			bar(u, "КНОПКА", DARK);
			line(1, "Держи 3 с: автопрошивка", WHITE);
			line(2, "Держи 10 с: сброс", WHITE);
		} else if (u->hold == UI_HOLD_AUTO) {
			bar(u, "АВТОПРОШИВКА", BLUE);
			line(1, "Отпусти: начну заливку", WHITE);
			line(3, "Держи дальше: сброс", GREY);
		} else {
			bar(u, "СБРОС", RED);
			line(1, "Отпусти: сотру", WHITE);
			line(2, "настройки", WHITE);
		}
		return;
	}

	if (u->qr[0]) {
		static const char *const HINT[] = { "WiFi для", "настройки", "", "наведи", "камеру", "KEY1:текст" };

		qr(u->qr, HINT, sizeof(HINT) / sizeof(HINT[0]));
		return;
	}
	if (u->busy && u->text[0]) {
		bar(u, u->denied ? "ЖДИ, РАБОТАЮ" : u->stopping ? "ОСТАНОВЛЮСЬ" : JOB[u->job].title,
		    u->denied ? RED : u->stopping ? AMBER : JOB[u->job].color);
		wrap(0, u->found >= 0 ? 2 : 3, u->text, WHITE);
		if (u->found >= 0) {
			snprintf(b, sizeof(b), "Найдено: %d", u->found);
			line(2, b, AQUA);
		}
		if (u->pct >= 0) {
			progress(u->pct);
		} else {
			sweep(u->tick, JOB[u->job].color);
		}
		return;
	}
	if (u->result != UI_NONE) {
		bar(u, u->result == UI_OK ? "ГОТОВО" : "ОШИБКА", u->result == UI_OK ? GREEN : RED);
		if (u->text[0]) {
			wrap(0, 5, u->text, WHITE);
			return;
		}
	} else if (u->menu) {
		menu(u);
		return;
	} else {
		bar(u, u->mode == UI_SETUP ? "НАСТРОЙКА KEY1:QR" : MODE[u->mode].title, MODE[u->mode].color);
	}

	switch (u->mode) {
	case UI_SETUP:
		line(0, "1. Подключись к WiFi:", GREY);
		line(1, u->ssid, WHITE);
		snprintf(b, sizeof(b), "Пароль: %s", u->pass[0] ? u->pass : "заданный тобой");
		line(2, b, WHITE);
		line(3, "2. Открой в браузере:", GREY);
		line(4, u->addr, AQUA);
		return;
	case UI_LOCAL:
		snprintf(b, sizeof(b), "WiFi: %s", u->ssid);
		line(0, b, WHITE);
		snprintf(b, sizeof(b), "Пароль: %s", u->pass[0] ? u->pass : "заданный тобой");
		line(1, b, WHITE);
		line(2, u->addr, AQUA);
		snprintf(b, sizeof(b), "Подключено: %d", u->clients);
		line(3, b, u->clients ? WHITE : GREY);
		break;
	case UI_ROUTER:
		line(0, u->ssid, WHITE);
		line(1, u->addr, AQUA);
		line(2, u->tg == UI_TG_UP ? "Telegram: на связи"
			: u->tg == UI_TG_DOWN ? "Telegram: нет связи" : "Telegram: выключен",
		     u->tg == UI_TG_DOWN ? YELLOW : u->tg == UI_TG_UP ? WHITE : GREY);
		if (u->outdated) {
			snprintf(b, sizeof(b), "Новые прошивки: %d", u->outdated);
			line(3, b, YELLOW);
		}
		break;
	case UI_CONNECTING:
		line(0, u->ssid, WHITE);
		line(1, "Подключаюсь…", GREY);
		break;
	case UI_NODE:
		line(0, u->ssid, WHITE);
		break;
	}
	version(u);
}
