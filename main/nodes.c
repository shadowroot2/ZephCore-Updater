#include "nodes.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "fw_store.h"
#include "dl.h"
#include "jrn.h"
#include "led.h"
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
	xSemaphoreTake(s_mx, portMAX_DELAY);
	*out = s_st;
	xSemaphoreGive(s_mx);
}

bool op_try(op_who_t who, uint32_t wait_ms)
{
	if (!xSemaphoreTake(s_op, pdMS_TO_TICKS(wait_ms))) {
		return false;
	}
	set_status(who, -1, "");
	s_active = true;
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

void node_mac(const target_t *t, uint8_t out[6]) { memcpy(out, dev_mac(t), 6); }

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

void node_describe(const target_t *t, char *name, size_t nlen, char *info, size_t ilen)
{
	const uint8_t *m = dev_mac(t);
	const char *model = t->wifi ? "ESP32-репитер" : t->ble.dfu ? fw_dfu_model(t->ble.name) : NULL;
	const char *air = model ? model : t->ble.name[0] ? t->ble.name : "Без имени";
	const bool alias = node_alias(m, name, nlen);

	if (!alias) {
		snprintf(name, nlen, "%s", air);
	}
	/* Хвост MAC нужен узлам в OTA: у них вместо имени модель платы.
	 * У BLE-адреса NimBLE младший байт первый, у BSSID - последний. */
	if (t->wifi || t->ble.dfu) {
		snprintf(info, ilen, "%s%s%02X:%02X", alias ? air : "", alias ? " · " : "",
			 t->wifi ? m[4] : m[1], t->wifi ? m[5] : m[0]);
	} else {
		snprintf(info, ilen, "%s", alias ? air : "");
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
	mac_key(dev_mac(&s_dev[i]), key);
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

int nodes_scan(void)
{
	static ble_dev_t ble[MAX_DEV];
	net_ap_t ap[4];
	int ready = 0;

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
				s_dev[s_dev_n++] = (target_t){ .ble = ble[i] };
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

board_match_t node_match(const target_t *t)
{
	const fw_info_t *fw = fw_store_get();

	if (!fw || fw->kind != (t->wifi ? FW_ESP_BIN : FW_NRF_ZIP)) {
		return BOARD_MISMATCH;
	}
	/* Плату WiFi-узла узнаем только после подключения, из /identity. */
	return t->wifi ? BOARD_MATCH : fw_match_dfu(fw, t->ble.name);
}

bool node_fits_name(const target_t *t, const char *file)
{
	return t->wifi ? fw_name_is_esp(file) : fw_name_fits_dfu(file, t->ble.name);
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
static char s_prefix[128]; /* "📋 Узел 2 из 3: Балкон" с переводом строки */

const char *node_prefix(void) { return s_prefix; }

void node_set_prefix(const char *s)
{
	snprintf(s_prefix, sizeof(s_prefix), "%.120s%s", s, s[0] ? "\n" : "");
	utf8_clean_text(s_prefix);
}

/* Записать в журнал. Модель и хвост MAC, а не подпись: её могут сменить. */
static void journal(const target_t *t, const char *board, const char *err)
{
	const uint8_t *m = dev_mac(t);
	const char *model = board[0] ? board : t->wifi ? "ESP32-репитер" : fw_dfu_model(t->ble.name);
	char node[96];

	snprintf(node, sizeof(node), "%.32s · %02X:%02X", model ? model : t->ble.name,
		 t->wifi ? m[4] : m[1], t->wifi ? m[5] : m[0]);
	jrn_add(m, s_st.who, node, fw_store_get()->name, err);
}

/* Проценты видят все: веб-страница через op_status, бот через s_cb. */
static void on_progress(int pct)
{
	op_status(pct, "%s%s", s_prefix, pct == NODE_CHECK ? "⏳ Готово, проверяю, запустился ли узел…"
							   : "⏳ Заливаю прошивку…");
	s_cb(pct);
}

bool node_flash(int i, node_progress_fn cb, char *out, size_t len)
{
	const target_t t = s_dev[i];
	const char *err;
	char node[96] = "";
	bool not_started = false;

	if (!node_ready(&t) || node_match(&t) == BOARD_MISMATCH) {
		snprintf(out, len, "❌ Файл не подходит этому узлу");
		op_result(false, out);
		return false;
	}
	s_cb = cb;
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
			not_started = ble_dfu_came_back(&t.ble);
		}
	}
	utf8_clean(node);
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
	} else {
		snprintf(out, len, "✅ Залито%s%s%s. Проверь версию через удалённый CLI.",
			 node[0] ? " в " : "", node, t.wifi ? "" : ", узел вышел из режима OTA");
	}
	op_result(!err && !not_started, out);
	return !err && !not_started;
}

bool node_leave(int i, node_progress_fn cb, char *out, size_t len)
{
	const target_t t = s_dev[i];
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
		back = ble_dfu_came_back(&t.ble);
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
