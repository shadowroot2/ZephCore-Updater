#include "menu.h"

#include "board.h"

#if !CONFIG_ZU_BOARD_STICKS3
void menu_init(void) {}
#else

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "batch.h"
#include "cfg.h"
#include "chat.h"
#include "display.h"
#include "jrn.h"
#include "lib.h"
#include "net.h"
#include "nodes.h"
#include "release.h"
#include "sound.h"
#include "web.h"

#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_sleep.h"
#include "esp_wifi.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define STEP_MS   10
#define PRESS_MS  8    /* короче - дребезг. Быстрые нажатия бывают по 30 мс */
#define LONG_MS   600  /* держат KEY1 - выбрать */
#define DOUBLE_MS 220  /* второе нажатие KEY1 не позже - листаем вверх */
#define BACK_MS   400  /* KEY2 дольше - уже автопрошивка, см. button_task() */
#define IDLE_US   (20 * 1000000LL) /* забыли - закрываем меню */
#define RESULT_US (60 * 1000000LL) /* итог дела держим дольше: его надо прочитать */
#define MAX_ITEMS 80
#define DEPTH     8

static const char *TAG = "menu";

typedef enum { S_HOME, S_NODES, S_NODE, S_QUEUE, S_PICK, S_LIB, S_FILE, S_REL, S_LOG, S_ENTRY, S_SYS, S_BRIGHT, S_SLEEP, S_TZ, S_OLD, S_QR, S_CONFIRM } screen_t;

/* Что сделать с выбранным пунктом. */
typedef enum {
	C_NONE, C_BACK, C_CLOSE, C_OPEN, C_SCAN, C_ASK, C_NODE, C_NODE_FILE, C_LEAVE, C_QUEUE, C_TOGGLE, C_ALL,
	C_PICKED, C_GO, C_STAR, C_DEL, C_DEL_ALL, C_REL, C_SAVE, C_SAVE_ALL, C_AI, C_BRIGHT, C_BRIGHT_SET, C_SOUND, C_SLEEP, C_SLEEP_SET, C_SLEEP_NOW, C_TZ, C_TZ_SET, C_REBOOT, C_OFF, C_CHECK, C_UPD, C_HOME, C_SETUP,
	C_WIPE, C_WIPE_ALL, C_YES,
} cmd_t;

/* Куда идти, когда задание кончится. */
typedef enum { A_STAY, A_ROOT, A_NODES, A_NODE, A_QUEUE, A_LEARNED, A_REL } after_t;

typedef struct { screen_t id; int arg, sel; } frame_t;

static SemaphoreHandle_t s_mx; /* защищает то, что читает экран */
static ui_menu_t s_view;
static ui_item_t *s_items;
static struct { uint8_t cmd; int16_t arg; } s_cmd[MAX_ITEMS];
static frame_t s_stack[DEPTH];
static int s_depth;        /* 0 - закрыто */
static bool s_dirty;       /* экран пора собрать заново */
static uint32_t s_gen;     /* состояние, по которому собран экран */
static unsigned s_tick;

static bool s_result, s_ok; /* итог на экране */
static char s_text[512];

static bool s_wait;         /* ждём конца своего задания */
static after_t s_after;
static int s_after_arg;
static bool s_quiet;        /* удачный итог не показываем: виден по следующему экрану */
static uint32_t s_res_id;
static bool s_rel_tried;    /* релиз уже спрашивали: не вышло - работаем с памятью */
static volatile bool s_stop;

static bool s_on[MAX_DEV];  /* очередь: отмечен ли узел и какой файл ему */
static int s_src[MAX_DEV];
static bool s_sleep;        /* просят уснуть сейчас */
static bye_t s_bye;         /* просят выключиться или перезагрузиться */
static volatile int s_old;  /* сколько узлов отстали от релиза */
static uint32_t s_mask;     /* чьи платы сейчас узнаём */

/* Вопрос «точно?» и задание, которое начнётся после «да». */
/* danger - загрузчик: пункт красный. more - спросить ещё раз, этими словами. */
static struct { char note[256], yes[48], act[8], text[100]; int i; after_t after; bool danger; const char *more; } s_ask;

/* ---------- Сборка экрана ---------- */

static void add(cmd_t cmd, int arg, ui_dot_t dot, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static void add(cmd_t cmd, int arg, ui_dot_t dot, const char *fmt, ...)
{
	va_list ap;

	if (s_view.n >= MAX_ITEMS) {
		return;
	}
	ui_item_t *it = &s_items[s_view.n];

	va_start(ap, fmt);
	vsnprintf(it->text, sizeof(it->text), fmt, ap);
	va_end(ap);
	utf8_clean(it->text);
	it->dot = dot;
	it->warn = false;
	s_cmd[s_view.n].cmd = cmd;
	s_cmd[s_view.n].arg = (int16_t)arg;
	s_view.n++;
}

/* Последний добавленный пункт опасный. */
static void add_warn(bool on)
{
	if (on && s_view.n) {
		s_items[s_view.n - 1].warn = true;
	}
}

static ui_dot_t signal_of(const target_t *t)
{
	const int rssi = t->wifi ? t->ap.rssi : t->ble.rssi;

	return rssi >= -75 ? UI_DOT_GREEN : rssi >= -88 ? UI_DOT_YELLOW : UI_DOT_RED;
}

static void node_title(int i, char *out, size_t len)
{
	char name[64], info[128];

	node_describe(node_get(i), name, sizeof(name), info, sizeof(info));
	snprintf(out, len, "%s%s%s", name, info[0] ? " · " : "", info);
	utf8_clean(out);
}

/* Файлы, которые подходят узлу: из памяти, потом из релиза. */
static void add_files(int node, cmd_t cmd)
{
	char l[96], d[24];

	for (int pass = 0; pass < 2; pass++) {
		const int n = pass ? release_count() : lib_count(), base = pass ? BATCH_REL : 0;

		for (int k = 0; k < n; k++) {
			const bool boot = fw_boot_dfu(batch_src_name(base + k));

			if (batch_src_ok(node, base + k) && !(boot && cmd == C_PICKED)) { /* загрузчики в очередь не ставим */
				fw_name_label(batch_src_name(base + k), l, sizeof(l));
				add(cmd, base + k, batch_has(node, base + k) ? UI_DOT_GREEN : UI_DOT_NONE, "%s%s%s%s",
				    boot ? "⚠️ " : "", batch_src_date(base + k, d, false), l, pass ? " (релиз)" : "");
				add_warn(boot);
			}
		}
	}
}

static bool has_page(void);

static void build_home(void)
{
	strcpy(s_view.title, "МЕНЮ");
	add(C_SCAN, 0, 0, "Найти узлы");
	if (nodes_count()) {
		add(C_OPEN, S_NODES, 0, "Узлы рядом: %d", nodes_count());
		add(C_QUEUE, 0, 0, "Прошить несколько");
	}
	if (s_old) {
		add(C_OPEN, S_OLD, UI_DOT_YELLOW, "Новые прошивки: %d", s_old);
	}
	if (lib_ok()) {
		add(C_OPEN, S_LIB, 0, "Прошивки в памяти: %d", lib_count());
	}
	if (net_connected() && !net_local()) {
		add(C_REL, 0, 0, "Последний релиз");
	}
	add(C_OPEN, S_LOG, 0, "Журнал: %d", jrn_count());
	if (has_page()) {
		add(C_OPEN, S_QR, 0, "QR-код страницы");
	}
	add(C_BRIGHT, 0, 0, "Яркость: %d%%", cfg()->bright);
	add(C_SOUND, 0, 0, "Звук: %s", cfg()->sound ? "включён" : "выключен");
	if (cfg()->sleep_min) {
		add(C_SLEEP, 0, 0, "Сон: через %d мин", cfg()->sleep_min);
	} else {
		add(C_SLEEP, 0, 0, "Сон: выключен");
	}
	char zone[40];

	cfg_zone_label(-1, zone, sizeof(zone));
	add(C_TZ, 0, 0, "Часовой пояс: %s", zone);
	add(C_OPEN, S_SYS, self_new()[0] ? UI_DOT_YELLOW : 0, "Обновлятор");
	add(C_REBOOT, 0, 0, "Перезагрузить");
	add(C_OFF, 0, 0, "Выключить");
	add(C_CLOSE, 0, 0, "Закрыть");
}

static void build_nodes(void)
{
	char t[200];

	strcpy(s_view.title, "УЗЛЫ РЯДОМ");
	if (!nodes_count()) {
		strcpy(s_view.note, "Никого не нашёл. Отправь узлу start ota и ищи снова");
	}
	for (int i = 0; i < nodes_count(); i++) {
		node_title(i, t, sizeof(t));
		add(C_NODE, i, signal_of(node_get(i)), "%s%.150s", node_ready(node_get(i)) ? "OTA: " : "", t);
	}
	if (nodes_own()) {
		add(C_ASK, 0, 0, "Узнать заряд: %d", nodes_own());
	}
	add(C_SCAN, 0, 0, "Искать снова");
	add(C_BACK, 0, 0, "Назад");
}

static void build_node(int i)
{
	node_title(i, s_view.note, sizeof(s_view.note));
	strcpy(s_view.title, "ЧЕМ ПРОШИТЬ?");
	add_files(i, C_NODE_FILE);
	if (!s_view.n) {
		strlcat(s_view.note, ". Подходящих прошивок нет", sizeof(s_view.note));
	}
	if (node_get(i)->ble.dfu) {
		add(C_LEAVE, i, 0, "Вернуть без прошивки");
	}
	add(C_BACK, 0, 0, "Назад");
}

static void build_queue(void)
{
	char name[64], info[128], l[96], d[24];
	int on = 0, learn = 0;

	strcpy(s_view.title, "ПРОШИТЬ НЕСКОЛЬКО");
	for (int i = 0; i < nodes_count(); i++) {
		const int src = s_src[i];

		node_describe(node_get(i), name, sizeof(name), info, sizeof(info));
		if (src >= 0) {
			fw_name_label(batch_src_name(src), l, sizeof(l));
		}
		add(C_TOGGLE, i, signal_of(node_get(i)), "[%s] %.40s: %.60s%s", s_on[i] ? "x" : " ", name,

		    src >= 0 ? l : src == BATCH_LEARN ? "плату узнаю" : src == BATCH_ASK ? "выбери файл" : "нет файла",
		    batch_src_date(src, d, true));
		on += s_on[i];
		learn += s_on[i] && src == BATCH_LEARN;
	}
	add(C_ALL, 0, 0, "Отметить все");
	if (learn) {
		add(C_GO, 1, 0, "Дальше: узнать платы (%d)", learn);
	} else if (on) {
		add(C_GO, 0, 0, "Прошить: %d", on);
	}
	add(C_BACK, 0, 0, "Назад");
}

static void build_file(int i)
{
	const lib_file_t *f = lib_get(i);
	char d[24];

	const bool boot = fw_boot_dfu(f->name);

	strcpy(s_view.title, boot ? "ЗАГРУЗЧИК" : "ПРОШИВКА");
	snprintf(s_view.note, sizeof(s_view.note), "%s%s", batch_src_date(i, d, false), f->name);
	if (!boot) {
		add(C_STAR, i, 0, f->star ? "Снять отметку " BOARD_BTN : "Заливать по " BOARD_BTN);
	}
	add(C_DEL, i, 0, "Удалить");
	add(C_BACK, 0, 0, "Назад");
}

static void build_lib(void)
{
	char l[96], d[24];

	strcpy(s_view.title, "ПАМЯТЬ");
	if (!lib_count()) {
		strcpy(s_view.note, "Прошивок пока нет. Их можно взять из релиза");
	}
	for (int k = 0; k < lib_count(); k++) {
		fw_name_label(lib_get(k)->name, l, sizeof(l));
		add(C_OPEN, S_FILE | k << 8, lib_get(k)->star ? UI_DOT_YELLOW : 0, "%s%s%s",
		    fw_boot_dfu(lib_get(k)->name) ? "⚠️ " : "", l, batch_src_date(k, d, true));
		add_warn(fw_boot_dfu(lib_get(k)->name));
	}
	if (net_connected() && !net_local()) {
		add(C_REL, 0, 0, "Добавить из релиза");
	}
	if (lib_count() > 1) {
		add(C_DEL_ALL, 0, 0, "Удалить все");
	}
	add(C_BACK, 0, 0, "Назад");
}

static void build_rel(void)
{
	char l[96], d[24];
	uint32_t need, room;

	strcpy(s_view.title, "СОХРАНИТЬ В ПАМЯТЬ");
	if (!lib_release_fits(&need, &room)) {
		snprintf(s_view.note, sizeof(s_view.note), "Целиком не поместится: %u из %u КБ",
			 (unsigned)(room / 1024), (unsigned)(need / 1024));
	} else if (need) {
		add(C_SAVE_ALL, 0, 0, "Сохранить всё");
	}
	for (int k = 0; k < release_count(); k++) {
		const rel_file_t *f = release_file(k);
		const bool have = lib_has(f->name, f->size);

		fw_name_label(f->name, l, sizeof(l));
		add(have ? C_NONE : C_SAVE, k, have ? UI_DOT_GREEN : 0, "%s%s", l, batch_src_date(BATCH_REL + k, d, true));
	}
	add(C_BACK, 0, 0, "Назад");
}

static void build_log(void)
{
	char name[96];

	strcpy(s_view.title, "ЖУРНАЛ");
	if (!jrn_count()) {
		strcpy(s_view.note, "Здесь появятся узлы, которые я прошью");
	}
	for (int i = 0; i < jrn_count(); i++) {
		jrn_name(jrn_get(i), name, sizeof(name));
		add(C_OPEN, S_ENTRY | i << 8, jrn_get(i)->ok ? UI_DOT_GREEN : UI_DOT_RED, "%.90s", name);
	}
	add(C_BACK, 0, 0, "Назад");
}

static void build_entry(int i)
{
	const jrn_t *j = jrn_get(i);
	char age[40], l[96];

	jrn_age(j->when, age, sizeof(age));
	fw_name_label(j->file, l, sizeof(l));
	strcpy(s_view.title, j->ok ? "ПРОШИТ" : "НЕ ПРОШИТ");
	snprintf(s_view.note, sizeof(s_view.note), "%s, %s\n%s", age, l, j->err[0] ? j->err : j->file);
	if (jrn_is_last(i) && jrn_other_build(j)) {
		snprintf(s_view.note, sizeof(s_view.note), "Стоит %s, %s. В релизе новая сборка", l, age);
		add(C_SCAN, 0, 0, "Найти узел");
	}
	utf8_clean_text(s_view.note);
	add(C_BACK, 0, 0, "Назад");
}

static void build_sys(void)
{
	strcpy(s_view.title, "ОБНОВЛЯТОР");
	if (net_local()) {
		if (cfg()->ssid[0]) {
			add(C_HOME, 0, 0, "Подключиться к роутеру");
		}
	} else if (self_new()[0]) {
		add(C_UPD, 0, UI_DOT_GREEN, "Обновить до %s", self_new());
	} else {
		add(C_CHECK, 0, 0, "Проверить обновления");
	}
	if (cfg()->ai_key[0]) {
		add(C_AI, 0, 0, "ИИ-помощник: %s", cfg_ai() ? "включён" : "выключен");
	}
	add(C_SETUP, 0, 0, "Настройка WiFi и бота");
	add(C_WIPE, 0, 0, "Стереть настройки");
	add(C_WIPE_ALL, 0, 0, "Стереть всё");
	add(C_BACK, 0, 0, "Назад");
}

static bool is_old(int i) { return jrn_is_last(i) && jrn_other_build(jrn_get(i)); }

static void build_old(void)
{
	char name[96];

	strcpy(s_view.title, "НОВЫЕ ПРОШИВКИ");
	for (int i = 0; i < jrn_count(); i++) {
		if (is_old(i)) {
			jrn_name(jrn_get(i), name, sizeof(name));
			add(C_OPEN, S_ENTRY | i << 8, UI_DOT_YELLOW, "%.90s", name);
		}
	}
	add(C_SCAN, 0, 0, "Найти узлы");
	add(C_BACK, 0, 0, "Назад");
}

static char s_qr[2][UI_QR];

static bool has_page(void) { return cfg()->web && (net_local() || net_connected()); }

static void build_qr(void)
{
	esp_netif_ip_info_t ip = { 0 };
	esp_netif_t *n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
	int k = 0;

	if (net_local()) {
		ui_wifi_qr(s_qr[k++], UI_QR, LOCAL_SSID, cfg()->ap_pass);
		add(C_BACK, 0, 0, "1. WiFi");
		strcpy(s_qr[k], "http://192.168.4.1");
		add(C_BACK, 0, 0, "2. Вход");
	} else {
		if (n) {
			esp_netif_get_ip_info(n, &ip);
		}
		snprintf(s_qr[k], UI_QR, "http://" IPSTR, IP2STR(&ip.ip));
		add(C_BACK, 0, 0, "Страница");
	}
	s_view.qr = s_qr;
}

static const uint8_t SLEEP[] = { 0, 5, 15, 30, 60 }; /* минуты без дела */

static frame_t *top(void) { return &s_stack[s_depth - 1]; }

/* Номера узлов и файлов живут, пока не сменилось состояние: чужой поиск их сдвинул бы. */
static bool alive(const frame_t *f)
{
	switch (f->id) {
	case S_NODE: return f->arg < nodes_count();
	case S_PICK: return f->arg < nodes_count();
	case S_FILE: return f->arg < lib_count();
	case S_ENTRY: return f->arg < jrn_count();
	default: return true;
	}
}

/* Экраны без списков узлов, файлов и журнала: замок им не нужен, и чужая работа их не задерживает. */
static bool no_lock(screen_t id)
{
	return id == S_HOME || id == S_SYS || id == S_SLEEP || id == S_TZ || id == S_BRIGHT || id == S_QR || id == S_CONFIRM;
}

/* Собрать верхний экран. false - данные сейчас заняты, попробуем ещё раз. */
static bool build(void)
{
	const bool lock = !no_lock(top()->id);

	if (lock && !op_peek()) {
		return false;
	}
	xSemaphoreTake(s_mx, portMAX_DELAY);
	while (lock && s_depth > 1 && !alive(top())) {
		s_depth--;
	}
	frame_t *f = top();

	s_view.n = 0;
	s_view.note[0] = s_view.title[0] = 0;
	s_view.qr = NULL;
	switch (f->id) {
	case S_HOME: build_home(); break;
	case S_NODES: build_nodes(); break;
	case S_NODE: build_node(f->arg); break;
	case S_QUEUE: build_queue(); break;
	case S_PICK:
		strcpy(s_view.title, "КАКОЙ ФАЙЛ?");
		add_files(f->arg, C_PICKED);
		add(C_BACK, 0, 0, "Назад");
		break;
	case S_LIB: build_lib(); break;
	case S_FILE: build_file(f->arg); break;
	case S_REL: build_rel(); break;
	case S_LOG: build_log(); break;
	case S_ENTRY: build_entry(f->arg); break;
	case S_SYS: build_sys(); break;
	case S_SLEEP:
		strcpy(s_view.title, "СОН ОТ БАТАРЕИ");
		for (size_t k = 0; k < sizeof(SLEEP) / sizeof(SLEEP[0]); k++) {
			add(C_SLEEP_SET, SLEEP[k], SLEEP[k] == cfg()->sleep_min ? UI_DOT_GREEN : 0,
			    SLEEP[k] ? "Через %d мин" : "Не спать", SLEEP[k]);
		}
		add(C_SLEEP_NOW, 0, 0, "Уснуть сейчас");
		add(C_BACK, 0, 0, "Назад");
		break;
	case S_TZ:
		strcpy(s_view.title, "ЧАСОВОЙ ПОЯС");
		for (int k = 0; k < cfg_zone_count(); k++) {
			char zone[40];

			cfg_zone_label(k, zone, sizeof(zone));
			add(C_TZ_SET, k, strcmp(cfg_zone_name(k), cfg()->zone) ? 0 : UI_DOT_GREEN, "%s", zone);
		}
		add(C_BACK, 0, 0, "Назад");
		break;
	case S_OLD: build_old(); break;
	case S_QR: build_qr(); break;
	case S_BRIGHT: /* экран меняет яркость сразу, пока листают, см. menu_bright() */
		strcpy(s_view.title, "ЯРКОСТЬ");
		for (int p = 10; p <= 100; p += 10) {
			add(C_BRIGHT_SET, p, p == cfg()->bright ? UI_DOT_GREEN : 0, "%d%%", p);
		}
		break;
	case S_CONFIRM:
		strcpy(s_view.title, "ТОЧНО?");
		strlcpy(s_view.note, s_ask.note, sizeof(s_view.note));
		add(C_BACK, 0, 0, "Нет");
		add(C_YES, 0, 0, "%s", s_ask.yes);
		add_warn(s_ask.danger);
		break;
	}
	f->sel = f->sel < s_view.n ? f->sel : s_view.n - 1;
	s_view.sel = f->sel;
	s_view.since = s_tick;
	s_gen = core_gen();
	s_dirty = false;
	xSemaphoreGive(s_mx);
	if (lock) {
		op_unpeek();
	}
	return true;
}

static void push(screen_t id, int arg)
{
	if (s_depth < DEPTH) {
		s_stack[s_depth++] = (frame_t){ .id = id, .arg = arg };
	}
	s_dirty = true;
}

static void pop(void)
{
	xSemaphoreTake(s_mx, portMAX_DELAY);
	s_depth--;
	xSemaphoreGive(s_mx);
	s_dirty = true;
}

/* Вернуться к экрану id, а если его нет - открыть от корня. */
static void go(screen_t id)
{
	while (s_depth > 1 && top()->id != id) {
		s_depth--;
	}
	if (top()->id != id) {
		push(id, 0);
	}
	s_dirty = true;
}

/* ---------- Задания ---------- */

static void show(bool ok, const char *text)
{
	xSemaphoreTake(s_mx, portMAX_DELAY);
	strlcpy(s_text, text, sizeof(s_text));
	utf8_clean_text(s_text); /* могли разрезать букву пополам */
	s_ok = ok;
	s_result = true;
	xSemaphoreGive(s_mx);
}

static uint32_t res_id(bool *ok, char *out, size_t len)
{
	static op_status_t st; /* почти 2 КБ, для стека много */

	op_get_status(&st);
	*ok = st.res_ok;
	strlcpy(out, st.res, len);
	return st.res_id;
}

static void job(const char *act, int i, const char *text, after_t after, int arg, bool quiet)
{
	char t[8];
	bool ok;

	s_res_id = res_id(&ok, t, sizeof(t));
	s_stop = false;
	const char *err = web_menu_job(act, i, text, s_gen);

	if (err) {
		show(false, err);
		s_dirty = true;
		return;
	}
	s_wait = true;
	s_after = after;
	s_after_arg = arg;
	s_quiet = quiet;
}

/* Для выбора файла нужен список релиза. Не открылся - обойдёмся памятью. */
static bool need_release(after_t after, int arg)
{
	if (release_count() || s_rel_tried || net_local() || !net_connected()) {
		return false;
	}
	s_rel_tried = true;
	job("release", 0, "", after, arg, true);
	return true;
}

static void open_node(int i)
{
	char t[8];

	if (!node_usable(node_get(i))) { /* компаньон: плату знает только он сам */
		snprintf(t, sizeof(t), "%d", i);
		job("learn", 0, t, A_NODE, i, true);
	} else if (!need_release(A_NODE, i)) {
		go(S_NODES);
		push(S_NODE, i);
	}
}

static void open_queue(void)
{
	if (need_release(A_QUEUE, 0)) {
		return;
	}
	for (int i = 0; i < MAX_DEV; i++) {
		s_src[i] = i < nodes_count() ? batch_default(i) : BATCH_NONE;
		/* Компаньоны работают, и среди них бывают соседские: их отмечает человек. */
		s_on[i] = s_src[i] >= 0 && node_ready(node_get(i)) && !batch_has(i, s_src[i]);
	}
	s_depth = 1;
	push(S_QUEUE, 0);
}

static void job_done(void)
{
	char text[sizeof(s_text)];
	bool ok;
	const bool fresh = res_id(&ok, text, sizeof(text)) != s_res_id;

	s_wait = s_stop = false;
	s_gen = core_gen();
	s_dirty = true;
	if (fresh && (!ok || !s_quiet)) {
		show(ok, text);
	}
	ok |= !fresh;
	if (!s_depth) { /* пока ждали, меню закрыли */
		return;
	}
	switch (s_after) {
	case A_STAY: break;
	case A_ROOT: s_depth = 1, top()->sel = 0; break;
	case A_NODES: s_depth = 1; push(S_NODES, 0); break;
	case A_NODE:
		if (s_after_arg < nodes_count() && node_usable(node_get(s_after_arg))) {
			open_node(s_after_arg);
		}
		break;
	case A_QUEUE: open_queue(); break;
	case A_LEARNED:
		for (int i = 0; i < nodes_count(); i++) {
			if (s_mask & 1u << i) {
				s_src[i] = batch_default(i);
				s_on[i] = s_src[i] >= 0;
			}
		}
		break;
	case A_REL:
		if (ok) {
			s_depth = 1;
			push(S_REL, 0);
		}
		break;
	}
}

static void ask(const char *act, int i, const char *text, after_t after, const char *yes, const char *note)
{
	strlcpy(s_ask.act, act, sizeof(s_ask.act));
	strlcpy(s_ask.text, text, sizeof(s_ask.text));
	strlcpy(s_ask.yes, yes, sizeof(s_ask.yes));
	strlcpy(s_ask.note, note, sizeof(s_ask.note));
	utf8_clean_text(s_ask.note);
	s_ask.i = i;
	s_ask.after = after;
	s_ask.danger = false;
	s_ask.more = NULL;
	push(S_CONFIRM, 0);
}

static void ask_flash(int node, int src)
{
	char name[64], info[128], l[96], pair[16], note[256];

	node_describe(node_get(node), name, sizeof(name), info, sizeof(info));
	fw_name_label(batch_src_name(src), l, sizeof(l));
	snprintf(pair, sizeof(pair), "%d:%d", node, src);
	if (fw_boot_dfu(batch_src_name(src))) { /* на пояснение две строки по 24 знака */
		ask("batch", 0, pair, A_ROOT, "Сменить загрузчик", batch_default(node) >= 0
			? "⚠️ Сотру прошивку узла, потом залью новую" : "⚠️ Сотру прошивку узла, а замены ей нет");
		s_ask.danger = true;
		s_ask.more = "⚠️ Не отключай узел: может не включиться";
		return;
	}
	snprintf(note, sizeof(note), "%s\nв %s", l, name);
	ask("batch", 0, pair, A_ROOT, "Да, залить", note);
}

static void queue_go(bool learn)
{
	char list[100] = "", note[96];
	int n = 0, count = 0;

	s_mask = 0;
	for (int i = 0; i < nodes_count() && n < (int)sizeof(list) - 8; i++) {
		if (!s_on[i] || (learn != (s_src[i] == BATCH_LEARN))) {
			continue;
		}
		s_mask |= 1u << i;
		count++;
		n += learn ? snprintf(list + n, sizeof(list) - n, "%s%d", n ? "," : "", i)
			   : snprintf(list + n, sizeof(list) - n, "%s%d:%d", n ? "," : "", i, s_src[i]);
	}
	if (learn) {
		job("learn", 0, list, A_LEARNED, 0, true);
		return;
	}
	snprintf(note, sizeof(note), "Прошить узлов: %d. При ошибке остановлюсь", count);
	ask("batch", 0, list, A_ROOT, "Да, залить", note);
}

/* ---------- Кнопки ---------- */

static void choose(void)
{
	const cmd_t cmd = s_cmd[s_view.sel].cmd;
	const int arg = s_cmd[s_view.sel].arg;
	char t[200];

	switch (cmd) {
	case C_NONE: show(true, "Этот файл уже в памяти"); break;
	case C_BACK: pop(); break;
	case C_CLOSE: s_depth = 0; break;
	case C_OPEN: push((screen_t)(arg & 0xFF), arg >> 8); break;
	case C_SCAN:
		s_rel_tried = false;
		job("scan", 0, "", A_NODES, 0, true);
		break;
	case C_ASK: job("ask", 0, "", A_STAY, 0, false); break;
	case C_NODE: open_node(arg); break;
	case C_NODE_FILE: ask_flash(top()->arg, arg); break;
	case C_LEAVE: ask("leave", arg, "", A_ROOT, "Да, вернуть", "Узел запустит прежнюю прошивку"); break;
	case C_QUEUE: open_queue(); break;
	case C_TOGGLE:
		if (s_src[arg] == BATCH_ASK) {
			push(S_PICK, arg);
			break;
		}
		if (s_src[arg] == BATCH_NONE) {
			show(false, "Для этого узла нет подходящей прошивки");
		}
		s_on[arg] = !s_on[arg] && s_src[arg] != BATCH_NONE;
		s_dirty = true;
		break;
	case C_ALL:
		for (int i = 0; i < nodes_count(); i++) {
			s_on[i] = s_src[i] >= 0 || s_src[i] == BATCH_LEARN;
		}
		s_dirty = true;
		break;
	case C_PICKED:
		s_src[top()->arg] = arg;
		s_on[top()->arg] = true;
		pop();
		break;
	case C_GO: queue_go(arg); break;
	case C_STAR: job("star", arg, "", A_STAY, 0, true); break;
	case C_DEL:
		snprintf(t, sizeof(t), "Удалить %s?", lib_get(arg)->name);
		ask("del", arg, "", A_STAY, "Да, удалить", t);
		break;
	case C_DEL_ALL:
		snprintf(t, sizeof(t), "Удалить все прошивки: %d? Свои и отмеченные тоже", lib_count());
		ask("delall", 0, "", A_STAY, "Да, удалить все", t);
		break;
	case C_REL: job("release", 0, "", A_REL, 0, true); break;
	case C_SAVE: job("saverel", arg, "", A_STAY, 0, false); break;
	case C_SAVE_ALL: job("saveall", 0, "", A_STAY, 0, false); break;
	case C_AI:
		if (cfg_set_ai(!cfg_ai()) != ESP_OK) {
			show(false, "Не сохранилось");
		}
		s_dirty = true;
		break;
	case C_SOUND:
		if (cfg_set_sound(!cfg()->sound) != ESP_OK) {
			show(false, "Не сохранилось");
		} else if (cfg()->sound) {
			sound_play(SND_OK); /* сразу слышно, что включили */
		}
		s_dirty = true;
		break;
	case C_SLEEP: push(S_SLEEP, 0); break;
	case C_SLEEP_SET:
		if (cfg_set_sleep((uint8_t)arg) != ESP_OK) {
			show(false, "Не сохранилось");
		}
		pop();
		break;
	case C_SLEEP_NOW: s_sleep = true; break;
	case C_TZ:
		push(S_TZ, 0);
		top()->sel = cfg_zone_find(cfg()->zone[0] ? cfg()->zone : TZ_DEFAULT);
		top()->sel = top()->sel < 0 ? 0 : top()->sel;
		break;
	case C_TZ_SET:
		if (cfg_set_zone(arg) != ESP_OK) {
			show(false, "Не сохранилось");
		}
		pop();
		break;
	case C_REBOOT: ask("reboot", 0, "", A_STAY, "Да, перезагрузить", "Бот и страница ненадолго пропадут"); break;
	case C_OFF: ask("off", 0, "", A_STAY, "Да, выключить", "Включить потом: кнопкой питания"); break;
	case C_BRIGHT:
		push(S_BRIGHT, 0);
		top()->sel = cfg()->bright / 10 - 1;
		break;
	case C_BRIGHT_SET:
		if (cfg_set_bright((uint8_t)arg) != ESP_OK) {
			show(false, "Не сохранилось");
		}
		pop();
		break;
	case C_CHECK: job("check", 0, "", A_STAY, 0, false); break;
	case C_UPD: ask("upd", 0, "", A_STAY, "Да, обновить", "Скачаю новую версию и перезагружусь"); break;
	case C_HOME: job("home", 0, "", A_STAY, 0, false); break;
	case C_SETUP:
		ask("setup", 0, "", A_STAY, "Да, открыть", "Отключусь от роутера и открою сеть настройки");
		break;
	case C_WIPE:
		ask("wipe", 0, "", A_STAY, "Да, стереть", "Сотру WiFi, бота, пароли, PIN и ключ Gemini");
		break;
	case C_WIPE_ALL:
		ask("wipeall", 0, "", A_STAY, "Да, стереть всё", "Сотру настройки, прошивки, журнал и подписи");
		break;
	case C_YES:
		pop();
		if (s_ask.more) {
			strlcpy(s_ask.note, s_ask.more, sizeof(s_ask.note));
			strlcpy(s_ask.yes, "Да, я уверен", sizeof(s_ask.yes));
			s_ask.more = NULL;
			push(S_CONFIRM, 0);
			break;
		}
		if (strcmp(s_ask.act, "off") == 0 || strcmp(s_ask.act, "reboot") == 0) {
			s_bye = s_ask.act[0] == 'o' ? BYE_OFF : BYE_REBOOT; /* выполнит menu_task */
			break;
		}
		/* Удалённого файла больше нет: возвращаемся к списку. */
		if (strcmp(s_ask.act, "del") == 0) {
			pop();
		}
		job(s_ask.act, s_ask.i, s_ask.text, s_ask.after, 0, false);
		break;
	}
}

/* Список, где второе быстрое нажатие листает вверх. У QR-кодов шаг может закрыть экран: там только вниз. */
static bool in_list(void) { return s_depth && !s_result && !s_wait && !s_dirty && top()->id != S_QR; }

/* Пункт не трогает списки: выполняем, даже если они заняты. */
static bool free_cmd(void)
{
	switch (s_cmd[s_view.sel].cmd) {
	case C_BACK: case C_AI: case C_BRIGHT: case C_BRIGHT_SET: case C_SOUND: case C_SLEEP: case C_SLEEP_SET:
	case C_SLEEP_NOW: case C_TZ: case C_TZ_SET:
		return true;
	case C_OPEN:
		return no_lock((screen_t)(s_cmd[s_view.sel].arg & 0xFF));
	default:
		return false;
	}
}

/* step: 1 - вниз, -1 - вверх, 0 - не листаем */
static void on_key(int step, bool select, bool back)
{
	if (op_active() && s_wait) { /* идёт своё дело: можно только остановить очередь */
		if (select && batch_running()) {
			s_stop = true;
			batch_stop();
		}
		return;
	}
	if (s_result) {
		s_result = false;
		return;
	}
	if (!s_depth) {
		if (step || select) {
			push(S_HOME, 0);
		}
		return;
	}
	/* Выйти можно всегда, даже если списки сейчас заняты чужим делом. */
	if (back || (select && s_cmd[s_view.sel].cmd == C_CLOSE)) {
		if (back) {
			pop();
		} else {
			s_depth = 0;
		}
		return;
	}
	if (s_dirty) { /* экран ещё старый: не выбираем вслепую */
		return;
	}
	if (select && free_cmd()) {
		choose();
	} else if (select) {
		if (!op_peek()) { /* списки меняет кто-то другой */
			show(false, "Обновлятор занят, попробуй ещё раз");
			return;
		}
		const bool same = s_gen == core_gen();

		op_unpeek();
		if (same) {
			choose();
		} else {
			s_dirty = true;
		}
	} else if (step && top()->id == S_QR && s_view.sel == s_view.n - 1) {
		pop(); /* коды кончились: синяя закрывает */
	} else if (step) {
		xSemaphoreTake(s_mx, portMAX_DELAY);
		s_view.sel = (s_view.sel + step + s_view.n) % s_view.n;
		s_view.since = s_tick;
		top()->sel = s_view.sel;
		xSemaphoreGive(s_mx);
	}
}

/* Сравнить журнал с релизом, когда что-то из них сменилось. */
static void count_old(void)
{
	static uint32_t gen, rev;
	static bool known;

	if ((known && gen == core_gen() && rev == jrn_rev()) || op_active() || !op_peek()) {
		return;
	}
	int n = 0;

	for (int i = 0; i < jrn_count(); i++) {
		n += is_old(i);
	}
	s_old = n;
	gen = core_gen();
	rev = jrn_rev();
	known = true;
	op_unpeek();
}

/* Можно ли сейчас уйти. NULL - да, и замок наш: пока уходим, никто ничего не начнёт. */
static const char *may_leave(void)
{
	esp_ota_img_states_t st = ESP_OTA_IMG_VALID;

	/* Непроверенное обновление после перезапуска загрузчик счёл бы неудачным и вернул прежнюю версию. */
	esp_ota_get_state_partition(esp_ota_get_running_partition(), &st);
	if (st == ESP_OTA_IMG_PENDING_VERIFY) {
		return "Проверяю обновление, попробуй через минуту";
	}
	return op_active() || !op_try(OP_SYS, 500) ? "Обновлятор занят, попробуй позже" : NULL;
}

/* Глубокий сон: всё выключено, синяя кнопка включает плату заново. Возвращает причину, если спать нельзя. */
static const char *go_sleep(void)
{
	const char *err = may_leave();

	if (err) {
		return err;
	}
	ESP_LOGI(TAG, "засыпаю");
	if (cfg()->sound) {
		sound_off();
	}
	display_off();
	while (gpio_get_level(BOARD_MENU_GPIO) == 0) { /* иначе сразу проснётся */
		vTaskDelay(pdMS_TO_TICKS(STEP_MS));
	}
	esp_wifi_stop();
	rtc_gpio_pullup_en(BOARD_MENU_GPIO);
	rtc_gpio_pulldown_dis(BOARD_MENU_GPIO);
	esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON); /* подтяжка кнопки живёт там */
	esp_sleep_enable_ext1_wakeup_io(1ULL << BOARD_MENU_GPIO, ESP_EXT1_WAKEUP_ANY_LOW);
	esp_deep_sleep_start();
	return NULL;
}

/* Без дела и без USB столько минут, сколько задано. */
static bool sleepy(int64_t used)
{
	const int64_t us = cfg()->sleep_min * 60 * 1000000LL, op = op_used_us();

	return us && display_on_battery() && !op_active() && esp_timer_get_time() - (used > op ? used : op) > us &&
	       web_idle_s() >= cfg()->sleep_min * 60;
}

static void menu_task(void *arg)
{
	/* Время нажатия берём с часов, а не считаем проходами: под нагрузкой проход длиннее STEP_MS, и удержание
	 * сошло бы за короткое нажатие. */
	int64_t down1 = 0, down2 = 0, clicked = 0; /* clicked - когда отпустили после первого нажатия, ждём второе */
	bool held = false, cancelled = false;
	int64_t used = esp_timer_get_time();

	for (;; vTaskDelay(pdMS_TO_TICKS(STEP_MS))) {
		const int64_t now = esp_timer_get_time();
		bool select = false, back = false;
		int step = 0;

		if (gpio_get_level(BOARD_MENU_GPIO) == 0) {
			down1 = down1 ? down1 : now;
			if (!held && now - down1 >= LONG_MS * 1000LL) { /* сработает, не дожидаясь отпускания */
				select = held = true;
				if (clicked) { /* нажал и сразу зажал: шаг вниз и выбор */
					clicked = 0;
					on_key(1, false, false);
				}
			}
		} else if (down1) {
			const bool click = !held && now - down1 >= PRESS_MS * 1000LL;

			down1 = 0;
			held = false;
			if (click && clicked) {
				clicked = 0;
				step = -1;
			} else if (click && in_list()) {
				clicked = now;
			} else if (click) {
				step = 1;
			}
		} else if (clicked && now - clicked >= DOUBLE_MS * 1000LL) { /* второго не дождались */
			clicked = 0;
			step = in_list(); /* меню могло закрыться, пока ждали: заново его не открываем */
		}
		if (gpio_get_level(BOARD_BTN_GPIO) == 0) {
			down2 = down2 ? down2 : now;
			if (!cancelled && now - down2 >= BACK_MS * 1000LL) { /* это уже автопрошивка: её ход и итог важнее меню */
				cancelled = true;
				s_depth = 0;
				s_result = false;
			}
		} else if (down2) {
			back = !cancelled && now - down2 >= PRESS_MS * 1000LL;
			down2 = 0;
			cancelled = false;
		}
		if (step || select || back) {
			used = esp_timer_get_time();
			if (cfg()->sound && (s_depth || s_result || !back)) {
				sound_play(select ? SND_SELECT : back ? SND_BACK : SND_STEP);
			}
			on_key(step, select, back);
		}
		count_old();
		if (s_bye != BYE_NONE) {
			const char *err = may_leave();

			if (!err) {
				chat_flush(5000); /* итог последнего дела мог ещё не уйти в чат */
				display_bye(s_bye);
				vTaskSuspend(NULL);
			}
			s_bye = BYE_NONE;
			show(false, err);
		}
		if (s_sleep || sleepy(used)) {
			const bool asked = s_sleep;

			s_sleep = false;
			const char *err = go_sleep();

			if (asked && err) {
				show(false, err);
			}
			used = esp_timer_get_time(); /* не вышло: попробуем позже */
		}
		if (s_wait) {
			used = esp_timer_get_time();
			if (op_active()) {
				continue;
			}
			job_done();
		}
		/* Чужая работа сменила списки. Подтверждение устарело, остальное соберём заново. */
		if (s_depth && !s_wait && !s_dirty && s_gen != core_gen()) {
			s_depth = 1;
			s_dirty = true;
		}
		if (s_depth && s_dirty && !s_wait) {
			build();
		}
		if ((s_depth || s_result) && esp_timer_get_time() - used > (s_result || (s_depth && top()->id == S_QR) ? RESULT_US : IDLE_US)) {
			s_depth = 0;
			s_result = false;
		}
	}
}

/* ---------- Для экрана ---------- */

const ui_menu_t *menu_lock(unsigned tick)
{
	if (!s_mx) {
		return NULL;
	}
	xSemaphoreTake(s_mx, portMAX_DELAY);
	s_tick = tick;
	return s_depth && s_view.n ? &s_view : NULL;
}

void menu_unlock(void)
{
	if (s_mx) {
		xSemaphoreGive(s_mx);
	}
}

bool menu_result(bool *ok, char *out, size_t len)
{
	if (!s_mx) {
		return false;
	}
	xSemaphoreTake(s_mx, portMAX_DELAY);
	const bool r = s_result;

	*ok = s_ok;
	if (r) {
		strlcpy(out, s_text, len);
	}
	xSemaphoreGive(s_mx);
	return r;
}

int menu_outdated(void) { return s_old; }

int menu_bright(void)
{
	int p = cfg()->bright;

	if (s_mx) {
		xSemaphoreTake(s_mx, portMAX_DELAY);
		const int d = s_depth; /* меню закрывают без замка */

		if (d > 0 && !s_dirty && s_stack[d - 1].id == S_BRIGHT) {
			p = (s_view.sel + 1) * 10;
		}
		xSemaphoreGive(s_mx);
	}
	return p < 10 ? 10 : p > 100 ? 100 : p;
}

bool menu_stopping(void) { return s_stop && batch_running(); }

void menu_init(void)
{
	const gpio_config_t keys = {
		.pin_bit_mask = 1ULL << BOARD_MENU_GPIO | 1ULL << BOARD_BTN_GPIO,
		.mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE,
	};

	s_items = heap_caps_calloc(MAX_ITEMS, sizeof(*s_items), MALLOC_CAP_SPIRAM);
	s_mx = xSemaphoreCreateMutex();
	if (!s_items || !s_mx || gpio_config(&keys) != ESP_OK) {
		ESP_LOGE(TAG, "меню не завелось");
		return;
	}
	s_view.items = s_items;
	xTaskCreate(menu_task, "menu", 8192, NULL, 6, NULL); /* выше бота и заданий: не терять нажатия */
}
#endif
