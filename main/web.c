#include "web.h"
#include "board.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "batch.h"
#include "cJSON.h"
#include "cfg.h"
#include "chat.h"
#include "display.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "fw_store.h"
#include "intake.h"
#include "jrn.h"
#include "led.h"
#include "lib.h"
#include "mdns.h"
#include "nodes.h"
#include "outbox.h"
#include "portal.h"
#include "release.h"
#include "tg.h"
#include "ui.h"

static const char *TAG = "web";
extern const char web_page[] asm("_binary_web_html_start");
static char s_session[33]; /* меняется при каждом включении */

static volatile int64_t s_used;

int web_idle_s(void)
{
	return s_used ? (int)((esp_timer_get_time() - s_used) / 1000000) : 1 << 30;
}

/* Задание одно: его хозяин держит замок op_try(). */
static struct {
	char act[8];
	int i;
	char text[100];
	const char *err;
} s_job;

void web_address(char *out, size_t len)
{
	esp_netif_ip_info_t ip = { 0 };
	esp_netif_t *n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");

	if (n) {
		esp_netif_get_ip_info(n, &ip);
	}
	snprintf(out, len, "http://" WEB_HOST ".local (" IPSTR ")", IP2STR(&ip.ip));
}

/* ---------- Отчёт в Telegram о том, что делают со страницы ---------- */

static const char *s_from; /* кто начал задание */
static int64_t s_edit_at;

static void report(const char *text)
{
	EXT_RAM_BSS_ATTR static char b[1700]; /* задание одно, сообщение тоже */
	EXT_RAM_BSS_ATTR static op_status_t st;

	op_get_status(&st);
	if (!st.text[0]) { /* дело только началось, показать на экране ещё нечего */
		op_status(-1, "%s", text);
	}
	snprintf(b, sizeof(b), "%s\n\n%s", s_from, text);
	chat_say(b);
	s_edit_at = esp_timer_get_time();
}

static void on_progress(int pct)
{
	char b[640];

	if (pct >= 0 && esp_timer_get_time() - s_edit_at < 10 * 1000000LL) {
		return;
	}
	if (pct < 0) {
		snprintf(b, sizeof(b), "%s\n\n%s%s", s_from, node_prefix(), node_stage(pct));
	} else {
		snprintf(b, sizeof(b), "%s\n\n%s⏳ Заливаю… %d %%", s_from, node_prefix(), pct);
	}
	chat_say(b);
	s_edit_at = esp_timer_get_time();
}

static void on_lib(const char *text)
{
	report(text);
}

/* keep: не дошёл - бот пришлёт, когда вернётся связь. */
static void report_result(bool keep)
{
	EXT_RAM_BSS_ATTR static op_status_t st;
	EXT_RAM_BSS_ATTR static char b[1700];

	op_get_status(&st);
	snprintf(b, sizeof(b), "%s\n\n%s", s_from, st.res);
	chat_result(b, keep);
}

/* ---------- Задания ---------- */

/* "0,3" -> биты узлов. 0, если список непонятный. */
static uint32_t node_mask(const char *s)
{
	uint32_t m = 0;

	while (*s) {
		char *e;
		long i = strtol(s, &e, 10);

		if (e == s || i < 0 || i >= nodes_count() || (*e && *e != ',')) {
			return 0;
		}
		m |= 1u << i;
		s = *e ? e + 1 : e;
	}
	return m;
}

static void job_task(void *arg)
{
	EXT_RAM_BSS_ATTR static char out[1536];
	char name[64], info[128];
	const fw_info_t *fw = fw_store_get();
	bool restart = false, off = false, quiet = false, wipe_flash = false, keep = false;

	chat_begin();
	if (strcmp(s_job.act, "scan") == 0) {
		nodes_scan();
		quiet = true; /* список уже на экране или странице, а отправка в чат его задержала бы */
	} else if (strcmp(s_job.act, "release") == 0) {
		op_status(-1, "🔍 Смотрю последний релиз…");
		const char *err = release_fetch();

		op_result(!err, err ? err : release_title());
		quiet = true; /* список читают на странице, в чате он ни к чему */
	} else if (strcmp(s_job.act, "get") == 0) {
		const rel_file_t *f = release_file(s_job.i);

		snprintf(out, sizeof(out), "⬇️ Скачиваю %s…", f->name);
		report(out);
		lib_fetch_release(s_job.i);
	} else if (strcmp(s_job.act, "file") == 0) {
		if (intake_archive()) { /* прошивки уже в памяти, осталось рассказать */
			intake_done(s_job.err, out, sizeof(out));
		} else if (!core_file_done(s_job.text, s_job.err) && s_job.i) {
			lib_save_current();
			fw_store_clear();
		}
	} else if (strcmp(s_job.act, "alias") == 0) {
		bool ok = node_set_alias(s_job.i, s_job.text);

		snprintf(out, sizeof(out), ok ? "🏷 Подписан узел: %s" : "❌ Подпись не сохранилась",
			 s_job.text);
		op_result(ok, out);
	} else if (strcmp(s_job.act, "home") == 0) {
		op_status(-1, "📶 Ищу роутер, около 15 секунд…");
		vTaskDelay(pdMS_TO_TICKS(2500)); /* страница успеет показать это сообщение */
		if (net_local_try_home(15000)) {
			led_set_local(false);
			op_result(true, "✅ Подключился к роутеру");
		} else {
			op_result(false, net_last_reason() == WIFI_REASON_NO_AP_FOUND
				? "❌ Роутер не найден, остаюсь в автономном режиме"
				: "❌ Роутер не пустил или не ответил, остаюсь в автономном режиме");
		}
	} else if (strcmp(s_job.act, "saveall") == 0) {
		report("🔍 Сохраняю в память весь релиз…");
		lib_save_all(on_lib, out, sizeof(out));
	} else if (strcmp(s_job.act, "saverel") == 0) {
		snprintf(out, sizeof(out), "⬇️ Сохраняю в память %s…", release_file(s_job.i)->name);
		report(out);
		lib_save_release(s_job.i);
	} else if (strcmp(s_job.act, "save") == 0) {
		lib_save_current();
	} else if (strcmp(s_job.act, "load") == 0) {
		lib_load(s_job.i);
	} else if (strcmp(s_job.act, "auto") == 0) {
		report("🔍 Автопрошивка: ищу узел…");
		lib_auto(on_progress, on_lib, out, sizeof(out));
		keep = true;
	} else if (strcmp(s_job.act, "batch") == 0 || strcmp(s_job.act, "arch") == 0) {
		batch_run(on_progress, on_lib, out, sizeof(out));
		keep = true;
	} else if (strcmp(s_job.act, "learn") == 0) {
		nodes_learn(node_mask(s_job.text));
		quiet = true;
	} else if (strcmp(s_job.act, "ask") == 0) {
		nodes_ask();
		quiet = true;
	} else if (strcmp(s_job.act, "star") == 0) {
		lib_star(s_job.i);
		quiet = true;
	} else if (strcmp(s_job.act, "del") == 0) {
		lib_delete(s_job.i);
	} else if (strcmp(s_job.act, "delall") == 0) {
		lib_delete_all();
	} else if (strcmp(s_job.act, "check") == 0) {
		op_status(-1, "🔍 Проверяю обновления…");
		const char *err = self_check();

		snprintf(out, sizeof(out), err ? "❌ %s" : self_new()[0]
			 ? "🆕 Вышла версия %s" : "✅ Стоит последняя версия", err ? err : self_new());
		op_result(!err, out);
		quiet = true;
	} else if (strcmp(s_job.act, "upd") == 0) {
		snprintf(out, sizeof(out), "⬇️ Обновляю себя до версии %s…", self_new());
		report(out);
		restart = core_self_release() == NULL;
	} else if (strcmp(s_job.act, "setup") == 0 || strcmp(s_job.act, "wipe") == 0) {
		const bool wipe = s_job.act[0] == 'w';

		restart = !wipe || cfg_erase() == ESP_OK;
		if (restart && !wipe) {
			cfg_request_portal("");
		}
		led_set(restart ? LED_SETUP : LED_ERROR);
		snprintf(out, sizeof(out), "%s", !restart ? "❌ Не получилось стереть настройки"
			 : wipe ? "🗑 Настройки стёрты. Подключись к сети " PORTAL_SSID " (пароль " AP_PASS_DEFAULT ") и настрой плату заново"
				: "⚙️ Открываю настройку. Подключись к сети " PORTAL_SSID ", пароль тот, что задан для сетей платы");
		op_result(restart, out);
	} else if (strcmp(s_job.act, "wipeall") == 0) {
		report("🧹 Стираю всё, это займёт до минуты…");
		const char *err = lib_wipe();

		if (!err && cfg_erase() != ESP_OK) {
			err = "Не получилось стереть настройки";
		}
		restart = wipe_flash = !err;
		led_set(err ? LED_ERROR : LED_SETUP);
		snprintf(out, sizeof(out), err ? "❌ %s" : "🧹 Всё стёрто. Подключись к сети %s (пароль " AP_PASS_DEFAULT ") и настрой плату заново",
			 err ? err : PORTAL_SSID);
		op_result(!err, out);
	} else if (strcmp(s_job.act, "led") == 0) {
		if (cfg_set_led(s_job.i == 1) != ESP_OK) {
			op_result(false, "❌ Не сохранилось");
		}
		quiet = true;
	} else if (strcmp(s_job.act, "reboot") == 0) {
		restart = true;
		op_result(true, "🔄 Перезагружаюсь");
	} else if (strcmp(s_job.act, "off") == 0) {
		off = true;
		ui_uptime(name, sizeof(name), esp_timer_get_time() / 1000000);
		snprintf(out, sizeof(out), "⏻ Выключаюсь. Включить: кнопкой питания\n\n⏱ Проработал %s", name);
		op_result(true, out);
	} else if (strcmp(s_job.act, "self") == 0) {
		restart = core_self_update() == NULL;
	} else {
		bool flash = strcmp(s_job.act, "flash") == 0;

		node_describe(node_get(s_job.i), name, sizeof(name), info, sizeof(info));
		snprintf(out, sizeof(out), flash ? "⏳ Заливаю в %s (%s)\n\n📦 %s"
						 : "↩️ Возвращаю без прошивки: %s (%s)",
			 name, info, fw ? fw->name : "");
		report(out);
		if (flash) {
			node_flash(s_job.i, on_progress, out, sizeof(out));
		} else {
			node_leave(s_job.i, on_progress, out, sizeof(out));
		}
		keep = true;
	}
	core_touch();
	if (!quiet) {
		report_result(keep);
	}
	ESP_LOGI(TAG, "%s: готово, запас стека %u", s_job.act,
		 (unsigned)uxTaskGetStackHighWaterMark(NULL));
	if (restart) {
		vTaskDelay(pdMS_TO_TICKS(3000)); /* страница успеет показать итог */
		chat_flush(15000);
		if (wipe_flash) {
			cfg_wipe_flash();
		}
		esp_restart();
	}
#if CONFIG_ZU_BOARD_STICKS3
	if (off) {
		vTaskDelay(pdMS_TO_TICKS(3000));
		chat_flush(15000);
		display_bye(BYE_OFF);
		vTaskDelay(pdMS_TO_TICKS(15000));
		op_result(false, "❌ Не получилось выключиться: экран не отвечает");
	}
#endif
	(void)off;
	op_end();
	vTaskDelete(NULL);
}

/* Замок уже взят; при неудаче отпускаем. */
static const char *job_start(const char *act, int i)
{
	strlcpy(s_job.act, act, sizeof(s_job.act));
	s_job.i = i;
	core_touch(); /* старые кнопки бота и страницы больше не действуют */
	if (xTaskCreate(job_task, "webjob", 12288, NULL, 5, NULL) != pdPASS) {
		ESP_LOGE(TAG, "%s: нет куска памяти под стек, самый большой %u", act,
			 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
		op_end();
		return "Не хватило памяти, попробуй ещё раз";
	}
	return NULL;
}

bool web_auto_flash(void)
{
	/* Страница раз в пару секунд ненадолго берёт замок: ждём, а не считаем это работой. */
	if (!op_try(OP_BTN, 1500)) {
		return false;
	}
	s_from = "🔘 По кнопке " BOARD_BTN;
	return job_start("auto", 0) == NULL;
}

/* ---------- HTTP ---------- */

static void headers(httpd_req_t *r)
{
	httpd_resp_set_hdr(r, "Cache-Control", "no-store");
	httpd_resp_set_hdr(r, "X-Frame-Options", "DENY");
}

static esp_err_t send_json(httpd_req_t *r, cJSON *j)
{
	char *s = cJSON_PrintUnformatted(j);

	cJSON_Delete(j);
	headers(r);
	httpd_resp_set_type(r, "application/json");
	esp_err_t e = s ? httpd_resp_sendstr(r, s) : httpd_resp_send_500(r);

	free(s);
	return e;
}

static esp_err_t send_err(httpd_req_t *r, const char *err)
{
	cJSON *j = cJSON_CreateObject();

	cJSON_AddStringToObject(j, "err", err ? err : "");
	return send_json(r, j);
}

static bool same(const char *a, const char *b)
{
	size_t la = strlen(a), lb = strlen(b);
	unsigned diff = la != lb;

	for (size_t i = 0; i < la; i++) { /* время не зависит от места ошибки */
		diff |= (unsigned char)a[i] ^ (unsigned char)b[lb ? i % lb : 0];
	}
	return diff == 0;
}

static bool authed(httpd_req_t *r)
{
	char c[40];
	size_t len = sizeof(c);

	if (httpd_req_get_cookie_val(r, "zu", c, &len) == ESP_OK && same(c, s_session)) {
		s_used = esp_timer_get_time();
		return true;
	}
	httpd_resp_set_status(r, "401 Unauthorized");
	send_err(r, "Нужен вход");
	return false;
}

static cJSON *read_json(httpd_req_t *r)
{
	char b[512];
	size_t len = 0;

	if (r->content_len == 0 || r->content_len >= sizeof(b)) {
		return NULL;
	}
	while (len < r->content_len) {
		int n = httpd_req_recv(r, b + len, r->content_len - len);

		if (n <= 0) {
			return NULL;
		}
		len += n;
	}
	b[len] = 0;
	return cJSON_Parse(b);
}

static const char *str(cJSON *j, const char *key)
{
	const char *s = cJSON_GetStringValue(cJSON_GetObjectItem(j, key));

	return s ? s : "";
}

static esp_err_t page_get(httpd_req_t *r)
{
	headers(r);
	httpd_resp_set_type(r, "text/html; charset=utf-8");
	return httpd_resp_sendstr(r, web_page);
}

static esp_err_t login_post(httpd_req_t *r)
{
	cJSON *j = read_json(r);
	bool ok = cfg()->web_pass[0] && same(str(j, "pass"), cfg()->web_pass);
	char c[96];

	cJSON_Delete(j);
	if (!ok) {
		ESP_LOGW(TAG, "неверный пароль");
		vTaskDelay(pdMS_TO_TICKS(1000)); /* против перебора */
		return send_err(r, "Неверный пароль");
	}
	snprintf(c, sizeof(c), "zu=%s; Path=/; HttpOnly; SameSite=Strict; Max-Age=2592000", s_session);
	httpd_resp_set_hdr(r, "Set-Cookie", c);
	return send_err(r, NULL);
}

static cJSON *node_json(int i)
{
	const target_t *t = node_get(i);
	const fw_info_t *fw = fw_store_get();
	char name[64], info[128];
	cJSON *o = cJSON_CreateObject(), *rel = cJSON_AddArrayToObject(o, "rel");

	node_describe(t, name, sizeof(name), info, sizeof(info));
	cJSON_AddStringToObject(o, "dot", node_dot(t));
	cJSON_AddStringToObject(o, "name", name);
	cJSON_AddStringToObject(o, "info", info);
	cJSON_AddBoolToObject(o, "ready", node_ready(t));
	cJSON_AddBoolToObject(o, "arch", intake_plan(i) >= 0); /* пригодится файл из присланного архива */
	cJSON_AddBoolToObject(o, "usable", node_usable(t)); /* иначе сначала узнать плату */
	cJSON_AddBoolToObject(o, "wifi", t->wifi);
	if (fw && fw->kind != FW_SELF) {
		cJSON_AddNumberToObject(o, "fit", node_match(t)); /* board_match_t */
		if (fw->kind == FW_NRF_BOOT) {
			char note[384];

			node_boot_note(i, note, sizeof(note));
			cJSON_AddStringToObject(o, "note", note);
		}
	}
	for (int k = 0; node_usable(t) && k < release_count(); k++) {
		if (node_fits_name(t, release_file(k)->name)) {
			char l[96];
			cJSON *f = cJSON_CreateObject();

			fw_name_label(release_file(k)->name, l, sizeof(l));
			cJSON_AddNumberToObject(f, "k", k);
			cJSON_AddStringToObject(f, "label", l);
			cJSON_AddStringToObject(f, "file", release_file(k)->name);
			cJSON_AddItemToArray(rel, f);
		}
	}
	{
		const jrn_t *l = jrn_node(t);
		const int src = batch_default(i);

		if (l) {
			cJSON_AddStringToObject(o, "last", l->file);
			cJSON_AddBoolToObject(o, "lastOk", l->ok);
			cJSON_AddNumberToObject(o, "lastAt", l->when);
		}
		cJSON_AddStringToObject(o, "plan", batch_src_name(src));
		cJSON_AddBoolToObject(o, "has", src >= 0 && batch_has(i, src));
	}
	cJSON *lib = cJSON_AddArrayToObject(o, "lib");

	for (int k = 0; node_usable(t) && k < lib_count(); k++) {
		if (node_fits_name(t, lib_get(k)->name)) {
			cJSON_AddItemToArray(lib, cJSON_CreateNumber(k));
		}
	}
	return o;
}

/* Память платы и файлы релиза, которые можно в неё сохранить. */
static void lib_json(cJSON *j)
{
	char s[96];
	cJSON *lib = cJSON_AddArrayToObject(j, "lib"), *all = cJSON_AddArrayToObject(j, "relAll");

	lib_summary(s, sizeof(s));
	cJSON_AddStringToObject(j, "libSum", s);
	for (int k = 0; k < lib_count(); k++) {
		cJSON *f = cJSON_CreateObject();

		snprintf(s, sizeof(s), "%s", lib_get(k)->name);
		utf8_clean(s);
		cJSON_AddStringToObject(f, "file", s);
		cJSON_AddNumberToObject(f, "size", lib_get(k)->size);
		cJSON_AddNumberToObject(f, "at", batch_src_time(k));
		cJSON_AddBoolToObject(f, "star", lib_get(k)->star);
		cJSON_AddBoolToObject(f, "boot", fw_boot_dfu(lib_get(k)->name) != NULL);
		cJSON_AddBoolToObject(f, "fromRel", lib_get(k)->rel);
		cJSON_AddItemToArray(lib, f);
	}
	for (int k = 0; k < release_count(); k++) {
		const rel_file_t *r = release_file(k);
		cJSON *f = cJSON_CreateObject();

		fw_name_label(r->name, s, sizeof(s));
		cJSON_AddStringToObject(f, "label", s);
		cJSON_AddStringToObject(f, "file", r->name);
		cJSON_AddNumberToObject(f, "at", r->time);
		cJSON_AddBoolToObject(f, "have", lib_has(r->name, r->size));
		cJSON_AddItemToArray(all, f);
	}
}

static esp_err_t state_get(httpd_req_t *r)
{
	EXT_RAM_BSS_ATTR static op_status_t st; /* сервер работает в одной задаче */
	static const char *const WHO[] = { "", "tg", "web", "btn" };

	if (!authed(r)) {
		return ESP_OK;
	}
	cJSON *j = cJSON_CreateObject();
	bool peek = op_peek();
	char up[32];

	op_get_status(&st);
	cJSON_AddStringToObject(j, "ver", esp_app_get_description()->version);
	ui_uptime(up, sizeof(up), esp_timer_get_time() / 1000000);
	cJSON_AddStringToObject(j, "up", up);
#if !CONFIG_ZU_BOARD_STICKS3
	cJSON_AddBoolToObject(j, "led", cfg()->led); /* у StickS3 светодиода нет */
#endif
	cJSON_AddNumberToObject(j, "tz", cfg()->tz);
#if CONFIG_ZU_BOARD_STICKS3
	cJSON_AddBoolToObject(j, "canOff", true);
	if (display_battery() >= 0) { /* -1 - заряд не прочитался */
		cJSON_AddNumberToObject(j, "batt", display_battery());
		cJSON_AddBoolToObject(j, "usb", !display_on_battery());
	}
#endif
	cJSON_AddStringToObject(j, "btn", BOARD_BTN);
	cJSON_AddStringToObject(j, "sign", BOARD_SETUP_SIGN);
	cJSON_AddBoolToObject(j, "busy", !peek);
	cJSON_AddBoolToObject(j, "batch", batch_running());
	cJSON_AddBoolToObject(j, "local", net_local());
	cJSON_AddBoolToObject(j, "home", cfg()->ssid[0] != 0);
	cJSON_AddStringToObject(j, "who", WHO[st.who]);
	cJSON_AddStringToObject(j, "text", st.text);
	cJSON_AddNumberToObject(j, "pct", st.pct);
	cJSON_AddStringToObject(j, "res", st.res);
	cJSON_AddStringToObject(j, "resWho", WHO[st.res_who]);
	cJSON_AddBoolToObject(j, "resOk", st.res_ok);
	cJSON_AddNumberToObject(j, "resId", st.res_id);
	cJSON_AddBoolToObject(j, "resArch", st.res_id && st.res_id == intake_res_id());
	if (peek) { /* списки меняет только хозяин замка */
		const fw_info_t *fw = fw_store_get();
		cJSON *nodes = cJSON_AddArrayToObject(j, "nodes");

		cJSON_AddNumberToObject(j, "gen", core_gen());
		cJSON_AddNumberToObject(j, "scan", nodes_scan_id());
		cJSON_AddNumberToObject(j, "cap", fw_store_capacity());
		cJSON_AddStringToObject(j, "upd", self_new());
		cJSON_AddBoolToObject(j, "libOk", lib_ok());
		cJSON_AddNumberToObject(j, "log", jrn_count());
		cJSON_AddNumberToObject(j, "logRev", jrn_rev());
		if (lib_ok()) {
			lib_json(j);
		}
		cJSON_AddBoolToObject(j, "checked", self_checked());
		cJSON_AddStringToObject(j, "rel", release_count() ? release_title() : "");
		if (fw) {
			char fn[sizeof(fw->name)];

			strlcpy(fn, fw->name, sizeof(fn));
			utf8_clean(fn);
			cJSON_AddStringToObject(j, "fw", fn);
			cJSON_AddBoolToObject(j, "self", fw->kind == FW_SELF);
			cJSON_AddBoolToObject(j, "boot", fw->kind == FW_NRF_BOOT);
			cJSON_AddBoolToObject(j, "saved", lib_has(fw->name, fw_store_size()));
		}
		for (int i = 0; i < nodes_count(); i++) {
			cJSON_AddItemToArray(nodes, node_json(i));
		}
		cJSON_AddNumberToObject(j, "own", nodes_own());
		op_unpeek();
	}
	return send_json(r, j);
}

static esp_err_t log_get(httpd_req_t *r)
{
	char name[96];

	if (!authed(r)) {
		return ESP_OK;
	}
	if (!op_peek()) {
		return send_err(r, "Обновлятор занят, дождись конца работы");
	}
	cJSON *j = cJSON_CreateObject(), *list = cJSON_AddArrayToObject(j, "log");

	for (int i = 0; i < jrn_count(); i++) {
		const jrn_t *e = jrn_get(i);
		cJSON *o = cJSON_CreateObject();

		jrn_name(e, name, sizeof(name));
		cJSON_AddStringToObject(o, "node", name);
		cJSON_AddStringToObject(o, "file", e->file);
		cJSON_AddStringToObject(o, "err", e->err);
		cJSON_AddBoolToObject(o, "ok", e->ok);
		cJSON_AddNumberToObject(o, "at", e->when);
		cJSON_AddBoolToObject(o, "last", jrn_is_last(i));
		cJSON_AddBoolToObject(o, "other", jrn_is_last(i) && jrn_other_build(e));
		cJSON_AddItemToArray(list, o);
	}
	op_unpeek();
	return send_json(r, j);
}

/* Остановить очередь после текущего узла. Замок занят заливкой, поэтому без него. */
static esp_err_t stop_post(httpd_req_t *r)
{
	if (!authed(r)) {
		return ESP_OK;
	}
	batch_stop();
	return send_err(r, NULL);
}

/* В поле нет сервера времени: берём его у телефона, чтобы журнал был с датами. */
static void take_time(cJSON *j)
{
	cJSON *n = cJSON_GetObjectItem(j, "now");

	if (cJSON_IsNumber(n) && n->valuedouble > 1.7e9 && n->valuedouble < 4e9 && time(NULL) < 1700000000) {
		settimeofday(&(struct timeval){ .tv_sec = (time_t)n->valuedouble }, NULL);
	}
}

static const char *check_job(const char *act, int i, const char *text)
{
	const fw_info_t *fw = fw_store_get();
	bool node = i >= 0 && i < nodes_count();

	if (net_local() && (strcmp(act, "release") == 0 || strcmp(act, "get") == 0 ||
			    strcmp(act, "check") == 0 || strcmp(act, "upd") == 0 ||
			    strcmp(act, "saveall") == 0 || strcmp(act, "saverel") == 0)) {
		return "Интернета нет, выбери файл с телефона";
	}
	if (strcmp(act, "home") == 0) {
		return !net_local() ? "Обновлятор уже в сети роутера"
		       : cfg()->ssid[0] ? NULL : "Роутер не настроен, открой настройку";
	}
	if (strcmp(act, "setup") == 0 || strcmp(act, "wipe") == 0 ||
	    strcmp(act, "wipeall") == 0) {
		return NULL;
	}
	if (strcmp(act, "reboot") == 0 || strcmp(act, "off") == 0) {
		esp_ota_img_states_t st = ESP_OTA_IMG_VALID;

#if !CONFIG_ZU_BOARD_STICKS3
		if (act[0] == 'o') {
			return "Эта плата сама выключиться не умеет";
		}
#endif
		/* Непроверенное обновление после перезапуска загрузчик счёл бы неудачным и вернул прежнюю версию. */
		esp_ota_get_state_partition(esp_ota_get_running_partition(), &st);
		return st == ESP_OTA_IMG_PENDING_VERIFY ? "Проверяю обновление, попробуй через минуту" : NULL;
	}
	if (strcmp(act, "scan") == 0 || strcmp(act, "release") == 0 || strcmp(act, "check") == 0) {
		return NULL;
	}
#if !CONFIG_ZU_BOARD_STICKS3
	if (strcmp(act, "led") == 0) {
		return NULL;
	}
#endif
	if (strcmp(act, "saveall") == 0 || strcmp(act, "save") == 0) {
		return lib_ok() ? NULL : "Память прошивок недоступна";
	}
	if (strcmp(act, "load") == 0 || strcmp(act, "del") == 0 || strcmp(act, "star") == 0) {
		return i >= 0 && i < lib_count() ? NULL : "Такого файла нет";
	}
	if (strcmp(act, "delall") == 0) {
		return lib_count() ? NULL : "Память уже пуста";
	}
	if (strcmp(act, "upd") == 0) {
		return self_new()[0] ? NULL : "Новой версии нет";
	}
	if (strcmp(act, "get") == 0 || strcmp(act, "saverel") == 0) {
		return i >= 0 && i < release_count() ? NULL : "Такого файла нет";
	}
	if (strcmp(act, "self") == 0) {
		return fw && fw->kind == FW_SELF ? NULL : "Это прошивка не обновлятора";
	}
	if (strcmp(act, "alias") == 0) {
		return !node ? "Такого узла нет"
		       : !text[0] || strlen(text) >= 48 ? "Имя от 1 до 47 байт, это до 23 русских букв"
							: NULL;
	}
	if (strcmp(act, "batch") == 0) {
		return batch_parse(text);
	}
	if (strcmp(act, "arch") == 0) {
		return intake_queue();
	}
	if (strcmp(act, "ask") == 0) {
		return nodes_own() ? NULL : "Своих компаньонов рядом нет";
	}
	if (strcmp(act, "learn") == 0) {
		return node_mask(text) ? NULL : "Отметь хотя бы один узел";
	}
	if (strcmp(act, "flash") == 0) {
		return !node || !node_usable(node_get(i)) ? "Плата узла неизвестна, выбери его заново"
		       : fw && fw->kind == FW_NRF_BOOT && strcmp(text, "boot") ? "Это загрузчик, обнови страницу и подтверди его замену"
									  : NULL;
	}
	if (strcmp(act, "leave") == 0) {
		return !node || !node_ready(node_get(i)) ? "Узел не в режиме OTA" : NULL;
	}
	return "Неизвестное действие";
}

static const char *start_checked(op_who_t who, const char *from, const char *act, int i, const char *text,
				 uint32_t gen)
{
	const char *err;

	if (!op_try(who, 1500)) {
		return "Обновлятор занят, дождись конца работы";
	}
	err = gen != core_gen() ? "Список или файл изменился, посмотри и нажми ещё раз"
				: check_job(act, i, text);
	if (err) {
		op_end();
		return err;
	}
	strlcpy(s_job.text, text, sizeof(s_job.text));
	s_from = from;
	return job_start(act, i);
}

const char *web_menu_job(const char *act, int i, const char *text, uint32_t gen)
{
	return start_checked(OP_BTN, "📟 С экрана обновлятора", act, i, text, gen);
}

static esp_err_t do_post(httpd_req_t *r)
{
	if (!authed(r)) {
		return ESP_OK;
	}
	cJSON *j = read_json(r), *gen = cJSON_GetObjectItem(j, "gen"), *i = cJSON_GetObjectItem(j, "i");
	int idx = cJSON_IsNumber(i) ? i->valueint : -1;
	const char *err, *act = str(j, "act"), *text = str(j, "text");

	take_time(j);
	/* Без номера состояния не начинаем. */
	err = start_checked(OP_WEB, "🌐 С веб-страницы", act, idx, text,
			    cJSON_IsNumber(gen) ? (uint32_t)gen->valuedouble : ~core_gen());
	cJSON_Delete(j);
	return send_err(r, err);
}

static void url_decode(char *s)
{
	char *w = s;

	for (; *s; s++) {
		if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
			char h[3] = { s[1], s[2], 0 };

			*w++ = (char)strtol(h, NULL, 16);
			s += 2;
		} else {
			*w++ = *s;
		}
	}
	*w = 0;
}

/* Файл с диска: тело запроса пишем сразу во flash. */
static esp_err_t upload_post(httpd_req_t *r)
{
	static char buf[4096];
	static char q[420], name[380]; /* сервер работает в одной задаче, а стек нужен разбору архива */
	char sv[4] = "";
	const char *err = NULL;
	size_t left = r->content_len;
	int stalls = 0;

	if (!authed(r)) {
		return ESP_FAIL; /* тело не читаем, соединение закрываем */
	}
	if (httpd_req_get_url_query_str(r, q, sizeof(q)) != ESP_OK ||
	    httpd_query_key_value(q, "name", name, sizeof(name)) != ESP_OK) {
		send_err(r, "Нет имени файла");
		return ESP_FAIL;
	}
	url_decode(name);
	httpd_query_key_value(q, "save", sv, sizeof(sv));
	if (strlen(name) >= sizeof(s_job.text)) {
		send_err(r, "Слишком длинное имя файла");
		return ESP_FAIL;
	}
	if (!op_try(OP_WEB, 1500)) {
		send_err(r, "Обновлятор занят, дождись конца работы");
		return ESP_FAIL;
	}
	op_status(-1, "⬆️ Загружаю %s…", name);
	led_set(LED_DOWNLOAD);
	core_touch(); /* прежний файл сейчас сотрётся */
	err = intake_begin(name, left, false);
	while (!err && left > 0) {
		int n = httpd_req_recv(r, buf, left > sizeof(buf) ? sizeof(buf) : left);

		if (n == HTTPD_SOCK_ERR_TIMEOUT && ++stalls < 6) {
			continue;
		}
		if (n <= 0) {
			err = "Связь оборвалась при загрузке";
		} else if ((err = intake_write(buf, n)) == NULL) {
			left -= n;
			stalls = 0;
		}
	}
	if (intake_archive()) {
		ESP_LOGI(TAG, "архив принят, запас стека %u", (unsigned)uxTaskGetStackHighWaterMark(NULL));
	}
	utf8_clean(name);
	strlcpy(s_job.text, name, sizeof(s_job.text));
	s_job.err = err;
	/* Проверка и отчёт идут отдельной задачей, итог страница увидит в состоянии. */
	s_from = "🌐 С веб-страницы";
	err = job_start("file", sv[0] == '1');
	send_err(r, err);
	return left ? ESP_FAIL : ESP_OK;
}

void web_start(void)
{
	httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
	httpd_handle_t srv = NULL;
	static const httpd_uri_t uris[] = {
		{ .uri = "/", .method = HTTP_GET, .handler = page_get },
		{ .uri = "/api/login", .method = HTTP_POST, .handler = login_post },
		{ .uri = "/api/state", .method = HTTP_GET, .handler = state_get },
		{ .uri = "/api/log", .method = HTTP_GET, .handler = log_get },
		{ .uri = "/api/stop", .method = HTTP_POST, .handler = stop_post },
		{ .uri = "/api/do", .method = HTTP_POST, .handler = do_post },
		{ .uri = "/api/upload", .method = HTTP_POST, .handler = upload_post },
	};

	for (int i = 0; i < 4; i++) { /* WiFi уже включён: числа настоящие случайные */
		snprintf(s_session + i * 8, 9, "%08lx", (unsigned long)esp_random());
	}
	hc.stack_size = 8192;
	hc.lru_purge_enable = true;
	hc.max_open_sockets = 5;
	if (httpd_start(&srv, &hc) != ESP_OK) {
		ESP_LOGE(TAG, "веб-сервер не запустился");
		return;
	}
	for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
		ESP_ERROR_CHECK(httpd_register_uri_handler(srv, &uris[i]));
	}
	/* Без имени .local страница доступна по IP, поэтому ошибка не фатальна. */
	if (mdns_init() != ESP_OK || mdns_hostname_set(WEB_HOST) != ESP_OK ||
	    mdns_service_add("ZephCore Updater", "_http", "_tcp", 80, NULL, 0) != ESP_OK) {
		ESP_LOGW(TAG, "mDNS не запустился");
	}
	ESP_LOGI(TAG, "страница: http://" WEB_HOST ".local");
}
