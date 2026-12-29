#include "nodes.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "batch.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "fw_store.h"
#include "cfg.h"
#include "dl.h"
#include "jrn.h"
#include "led.h"
#include "lib.h"
#include "release.h"
#include "nvs.h"
#include "wifi_ota.h"

static const char *TAG = "main";
static target_t s_dev[MAX_DEV];
static int s_dev_n;
static uint32_t s_gen, s_scan_id;
/* Двоичный семафор, а не мьютекс: берёт задача веб-сервера, а отдаёт задача заливки. */
static SemaphoreHandle_t s_op;
static volatile bool s_active;
static SemaphoreHandle_t s_mx; /* защищает s_st */
static op_status_t s_st;

void nodes_init(void)
{
	s_op = xSemaphoreCreateBinary();
	xSemaphoreGive(s_op);
	s_mx = xSemaphoreCreateMutex();
	core_touch();
}

bool op_peek(void) { return xSemaphoreTake(s_op, pdMS_TO_TICKS(50)); }
void op_unpeek(void) { xSemaphoreGive(s_op); }
bool op_active(void) { return s_active; }
bool op_ready(void) { return s_op && s_mx; }

static void set_status(op_who_t who, int pct, const char *text)
{
	xSemaphoreTake(s_mx, portMAX_DELAY);
	s_st.who = who;
	s_st.pct = pct;
	snprintf(s_st.text, sizeof(s_st.text), "%s", text);
	utf8_clean_text(s_st.text);
	xSemaphoreGive(s_mx);
}

void op_status(int pct, const char *fmt, ...)
{
	char text[sizeof(s_st.text)];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(text, sizeof(text), fmt, ap);
	va_end(ap);
	set_status(s_st.who, pct, text);
}

static int s_from, s_to = 100;

void op_pct_range(int from, int to)
{
	s_from = from;
	s_to = to;
}

void op_pct(int pct)
{
	xSemaphoreTake(s_mx, portMAX_DELAY);
	s_st.pct = s_from + pct * (s_to - s_from) / 100;
	xSemaphoreGive(s_mx);
}

void op_result(bool ok, const char *text)
{
	xSemaphoreTake(s_mx, portMAX_DELAY);
	s_st.res_who = s_st.who;
	s_st.res_ok = ok;
	s_st.res_id++;
	snprintf(s_st.res, sizeof(s_st.res), "%s", text);
	utf8_clean_text(s_st.res);
	xSemaphoreGive(s_mx);
}

void op_get_status(op_status_t *out)
{
	if (!s_mx) { /* экран спрашивает и до nodes_init() */
		memset(out, 0, sizeof(*out));
		out->pct = -1;
		return;
	}
	xSemaphoreTake(s_mx, portMAX_DELAY);
	*out = s_st;
	xSemaphoreGive(s_mx);
}

static volatile int64_t s_used_at;

int64_t op_used_us(void) { return s_used_at; }

bool op_try(op_who_t who, uint32_t wait_ms)
{
	if (!xSemaphoreTake(s_op, pdMS_TO_TICKS(wait_ms))) {
		return false;
	}
	set_status(who, -1, "");
	op_pct_range(0, 100);
	s_active = true;
	if (who != OP_SYS) {
		s_used_at = esp_timer_get_time();
	}
	return true;
}

void op_end(void)
{
	s_active = false;
	set_status(OP_SYS, -1, "");
	xSemaphoreGive(s_op);
}

uint32_t core_gen(void) { return s_gen; }

void core_touch(void)
{
	uint32_t old = s_gen;

	while (s_gen == old) {
		s_gen = esp_random();
	}
}

/* ---------- Описание узлов. Подписи в NVS, ключ - MAC ---------- */

static const uint8_t *dev_mac(const target_t *t) { return t->wifi ? t->ap.bssid : t->ble.addr; }

/* MAC у узла nRF52 один, но загрузчик прибавляет к нему единицу. Ключом служит MAC загрузчика:
 * подпись и журнал общие для обоих режимов. */
void node_mac(const target_t *t, uint8_t out[6])
{
	memcpy(out, dev_mac(t), 6);
	if (!t->wifi && !t->ble.dfu) {
		out[0]++;
	}
}

static void mac_key(const uint8_t m[6], char out[16])
{
	snprintf(out, 16, "%02x%02x%02x%02x%02x%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}

static void clean(char *s, bool newline)
{
	for (uint8_t *p = (uint8_t *)s; *p;) {
		int n = *p < 0x80 ? 1 : (*p & 0xE0) == 0xC0 ? 2 : (*p & 0xF0) == 0xE0 ? 3
			: (*p & 0xF8) == 0xF0 ? 4 : 0;
		bool ok = n && (*p >= 0x20 || (newline && *p == '\n'));

		for (int i = 1; ok && i < n; i++) {
			ok = (p[i] & 0xC0) == 0x80;
		}
		if (ok && n > 1) { /* лишняя длина, суррогаты и коды больше U+10FFFF */
			ok = *p > 0xC1 && *p < 0xF5 && !(*p == 0xE0 && p[1] < 0xA0) &&
			     !(*p == 0xED && p[1] > 0x9F) && !(*p == 0xF0 && p[1] < 0x90) &&
			     !(*p == 0xF4 && p[1] > 0x8F);
		}
		if (!ok) {
			*p = '?';
			n = 1;
		}
		p += n;
	}
}

/* Имена приходят из эфира. Битый UTF-8 Telegram не примет вместе со всем сообщением. */
void utf8_clean(char *s) { clean(s, false); }
void utf8_clean_text(char *s) { clean(s, true); }

static const char *signal_dot(int rssi)
{
	return rssi >= -75 ? "🟢" : rssi >= -88 ? "🟡" : "🔴";
}

const char *node_dot(const target_t *t)
{
	return signal_dot(t->wifi ? t->ap.rssi : t->ble.rssi);
}

bool node_alias(const uint8_t mac[6], char *out, size_t len)
{
	char key[16];
	bool ok = false;
	nvs_handle_t h;

	mac_key(mac, key);
	if (nvs_open("alias", NVS_READONLY, &h) == ESP_OK) {
		ok = nvs_get_str(h, key, out, &len) == ESP_OK;
		nvs_close(h);
	}
	return ok;
}

/* Экран Stick эмодзи пропускает. */
void node_batt(const target_t *t, char *out, size_t len)
{
	const unsigned v = t->mv / 1000, cv = t->mv % 1000 / 10;

	if (!t->mv) {
		out[0] = 0;
	} else if (t->pct >= 0) {
		snprintf(out, len, "%s %d%% (%u.%02uv)%s", t->pct <= 30 ? "🪫" : "🔋", t->pct, v, cv,
			 t->chg ? " ⚡" : "");
	} else {
		snprintf(out, len, "🔋 %u.%02uv", v, cv);
	}
}

/* "v1.18.3 · 🔋 78% (3.95v)": что узнали о компаньоне. */
static void health(const target_t *t, char *out, size_t len)
{
	char b[64];

	node_batt(t, b, sizeof(b));
	snprintf(out, len, "%s%s%s", t->ver, t->ver[0] && b[0] ? " · " : "", b);
}

void node_describe(const target_t *t, char *name, size_t nlen, char *info, size_t ilen)
{
	const uint8_t *m = dev_mac(t);
	const char *model = t->wifi ? "ESP32-репитер" : t->board[0] ? t->board
			    : t->ble.dfu ? fw_dfu_model(t->ble.name) : NULL;
	const char *air = t->air[0] ? t->air : model ? model : t->ble.name[0] ? t->ble.name : "Без имени";
	uint8_t key[6];

	node_mac(t, key);
	/* Раньше компаньона в обычном режиме подписывали по его собственному MAC. */
	const bool alias = node_alias(key, name, nlen) || (!t->ble.dfu && node_alias(m, name, nlen));

	if (!alias) {
		snprintf(name, nlen, "%s", air);
	}
	/* Хвост MAC нужен узлам в OTA: у них вместо имени модель платы.
	 * У BLE-адреса NimBLE младший байт первый, у BSSID - последний. */
	if (t->wifi || t->ble.dfu) {
		const char *what = t->air[0] && model ? model : alias ? air : "";

		snprintf(info, ilen, "%s%s%02X:%02X", what, what[0] ? " · " : "",
			 t->wifi ? m[4] : m[1], t->wifi ? m[5] : m[0]);
	} else {
		const char *part[] = { alias ? air : "", t->board, NULL };
		char h[96];
		size_t n = 0;

		health(t, h, sizeof(h));
		part[2] = h;
		info[0] = 0;
		for (int i = 0; i < 3; i++) {
			if (part[i][0] && n < ilen) {
				n += snprintf(info + n, ilen - n, "%s%s", n ? " · " : "", part[i]);
			}
		}
	}
	utf8_clean(name);
	utf8_clean(info);
}

bool node_set_alias(int i, const char *alias)
{
	char key[16];
	nvs_handle_t h;
	esp_err_t err = nvs_open("alias", NVS_READWRITE, &h);

	if (err != ESP_OK) {
		return false;
	}
	uint8_t mac[6];

	node_mac(&s_dev[i], mac);
	mac_key(mac, key);
	err = nvs_set_str(h, key, alias);
	if (err == ESP_OK) {
		err = nvs_commit(h);
	}
	nvs_close(h);
	return err == ESP_OK;
}

/* ---------- Поиск ---------- */

uint32_t nodes_scan_id(void) { return s_scan_id; }
int nodes_count(void) { return s_dev_n; }
const target_t *node_get(int i) { return &s_dev[i]; }
bool node_ready(const target_t *t) { return t->wifi || t->ble.dfu; }
bool node_usable(const target_t *t) { return node_ready(t) || (t->comp && t->board[0]); }

#define ASKED_US (3600 * 1000000LL) /* версию и заряд старше часа не показываем */

/* Узел мог сменить режим с прошлого поиска: плата и имя остаются за ним. */
static void remember(target_t *t, const target_t *old, int n)
{
	uint8_t a[6], b[6];

	node_mac(t, a);
	for (int i = 0; i < n; i++) {
		node_mac(&old[i], b);
		/* Не всякий загрузчик меняет MAC: тогда у обоих режимов он один. */
		if (!old[i].wifi && !t->wifi && old[i].comp &&
		    (memcmp(a, b, 6) == 0 || memcmp(t->ble.addr, old[i].ble.addr, 6) == 0)) {
			t->comp = true;
			memcpy(t->board, old[i].board, sizeof(t->board));
			if (!t->air[0]) {
				memcpy(t->air, old[i].air, sizeof(t->air));
			}
			if (!t->ble.dfu && old[i].asked && esp_timer_get_time() - old[i].asked < ASKED_US) {
				memcpy(t->ver, old[i].ver, sizeof(t->ver));
				t->mv = old[i].mv;
				t->pct = old[i].pct;
				t->chg = old[i].chg;
				t->asked = old[i].asked;
			}
			return;
		}
	}
}

int nodes_scan(void)
{
	static ble_dev_t ble[MAX_DEV];
	static target_t old[MAX_DEV];
	const int old_n = s_dev_n;
	net_ap_t ap[4];
	int ready = 0;

	memcpy(old, s_dev, sizeof(old));

	op_status(-1, "🔍 Ищу узлы рядом, около 10 секунд…");
	led_set(LED_SCAN);
	int na = net_scan_ota(ap, 4), nb = ble_scan(ble, MAX_DEV - na, 8000);

	led_set(LED_IDLE);
	ESP_LOGI(TAG, "поиск: WiFi %d, BLE %d", na, nb);
	for (int i = 0; i < nb; i++) {
		ESP_LOGI(TAG, "  %s %s %d dBm", ble[i].dfu ? "[OTA]" : "[обычный]", ble[i].name,
			 ble[i].rssi);
	}
	s_dev_n = 0;
	/* Сначала узлы в OTA, потом остальные: нумерация идёт подряд. */
	for (int i = 0; i < na; i++) {
		s_dev[s_dev_n++] = (target_t){ .wifi = true, .ap = ap[i] };
	}
	for (int pass = 0; pass < 2; pass++) {
		for (int i = 0; i < nb; i++) {
			if (ble[i].dfu == (pass == 0)) {
				target_t *t = &s_dev[s_dev_n++];

				*t = (target_t){ .ble = ble[i], .comp = !ble[i].dfu };
				if (t->comp) {
					strlcpy(t->air, ble[i].name, sizeof(t->air));
				}
				remember(t, old, old_n);
			}
		}
		if (pass == 0) {
			ready = s_dev_n;
		}
	}
	s_scan_id++;
	core_touch();

	char res[96];

	snprintf(res, sizeof(res), "🔍 Узлов рядом: %d, ждут прошивку: %d", s_dev_n, ready);
	op_result(true, res);
	return ready;
}

/* Записать, что компаньон о себе сообщил. */
static void keep(target_t *t, const ble_comp_t *c)
{
	if (!c->ver[0] && !c->mv) {
		return; /* не ответил */
	}
	memcpy(t->ver, c->ver, sizeof(t->ver));
	t->mv = c->mv;
	t->pct = c->pct;
	t->chg = c->chg;
	t->asked = esp_timer_get_time();
}

/* Узел вышел из загрузчика: в списке он сразу снова обычный компаньон, без нового поиска. */
static void back_to_app(target_t *t, const ble_dev_t *app)
{
	if (app->addr_type == 0xFF) { /* в эфире не видели */
		return;
	}
	t->ble = *app;
	t->comp = true;
	if (app->name[0]) {
		strlcpy(t->air, app->name, sizeof(t->air));
	}
}

/* Подключиться к компаньону и узнать плату, версию и заряд. */
static const char *ask_node(target_t *t)
{
	ble_comp_t c;
	const char *err = ble_comp_info(&t->ble, cfg()->ble_pin, &c);

	keep(t, &c); /* даже если прошить его не сможем: например, это обычная MeshCore */
	if (err) {
		return err;
	}
	if (!fw_nrf_board(c.board)) {
		return fw_esp_board(c.board) ? "это ESP32, такие компаньоны по BLE я пока не обновляю"
					     : "плата мне незнакома, прошить её не смогу";
	}
	memcpy(t->board, c.board, sizeof(t->board));
	return NULL;
}

static bool own(const target_t *t)
{
	char name[64];
	uint8_t mac[6];

	if (t->wifi || t->ble.dfu) {
		return false;
	}
	node_mac(t, mac);
	return t->asked || ble_comp_known(&t->ble) || jrn_node(t) || node_alias(mac, name, sizeof(name)) ||
	       node_alias(t->ble.addr, name, sizeof(name));
}

bool node_own(int i) { return own(&s_dev[i]); }

int nodes_own(void)
{
	int n = 0;

	for (int i = 0; i < s_dev_n; i++) {
		n += own(&s_dev[i]);
	}
	return n;
}

const char *nodes_ask(void)
{
	static char res[1024];
	char name[64], info[128], h[96];
	const int all = nodes_own();
	int n = 0, k = 0;
	bool bad = false;

	res[0] = 0;
	led_set(LED_SCAN);
	for (int i = 0; i < s_dev_n; i++) {
		target_t *t = &s_dev[i];

		if (!own(t)) {
			continue;
		}
		node_describe(t, name, sizeof(name), info, sizeof(info));
		op_status(-1, "🔋 Спрашиваю заряд, узел %d из %d: %s…", ++k, all, name);
		const int64_t before = t->asked;
		const char *err = ask_node(t);
		const bool ok = t->asked != before; /* ответил, даже если прошить его не сможем */

		health(t, h, sizeof(h));
		n += snprintf(res + n, sizeof(res) - n, "%s%s %s: %s", n ? "\n" : "",
			      ok ? "✅" : "❌", name,
			      !ok ? err : t->mv ? h : "заряд не сообщил");
		n = n < (int)sizeof(res) ? n : (int)sizeof(res) - 1;
		bad |= !ok;
	}
	utf8_clean_text(res);
	led_set(bad ? LED_ERROR : LED_OK);
	core_touch();
	op_result(!bad, res[0] ? res : "🤷 Своих компаньонов рядом нет");
	return bad ? res : NULL;
}

const char *nodes_learn(uint32_t mask)
{
	static char res[512];
	const char *first = NULL;
	char name[64], info[128];
	int n = 0;

	res[0] = 0;
	led_set(LED_SCAN);
	for (int i = 0; i < s_dev_n; i++) {
		target_t *t = &s_dev[i];

		if (!(mask & 1u << i) || node_usable(t)) {
			continue;
		}
		node_describe(t, name, sizeof(name), info, sizeof(info));
		op_status(-1, "🔗 Подключаюсь к узлу %s и узнаю плату…", name);
		const char *err = ask_node(t);

		if (!err) {
			continue;
		}
		n += snprintf(res + n, sizeof(res) - n, "%s❌ %s: %s", n ? "\n" : "", name, err);
		n = n < (int)sizeof(res) ? n : (int)sizeof(res) - 1;
		first = res;
	}
	utf8_clean_text(res);
	led_set(first ? LED_ERROR : LED_OK);
	core_touch();
	op_result(!first, first ? first : "✅ Платы узнал, выбери прошивку");
	return first;
}

board_match_t node_match(const target_t *t)
{
	const fw_info_t *fw = fw_store_get();

	if (fw && fw->kind == FW_NRF_BOOT) { /* тут сомнений быть не должно: незнакомому узлу не подходит */
		return !t->wifi && node_usable(t) && fw_boot_fits(fw->dfu, t->board, t->ble.name) ? BOARD_MATCH
											      : BOARD_MISMATCH;
	}
	if (!fw || fw->kind != (t->wifi ? FW_ESP_BIN : FW_NRF_ZIP)) {
		return BOARD_MISMATCH;
	}
	if (t->board[0]) { /* плату назвала сама прошивка, это точнее имени загрузчика */
		return fw_name_fits_board(fw->name, t->board) ? BOARD_MATCH : BOARD_MISMATCH;
	}
	if (!node_ready(t)) {
		return BOARD_MISMATCH;
	}
	/* Плату WiFi-узла узнаем только после подключения, из /identity. */
	return t->wifi ? BOARD_MATCH : fw_match_dfu(fw, t->ble.name);
}

bool node_fits_name(const target_t *t, const char *file)
{
	const char *boot = fw_boot_dfu(file);

	if (boot) {
		return !t->wifi && node_usable(t) && fw_boot_fits(boot, t->board, t->ble.name);
	}
	return t->wifi ? fw_name_is_esp(file)
	       : t->board[0] ? fw_name_fits_board(file, t->board)
			     : t->ble.dfu && fw_name_fits_dfu(file, t->ble.name);
}

/* ---------- Файл ---------- */

const char *core_file_done(const char *name, const char *err)
{
	char res[192];

	if (!err) {
		err = fw_store_finish(name);
	}
	led_set(err ? LED_ERROR : LED_OK);
	core_touch();
	ESP_LOGI(TAG, "файл %s: %s", name, err ? err : "принят");
	snprintf(res, sizeof(res), "%s %.95s%s%s", err ? "❌" : "✅ Файл проверен:", name,
		 err ? ": " : "", err ? err : "");
	utf8_clean(res);
	op_result(!err, res);
	return err;
}

const char *core_self_update(void)
{
	const fw_info_t *fw = fw_store_get();

	if (!fw || fw->kind != FW_SELF) {
		return "Это прошивка не обновлятора";
	}
	op_status(-1, "⏳ Обновляю себя…");
	led_set(LED_FLASH);
	const char *err = fw_store_self_update();

	led_set(err ? LED_ERROR : LED_OK);
	op_result(!err, err ? err : "✅ Обновился, перезагружаюсь");
	return err;
}

const char *core_self_release(void)
{
	const rel_file_t *f = self_file();

	if (!self_new()[0]) {
		return "Новой версии нет";
	}
	op_status(-1, "⬇️ Скачиваю обновлятор %s…", self_new());
	led_set(LED_DOWNLOAD);
	const char *err = core_file_done(f->name, dl_to_store(f->url, f->size));

	return err ? err : core_self_update();
}

/* ---------- Заливка ---------- */

static node_progress_fn s_cb;
static char s_prefix[224]; /* "📋 Узел 2 из 3: Балкон" с переводом строки */

const char *node_prefix(void) { return s_prefix; }

void node_set_prefix(const char *s)
{
	snprintf(s_prefix, sizeof(s_prefix), "%.120s%s", s, s[0] ? "\n\n" : "");
	utf8_clean_text(s_prefix);
}

/* Записать в журнал. Модель и хвост MAC, а не подпись: её могут сменить. */
static void journal(const target_t *t, const char *board, const char *err)
{
	const uint8_t *m = dev_mac(t);
	const char *model = board[0] ? board : t->wifi ? "ESP32-репитер" : t->board[0] ? t->board
			    : fw_dfu_model(t->ble.name);
	char node[96];
	uint8_t mac[6];

	node_mac(t, mac);

	snprintf(node, sizeof(node), "%.32s · %02X:%02X", model ? model : t->ble.name,
		 t->wifi ? m[4] : m[1], t->wifi ? m[5] : m[0]);
	jrn_add(mac, s_st.who, node, fw_store_get()->name, err);
}

const char *node_stage(int pct)
{
	return pct == NODE_OTA ? "🔗 Подключаюсь к узлу и перевожу его в OTA, это до полутора минут…"
	       : pct == NODE_BOOT ? "🧰 Узел меняет загрузчик, это до минуты…"
	       : pct == NODE_HELLO ? "🕐 Выставляю компаньону часы и отправляю advert…"
			       : "⏳ Готово, проверяю, запустился ли узел…";
}

/* Проценты видят все: веб-страница через op_status, бот через s_cb. */
static void on_progress(int pct)
{
	op_status(pct < 0 ? -1 : pct, "%s%s", s_prefix, pct < 0 ? node_stage(pct)
		  : fw_store_get()->kind == FW_NRF_BOOT ? "⏳ Заливаю загрузчик…" : "⏳ Заливаю прошивку…");
	s_cb(pct);
}

/* Компаньон в обычном режиме: выполнить start ota и дождаться его загрузчика.
 * *touched: узел уже перезагружался. */
static const char *enter_ota(target_t *t, bool *touched)
{
	ble_dev_t dfu;
	const bool known = t->board[0];

	on_progress(NODE_OTA);
	const char *err = ble_comp_start_ota(&t->ble, cfg()->ble_pin, t->board, &dfu, touched);

	if (err) {
		if (!*touched && known) {
			t->board[0] = 0; /* сборку могли сменить без нас: при выборе узла спросим плату снова */
		}
		return err;
	}
	t->ble = dfu;
	t->ver[0] = 0; /* версию скоро сменим */
	t->asked = 0;
	t->mv = 0;
	const fw_info_t *fw = fw_store_get();

	/* У загрузчика плату знаем точно. Чужим именем узел мог назваться, только если в нём чужой загрузчик. */
	if (fw->kind == FW_NRF_BOOT ? fw_dfu_model(dfu.name) && strcmp(fw->dfu, dfu.name) : fw_dfu_conflict(fw->board, dfu.name)) {
		err = ble_dfu_leave(&dfu);
		return err ? "Загрузчик от другой платы, прошивать не стал. Узел ждёт в режиме OTA"
			   : "Загрузчик от другой платы, прошивать не стал. Вернул узел в обычный режим";
	}
	return NULL;
}

static char s_note[200];

const char *node_note(void) { return s_note; }

static bool flash_app(int i, node_progress_fn cb, char *out, size_t len)
{
	ble_dev_t app;
	ble_comp_t info = { 0 };
	bool hello = false;
	char *ver = info.ver;

	s_note[0] = 0;
	target_t t = s_dev[i];
	const char *err;
	char node[96] = "";
	bool not_started = false, touched = false;

	/* Плату компаньона ещё не спрашивали: её проверит ble_comp_start_ota() до перевода в OTA. */
	const bool blind = !node_usable(&t) && t.comp && fw_store_get() && fw_store_get()->kind == FW_NRF_ZIP;

	if (!blind && (!node_usable(&t) || node_match(&t) == BOARD_MISMATCH)) {
		snprintf(out, len, "❌ Файл не подходит этому узлу");
		op_result(false, out);
		return false;
	}
	s_cb = cb;
	if (!node_ready(&t)) {
		led_set(LED_FLASH);
		err = enter_ota(&t, &touched);
		s_dev[i] = t; /* теперь это узел в OTA: повтор пойдёт сразу в загрузчик */
		if (err) {
			led_set(LED_ERROR);
			ESP_LOGI(TAG, "перевод в OTA: %s", err);
			snprintf(out, len, "❌ %s%s", err, touched ? "" : "\n\nУзел не тронут, работает как раньше.");
			op_result(false, out);
			return false;
		}
	}
	op_status(-1, "%s%s", s_prefix, t.wifi ? "⏳ Ушёл на точку узла, пару минут меня не будет в сети…"
					       : "⏳ Подключаюсь к узлу по BLE…");
	led_set(LED_FLASH);
	if (t.wifi) {
		vTaskDelay(pdMS_TO_TICKS(2500)); /* страница успеет показать это сообщение */
		err = wifi_ota_flash(t.ap.bssid, node, sizeof(node));
		if (!net_local()) {
			net_wait(60000);
		}
	} else {
		err = ble_dfu_flash(&t.ble, on_progress);
		if (!err) {
			on_progress(NODE_CHECK);
			led_set(LED_SCAN);
			not_started = ble_dfu_came_back(&t.ble, &app);
			/* Репитеры и серверы комнат по BLE не отвечают, это только для компаньонов. */
			hello = !not_started && strstr(fw_store_get()->name, "-companion");
		}
	}
	if (!err) {
		s_dev[i].board[0] = 0; /* новая сборка может назвать плату иначе (M3 и M3-MAMA) */
	}
	utf8_clean(node);
	if (hello) {
		on_progress(NODE_HELLO);
		const char *e = ble_comp_hello(&t.ble, &app, cfg()->ble_pin, &info);

		back_to_app(&s_dev[i], &app);
		keep(&s_dev[i], &info);
		if (fw_nrf_board(info.board)) {
			memcpy(s_dev[i].board, info.board, sizeof(s_dev[i].board));
		}

		if (e) { /* прошивка на месте, поэтому это не ошибка заливки */
			ESP_LOGW(TAG, "после прошивки: %s", e);
			snprintf(s_note, sizeof(s_note), "%s", e);
			utf8_clean(s_note);
		}
		utf8_clean(ver);
	}
	journal(&t, node, err ? err : not_started ? "записано, но не запустилось" : NULL);
	led_set(err || not_started ? LED_ERROR : LED_OK);
	ESP_LOGI(TAG, "заливка: %s", err ? err : not_started ? "записано, но не запустилось" : "успех");
	if (not_started) {
		snprintf(out, len,
			 "⚠️ Прошивка записана и CRC верный, но узел снова в загрузчике.\n"
			 "Загрузчик: %s\n\nПопробуй «Поиск устройств» → «Вернуть без прошивки»: "
			 "это перезапуск, прошивка останется.",
			 ble_dfu_bootloader()[0] ? ble_dfu_bootloader() : "версия неизвестна");
	} else if (err) {
		snprintf(out, len, "❌ %s%s%s\n\n%s", node, node[0] ? ": " : "", err,
			 t.wifi ? "Точка узла осталась открытой: повтори или отправь stop ota."
				: "Узел остался в DFU: нажми «Поиск устройств» и повтори.");
	} else if (hello) {
		char b[64];

		node_batt(&s_dev[i], b, sizeof(b));
		snprintf(out, len, "✅ Залито, компаньон запустился%s%s.\n\n%s%s%s%s", ver[0] ? ", версия " : "", ver, b,
			 b[0] ? "\n" : "",
			 s_note[0] ? "⚠️ Часы и advert: " : "🕐 Часы выставил, 📡 advert на всю сеть отправил.", s_note);
	} else {
		snprintf(out, len, "✅ Залито%s%s%s. Проверь версию через удалённый CLI.",
			 node[0] ? " в " : "", node, t.wifi ? "" : ", узел вышел из режима OTA");
	}
	op_result(!err && !not_started, out);
	return !err && !not_started;
}

/* ---------- Загрузчик ---------- */

void node_boot_note(int i, char *out, size_t len)
{
	const int src = batch_default(i);

	if (src >= 0) {
		snprintf(out, len, "Прошивка узла сотрётся, настройки останутся. Следом залью %s", batch_src_name(src));
	} else {
		snprintf(out, len, "Прошивка узла сотрётся, настройки останутся. %s: узел будет ждать её в OTA",
			 src == BATCH_ASK ? "Прошивок для него несколько, нужную выберешь потом сам"
					  : "Подходящей прошивки в памяти нет, лучше сначала пришли её");
	}
}

/* Подготовить прошивку, которая заменит стёртую: она должна лежать в памяти, быть целой и подходить к SoftDevice из
 * пакета. После этого в рабочем месте снова загрузчик. file пустой - заливать следом нечего. */
static const char *boot_prepare(int i, char file[96])
{
	const fw_info_t *fw = fw_store_get();
	const uint16_t sd = fw->softdevice;
	const int src = batch_default(i);
	char boot[sizeof(fw->name)];
	bool had;
	const char *err;

	file[0] = 0;
	if (src < 0) {
		return NULL;
	}
	strlcpy(boot, fw->name, sizeof(boot));
	snprintf(file, 96, "%s", batch_src_name(src)); /* номера сейчас сдвинутся */
	err = lib_save_quiet(&had); /* рабочее место одно, файлов два: оба берём из памяти */
	if (err) {
		return err;
	}
	if (src >= BATCH_REL) {
		err = lib_fetch_release(src - BATCH_REL);
		if (!err && lib_find(file) < 0) {
			err = "Прошивка узла не поместилась в память, удали лишние";
		}
	} else {
		const int k = lib_find(file);

		err = k < 0 ? "Файл пропал из памяти" : lib_load(k);
	}
	if (!err && !fw_sd_ok(fw_store_get(), sd)) {
		err = "Прошивка узла собрана под другой SoftDevice и с этим загрузчиком не запустится";
	}
	const int k = lib_find(boot);
	const char *e = k < 0 ? "Загрузчик пропал из памяти" : lib_load(k); /* и при ошибке: пусть остаётся выбранным */

	return err ? err : e;
}

/* Строка шага поверх «Узел 2 из 3» от очереди. */
static void step(const char *queue, const char *text)
{
	snprintf(s_prefix, sizeof(s_prefix), "%.170s%s\n\n", queue, text);
	utf8_clean_text(s_prefix);
}

static bool boot_fail(char *out, size_t len, const char *err, const char *tail)
{
	led_set(LED_ERROR);
	ESP_LOGW(TAG, "загрузчик: %s", err);
	snprintf(out, len, "❌ %s\n\n%s", err, tail);
	op_result(false, out);
	return false;
}

static bool flash_boot(int i, node_progress_fn cb, char *out, size_t len)
{
	static const char SAFE[] = "Узел не тронут, работает как раньше.";
	static char app[96], queue[sizeof(s_prefix)], was[48], want[48], now[48], ver[160];
	EXT_RAM_BSS_ATTR static char res[1400];
	target_t t = s_dev[i];
	bool touched = false;
	const char *err;

	s_note[0] = 0;
	s_cb = cb;
	if (!node_usable(&t) && t.comp) {
		op_status(-1, "%s🔗 Подключаюсь к узлу и узнаю плату…", s_prefix);
		err = ask_node(&t);
		s_dev[i] = t;
		if (err) {
			return boot_fail(out, len, err, SAFE);
		}
	}
	if (node_match(&t) != BOARD_MATCH) {
		return boot_fail(out, len, "Загрузчик не подходит этому узлу", node_ready(&t) ? "Узел не тронут, ждёт в OTA." : SAFE);
	}
	err = boot_prepare(i, app);
	if (err) {
		return boot_fail(out, len, err, node_ready(&t) ? "Узел не тронут, ждёт в OTA." : SAFE);
	}
	strlcpy(want, fw_store_get()->ver, sizeof(want));
	strlcpy(queue, s_prefix, sizeof(queue));
	step(queue, app[0] ? "🧰 Шаг 1 из 2: загрузчик" : "🧰 Загрузчик");
	led_set(LED_FLASH);
	if (!node_ready(&t)) {
		err = enter_ota(&t, &touched);
		s_dev[i] = t;
	}
	if (err) {
		strlcpy(s_prefix, queue, sizeof(s_prefix));
		return boot_fail(out, len, err, touched ? "Загрузчик прежний." : SAFE);
	}
	op_status(-1, "%s⏳ Подключаюсь к узлу по BLE…", s_prefix);
	err = ble_dfu_flash(&t.ble, on_progress);
	const bool erased = ble_dfu_erased();

	strlcpy(was, ble_dfu_bootloader(), sizeof(was));
	if (err) {
		journal(&t, "", err);
		strlcpy(s_prefix, queue, sizeof(s_prefix));
		return boot_fail(out, len, err, erased
			? "Загрузчик в узле прежний и рабочий, но прошивка уже стёрта. Узел ждёт в OTA: нажми «Поиск устройств» и "
			  "залей загрузчик ещё раз или обычную прошивку."
			: "Прошивка узла цела. Нажми «Поиск устройств» и повтори.");
	}
	on_progress(NODE_BOOT);
	led_set(LED_SCAN);
	err = ble_dfu_wait_boot(&t.ble, &t.ble);
	strlcpy(now, ble_dfu_bootloader(), sizeof(now));
	/* Версии нет - не прочиталась; прежняя - узел не успел записать отметку и новый загрузчик не взял. */
	const bool same = !err && now[0] && strcmp(now, want) != 0;

	journal(&t, "", err ? err : same ? "загрузчик остался прежним" : NULL);
	strlcpy(s_prefix, queue, sizeof(s_prefix));
	if (err) {
		return boot_fail(out, len, "Загрузчик записан, но узел не вернулся в OTA",
				 "Подожди минуту, нажми «Поиск устройств» и залей узлу обычную прошивку: прежняя стёрта.");
	}
	s_dev[i].ble = t.ble;
	utf8_clean(was);
	utf8_clean(now);
	if (same) {
		snprintf(ver, sizeof(ver), "⚠️ Загрузчик остался прежним: %s. Попробуй ещё раз", now);
	} else {
		snprintf(ver, sizeof(ver), "\n%s%s%s", was, was[0] ? " → " : "", now[0] ? now : want);
	}
	if (!app[0]) {
		led_set(same ? LED_ERROR : LED_OK);
		snprintf(out, len, "%s%s\n\n📦 Узел ждёт прошивку в OTA: выбери его и залей.",
			 same ? "" : "✅ Загрузчик обновлён, теперь нужна прошивка", ver);
		op_result(!same, out);
		return !same;
	}
	const int k = lib_find(app);

	err = k < 0 ? "Файл пропал из памяти" : lib_load(k);
	bool ok = !err;

	if (err) {
		snprintf(out, len, "❌ %s. Узел ждёт прошивку в OTA: нажми «Поиск устройств» и повтори.", err);
	} else {
		step(queue, "📦 Шаг 2 из 2: прошивка");
		ok = flash_app(i, cb, out, len);
		strlcpy(s_prefix, queue, sizeof(s_prefix));
	}
	led_set(ok && !same ? LED_OK : LED_ERROR);
	snprintf(res, sizeof(res), "%s%s\n\n%s", same ? "" : ok ? "✅ Загрузчик и прошивка обновлены"
		 : "⚠️ Загрузчик обновлён, а прошивка нет", ver, out);
	utf8_clean_text(res);
	snprintf(out, len, "%s", res);
	op_result(ok && !same, out);
	return ok && !same;
}

bool node_flash(int i, node_progress_fn cb, char *out, size_t len)
{
	const fw_info_t *fw = fw_store_get();

	return fw && fw->kind == FW_NRF_BOOT ? flash_boot(i, cb, out, len) : flash_app(i, cb, out, len);
}

bool node_leave(int i, node_progress_fn cb, char *out, size_t len)
{
	const target_t t = s_dev[i];
	ble_dev_t app;
	bool back = false;

	if (t.wifi || !t.ble.dfu) {
		snprintf(out, len, "❌ Этот узел так вернуть нельзя");
		op_result(false, out);
		return false;
	}
	s_cb = cb;
	op_status(-1, "↩️ Возвращаю узел без прошивки…");
	led_set(LED_FLASH);
	const char *err = ble_dfu_leave(&t.ble);

	if (!err) {
		on_progress(NODE_CHECK);
		led_set(LED_SCAN);
		back = ble_dfu_came_back(&t.ble, &app);
		if (!back) {
			back_to_app(&s_dev[i], &app);
		}
	}
	led_set(err || back ? LED_ERROR : LED_OK);
	ESP_LOGI(TAG, "возврат: %s", err ? err : back ? "снова в загрузчике" : "успех");
	if (err) {
		snprintf(out, len, "❌ %s", err);
	} else if (back) {
		snprintf(out, len, "⚠️ Узел снова в загрузчике: рабочей прошивки в нём нет, залей её "
			 "заново.\nЗагрузчик: %s", ble_dfu_bootloader());
	} else {
		snprintf(out, len, "✅ Узел вышел из режима OTA");
	}
	op_result(!err && !back, out);
	return !err && !back;
}
