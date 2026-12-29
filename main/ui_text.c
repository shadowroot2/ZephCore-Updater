/* Сообщения пишутся для чата, на экране 24 знака в строке: ход дела - 3 строки, итог - 5. Здесь те же
 * сообщения коротко. Чего в таблице нет, показывается как есть. */
#include "ui.h"

#include <stdio.h>
#include <string.h>

#include "fw_pkg.h"

#define COLS 24

/* from - начало сообщения. "%s" в to - то, что стоит в нём дальше, до tail или до конца строки;
 * "%f" - то же, но это имя файла прошивки: "XIAO nRF52840, репитер". */
typedef struct { const char *from, *tail, *to; } map_t;

static const map_t WORK[] = {
	{ "Подключаюсь к узлу и перевожу", NULL, "Перевожу узел в OTA,\nдо полутора минут" },
	{ "Подключаюсь к узлу по BLE", NULL, "Подключаюсь к узлу" },
	{ "Подключаюсь к узлу ", " и узнаю плату", "Узнаю плату узла\n%s" },
	{ "Спрашиваю заряд, узел ", "…", "Спрашиваю заряд,\nузел %s" },
	{ "Выставляю компаньону часы", NULL, "Ставлю узлу часы\nи шлю advert" },
	{ "Готово, проверяю", NULL, "Проверяю запуск узла" },
	{ "Ушёл на точку узла", NULL, "Шью по WiFi узла,\nдо двух минут" },
	{ "Заливаю загрузчик", NULL, "Заливаю загрузчик,\nузел не отключай" },
	{ "Узел меняет загрузчик", NULL, "Узел меняет загрузчик,\nне отключай его" },
	{ "Заливаю прошивку", NULL, "Заливаю прошивку" },
	{ "Ищу узлы рядом", NULL, "Ищу узлы рядом" },
	{ "Возвращаю узел", NULL, "Возвращаю узел\nбез прошивки" },
	{ "Ищу роутер", NULL, "Ищу роутер" },
	{ "Скачиваю обновлятор ", "…", "Обновлятор %s" },
	{ "Скачиваю ", "…", "%f" },
	{ "Сохраняю релиз, ", "\n", "Файл %s" },
	{ "Сохраняю в память ", "…", "Сохраняю в память\n%f" },
	{ "Достаю из памяти ", "…", "Беру из памяти\n%f" },
	{ "Загружаю ", "…", "Загружаю файл\n%f" },
	{ "В памяти прошивки нет", NULL, "Ищу прошивку в релизе" },
	{ "Стираю всё", NULL, "Стираю всё,\nне выключай" },
	{ "Отвечаю на вопрос", NULL, "Отвечаю в Telegram" },
};

static const map_t RESULT[] = {
	{ "Загрузчик и прошивка обновлены", NULL, "Загрузчик и прошивка\nобновлены" },
	{ "Загрузчик обновлён, а", NULL, "Загрузчик обновлён,\nа прошивка нет. Найди\nузел и залей её" },
	{ "Загрузчик обновлён, теперь", NULL, "Загрузчик обновлён.\nТеперь залей узлу\nпрошивку" },
	{ "Загрузчик остался прежним", NULL, "Загрузчик остался\nпрежним, попробуй\nещё раз" },
	{ "Загрузчик записан, но", NULL, "Загрузчик записан, но\nузел не виден. Найди его\nчерез минуту" },
	{ "Загрузчик в узле прежний", NULL, "Не вышло: загрузчик\nпрежний, а прошивка\nстёрта. Найди узел\nи залей её" },
	{ "В узле другой SoftDevice", NULL, "Другой SoftDevice,\nшить не стал" },
	{ "под другой SoftDevice", NULL, "Прошивка узла под другой\nSoftDevice, шить не стал" },
	{ "PIN не подошёл", NULL, "PIN не подошёл.\nПроверь его в узле\nи в настройках" },
	{ "Не смог подключиться к узлу", NULL, "Нет связи с узлом.\nОтключи его от телефона\nи подойди ближе" },
	{ "Узел не дал подключиться", NULL, "Узел не пустил по PIN.\nПопробуй ещё раз" },
	{ "Узел подключился без проверки", NULL, "Узел не спросил PIN,\nкоманды не отправляю" },
	{ "Узел ушёл в OTA, но", NULL, "Узел в OTA, но не виден.\nПодойди ближе\nи найди его снова" },
	{ "Узел перезагрузился, но не", NULL, "Узел не вошёл в OTA.\nНужен загрузчик OTAFIX" },
	{ "Прошивка узла не принимает", NULL, "Прошивка узла старая.\nПереведи его в OTA сам:\nstart ota" },
	{ "это ESP32", NULL, "Компаньоны на ESP32\nпо BLE не обновляю" },
	{ "плата мне незнакома", NULL, "Плата незнакома,\nпрошить не смогу" },
	{ "Загрузчик от другой платы", NULL, "Загрузчик другой платы,\nпрошивать не стал" },
	{ "Весь релиз не поместится", NULL, "Весь релиз не влезет.\nСохрани нужные файлы\nпо одному" },
	{ "Прошивка записана и CRC", NULL, "Записано, но узел снова\nв загрузчике. Найди его\nи верни без прошивки" },
	{ "Узел снова в загрузчике", NULL, "Рабочей прошивки в узле\nнет, залей её заново" },
	{ "Обновлятор занят", NULL, "Обновлятор занят,\nпопробуй позже" },
	{ "Список или файл изменился", NULL, "Список изменился,\nвыбери ещё раз" },
	{ "Роутер не пустил", NULL, "Роутер не ответил,\nостаюсь в своей сети" },
	{ "Роутер не найден", NULL, "Роутер не найден,\nостаюсь в своей сети" },
	{ "GitHub просит подождать", NULL, "GitHub просит подождать,\nпопробуй через час" },
};

/* Добавить с новой строки не больше cols знаков; не влезло - многоточие. */
static void add(char *out, size_t len, const char *s, size_t n, int cols)
{
	size_t o = strlen(out), end = 0, cut = 0;
	int seen = 0;

	while (end < n && s[end]) {
		if (((unsigned char)s[end] & 0xC0) != 0x80) {
			cut = seen == cols - 1 ? end : cut;
			if (seen++ == cols) {
				break;
			}
		}
		end++;
	}
	const bool over = seen > cols;

	snprintf(out + o, len - o, "%s%.*s%s", o ? "\n" : "", (int)(over ? cut : end), s, over ? "…" : "");
}

/* "LilyGo T-Echo · компаньон": не влезает в строку - роль на следующей, если место ещё есть. */
static void add_file(char *out, size_t len, const char *file)
{
	char label[96];
	int n = 0, rows = out[0] != 0;

	fw_name_label(file, label, sizeof(label));
	for (const char *c = label; *c; c++) {
		n += ((unsigned char)*c & 0xC0) != 0x80;
	}
	for (const char *c = out; *c; c++) {
		rows += *c == '\n';
	}
	char *dot = n > COLS && rows < 2 ? strstr(label, " · ") : NULL;

	if (dot) {
		add(out, len, label, (size_t)(dot - label), COLS);
		add(out, len, dot + strlen(" · "), sizeof(label), COLS);
	} else {
		add(out, len, label, sizeof(label), COLS);
	}
}

static bool map(char *out, size_t len, const char *text, const map_t *m, int n)
{
	for (; n > 0; n--, m++) {
		const char *at = strstr(text, m->from);

		if (!at) {
			continue;
		}
		const char *arg = at + strlen(m->from), *end = m->tail ? strstr(arg, m->tail) : NULL;
		char val[128];

		snprintf(val, sizeof(val), "%.*s", end ? (int)(end - arg) : (int)strcspn(arg, "\n"), arg);
		for (const char *l = m->to; *l;) {
			const size_t k = strcspn(l, "\n");
			const char *p = memchr(l, '%', k);

			if (p && p[1] == 'f') {
				add_file(out, len, val);
			} else if (p) {
				char row[256];

				snprintf(row, sizeof(row), "%.*s%s", (int)(p - l), l, val);
				add(out, len, row, sizeof(row), COLS);
			} else {
				add(out, len, l, k, COLS);
			}
			l += k + (l[k] == '\n');
		}
		/* Имя файла из "Сохраняю релиз, 2 из 8\nфайл" */
		if (m->tail && m->tail[0] == '\n' && end) {
			add_file(out, len, end + 1);
		}
		return true;
	}
	return false;
}

#define MAP(out, len, text, t) map(out, len, text, t, sizeof(t) / sizeof((t)[0]))

/* Причина ошибки: коротко, а если такой в таблице нет - как есть. */
static void reason(char *out, size_t len, const char *s)
{
	if (!MAP(out, len, s, RESULT)) {
		const size_t o = strlen(out);

		snprintf(out + o, len - o, "%s%s", o ? "\n" : "", s);
	}
}

/* "Версия: 1.2.3" из "…, версия 1.2.3.\n" */
static void version(char *out, size_t len, const char *s)
{
	const char *v = strstr(s, ", версия ");
	char row[48];

	if (v) {
		v += strlen(", версия ");
		size_t n = strcspn(v, "\n");

		n -= n && v[n - 1] == '.';
		snprintf(row, sizeof(row), "Версия %.*s", (int)n, v);
		add(out, len, row, sizeof(row), COLS);
	}
}

/* "Заряд 78% (3.95v)" из "🔋 78% (3.95v)\n", на зарядке в конце ещё " ⚡" */
static void battery(char *out, size_t len, const char *s)
{
	const char *b = strstr(s, "🔋 "), *e = b ? b : strstr(s, "🪫 ");
	char row[80];

	if (e) {
		e += strlen("🔋 ");
		snprintf(row, sizeof(row), "Заряд %.*s", (int)strcspn(e, "\n"), e);
		add(out, len, row, sizeof(row), COLS);
	}
}

static void result(char *out, size_t len, const char *s)
{
	const char *q = strstr(s, "Очередь: п"), *p;

	if (q) {
		q += strlen("Очередь: ");
		snprintf(out, len, "П");
		snprintf(out + strlen(out), len - strlen(out), "%.*s", (int)strcspn(q + strlen("п"), ",\n"), q + strlen("п"));
		if ((p = strstr(s, "\n❌ ")) != NULL) { /* узел с ошибкой, причина - в конце */
			p += strlen("\n❌ ");
			add(out, len, p, strcspn(p, "\n"), COLS);
			if ((p = strstr(p, "\n\n❌ ")) != NULL) {
				reason(out, len, p + strlen("\n\n❌ "));
			}
		} else if ((p = strstr(s, "но часы и advert не удались:\n")) != NULL) {
			reason(out, len, p + strlen("но часы и advert не удались:\n"));
		} else if ((p = strstr(s, "\n✅ ")) != NULL && !strstr(p + 1, "\n✅ ")) { /* узел один */
			p += strlen("\n✅ ");
			add(out, len, p, strcspn(p, "\n"), COLS);
			battery(out, len, p);
		}
	} else if (strstr(s, "Залито, компаньон")) {
		add(out, len, "Прошит и запустился", 99, COLS);
		version(out, len, s);
		if ((p = strstr(s, "Часы и advert: ")) != NULL) {
			reason(out, len, p);
		} else {
			battery(out, len, s);
			add(out, len, "Часы и advert: готово", 99, COLS);
		}
	} else if (strstr(s, "Залито")) {
		add(out, len, "Прошит и запустился", 99, COLS);
		add(out, len, "Проверь версию в CLI", 99, COLS);
	} else {
		reason(out, len, s);
	}
}

/* "2 д 3 ч", "3 ч 15 мин", "15 мин" */
void ui_uptime(char *out, size_t len, int64_t sec)
{
	const int min = (int)(sec / 60), h = min / 60, d = h / 24;

	if (d) {
		snprintf(out, len, "%d д %d ч", d, h % 24);
	} else if (h) {
		snprintf(out, len, "%d ч %d мин", h, min % 60);
	} else if (min) {
		snprintf(out, len, "%d мин", min);
	} else {
		snprintf(out, len, "меньше минуты");
	}
}

void ui_short(char *out, size_t len, const char *text, bool res)
{
	const char *node = strstr(text, "Узел "), *of = node ? strstr(node, " из ") : NULL;
	int i, n;

	out[0] = 0;
	if (res) {
		result(out, len, text);
		return;
	}
	/* Очередь: "📋 Узел 2 из 3: Балкон\n\n⏳ …" */
	if (of && sscanf(node + strlen("Узел "), "%d", &i) == 1 && sscanf(of + strlen(" из "), "%d", &n) == 1) {
		const char *name = strstr(of, ": ");
		char row[128];

		if (name) {
			name += 2;
			snprintf(row, sizeof(row), "%d/%d %.*s", i, n, (int)strcspn(name, "\n"), name);
			add(out, len, row, sizeof(row), COLS);
			text = name + strcspn(name, "\n");
			text += strspn(text, "\n");
		}
	}
	if (!MAP(out, len, text, WORK)) {
		const size_t o = strlen(out);

		snprintf(out + o, len - o, "%s%s", o ? "\n" : "", text);
	}
}
