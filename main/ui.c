#include "ui.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "font10x20.h"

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
	int lo = 0, hi = FONT_N - 1;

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

static void line(int row, const char *s, uint16_t color) { text(0, ROW(row), s, COLS, color); }

/* Перенос по словам, не больше rows строк. */
static void wrap(int row, int rows, const char *s, uint16_t color)
{
	char out[COLS * 4 + 1];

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

static void bar(const ui_t *u, const char *title, uint16_t color)
{
	char b[8] = "";

	fill(0, 0, UI_W, BAR, color);
	if (u->usb) {
		strcpy(b, "USB");
	} else if (u->batt >= 0) {
		snprintf(b, sizeof(b), "%d%%", u->batt > 100 ? 100 : u->batt);
	}
	int n = (int)strlen(b);

	text(4, 3, title, COLS - 1 - n, WHITE);
	text(UI_W - 4 - n * FONT_W, 3, b, n, !u->usb && u->batt <= 15 ? YELLOW : WHITE);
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

void ui_render(const ui_t *u, uint16_t *px)
{
	static const struct { const char *title; uint16_t color; } MODE[] = {
		[UI_SETUP] = { "НАСТРОЙКА", BLUE },
		[UI_CONNECTING] = { "ИЩУ РОУТЕР", AMBER },
		[UI_ROUTER] = { "РОУТЕР", GREEN },
		[UI_LOCAL] = { "АВТОНОМНО", CYAN },
		[UI_NODE] = { "СЕТЬ УЗЛА", VIOLET },
	};
	char b[64];

	s_px = px;
	fill(0, 0, UI_W, UI_H, BLACK);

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

	bar(u, u->result == UI_OK ? "ГОТОВО" : u->result == UI_ERROR ? "ОШИБКА" : MODE[u->mode].title,
	    u->result == UI_OK ? GREEN : u->result == UI_ERROR ? RED : MODE[u->mode].color);

	if (u->text[0] && (u->busy || u->result != UI_NONE)) {
		wrap(0, u->pct >= 0 ? 3 : 5, u->text, WHITE);
		if (u->pct >= 0) {
			progress(u->pct);
		}
		return;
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
		break;
	case UI_CONNECTING:
		line(0, u->ssid, WHITE);
		line(1, "Подключаюсь…", GREY);
		break;
	case UI_NODE:
		line(0, u->ssid, WHITE);
		break;
	}
	snprintf(b, sizeof(b), "v%s", u->ver);
	line(4, b, GREY);
}
