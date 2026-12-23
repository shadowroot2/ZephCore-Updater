/* ZephCore Updater: принимает прошивку в Telegram и заливает её в выбранный узел. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ble.h"
#include "fw_store.h"
#include "led.h"
#include "net.h"
#include "secrets.h"
#include "tg.h"
#include "wifi_ota.h"

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

static const char *TAG = "main";
#define MAX_DEV      12
#define OTAFIX_URL   "https://github.com/oltaco/Adafruit_nRF52_Bootloader_OTAFIX/releases/latest"
/* В официальном OTAFIX платы M8 нет, загрузчик приложен к релизу ShadoW */
#define OTAFIX_M8_URL "https://github.com/shadowroot2/ZephCore/releases/tag/shadow-v20261222.1"
#define OFFLINE_US   (15 * 60 * 1000000LL) /* без Telegram столько - перезагрузка */

typedef struct {
	bool wifi;
	ble_dev_t ble;
	net_ap_t ap;
} target_t;

static target_t s_dev[MAX_DEV];
static int s_dev_n;
/* Кнопки действуют, только пока совпадает номер: после перезагрузки, нового файла
 * или нового поиска старые кнопки ничего не прошьют. */
static uint32_t s_nonce;
static int s_progress_msg;
static int64_t s_progress_at;

/* ---------- Кнопки ---------- */

static cJSON *row(cJSON *kb, const char *text, char act, int idx)
{
	char data[32];
	cJSON *r = cJSON_CreateArray(), *b = cJSON_CreateObject();

	if (!kb) {
		kb = cJSON_CreateArray();
	}
	snprintf(data, sizeof(data), "%c:%08lx:%d", act, (unsigned long)s_nonce, idx);
	cJSON_AddStringToObject(b, "text", text);
	cJSON_AddStringToObject(b, "callback_data", data);
	cJSON_AddItemToArray(r, b);
	cJSON_AddItemToArray(kb, r);
	return kb;
}

static cJSON *link_row(cJSON *kb, const char *text, const char *url)
{
	cJSON *r = cJSON_CreateArray(), *b = cJSON_CreateObject();

	cJSON_AddStringToObject(b, "text", text);
	cJSON_AddStringToObject(b, "url", url);
	cJSON_AddItemToArray(r, b);
	cJSON_AddItemToArray(kb, r);
	return kb;
}

/* ---------- Подписи узлов: NVS, ключ - MAC ---------- */

static const uint8_t *dev_mac(const target_t *t) { return t->wifi ? t->ap.bssid : t->ble.addr; }

static void mac_key(const target_t *t, char out[16])
{
	const uint8_t *m = dev_mac(t);

	snprintf(out, 16, "%02x%02x%02x%02x%02x%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}

/* Имена приходят из эфира. Битый UTF-8 Telegram не примет вместе со всем сообщением. */
static void utf8_clean(char *s)
{
	for (uint8_t *p = (uint8_t *)s; *p;) {
		int n = *p < 0x80 ? 1 : (*p & 0xE0) == 0xC0 ? 2 : (*p & 0xF0) == 0xE0 ? 3
			: (*p & 0xF8) == 0xF0 ? 4 : 0;
		bool ok = n && !(n == 1 && *p < 0x20);

		for (int i = 1; ok && i < n; i++) {
			ok = (p[i] & 0xC0) == 0x80;
		}
		if (!ok) {
			*p = '?';
			n = 1;
		}
		p += n;
	}
}

static const char *signal_dot(int rssi)
{
	return rssi >= -75 ? "🟢" : rssi >= -88 ? "🟡" : "🔴";
}

static const char *dev_dot(const target_t *t)
{
	return signal_dot(t->wifi ? t->ap.rssi : t->ble.rssi);
}

/* name - подпись или имя из эфира, info - подробности под ним, может быть пустой */
static void dev_describe(const target_t *t, char *name, size_t nlen, char *info, size_t ilen)
{
	const uint8_t *m = dev_mac(t);
	const char *model = t->wifi ? "ESP32-репитер" : t->ble.dfu ? fw_dfu_model(t->ble.name) : NULL;
	const char *air = model ? model : t->ble.name[0] ? t->ble.name : "Без имени";
	char key[16];
	size_t alen = nlen;
	bool alias = false;
	nvs_handle_t h;

	mac_key(t, key);
	if (nvs_open("alias", NVS_READONLY, &h) == ESP_OK) {
		alias = nvs_get_str(h, key, name, &alen) == ESP_OK;
		nvs_close(h);
	}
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

static void set_alias(const char *arg)
{
	char *end;
	long i = strtol(arg, &end, 10);
	char key[16];
	nvs_handle_t h;

	while (*end == ' ') {
		end++;
	}
	if (i < 1 || i > s_dev_n || !*end || strlen(end) >= 48) {
		tg_send("Формат: /name 2 Репитер балкон (номер из последнего поиска)", NULL);
		return;
	}
	mac_key(&s_dev[i - 1], key);
	esp_err_t err = nvs_open("alias", NVS_READWRITE, &h);

	if (err == ESP_OK) {
		err = nvs_set_str(h, key, end);
		if (err == ESP_OK) {
			err = nvs_commit(h);
		}
		nvs_close(h);
	}
	tg_send(err == ESP_OK ? "Подписал" : "Не сохранилось", NULL);
}

/* ---------- Поиск ---------- */

static board_match_t match(const target_t *t)
{
	const fw_info_t *fw = fw_store_get();

	if (!fw || fw->kind != (t->wifi ? FW_ESP_BIN : FW_NRF_ZIP)) {
		return BOARD_MISMATCH;
	}
	/* Плату WiFi-узла узнаем только после подключения, из /identity. */
	return t->wifi ? BOARD_MATCH : fw_match_dfu(fw, t->ble.name);
}

static void do_scan(void)
{
	static ble_dev_t ble[MAX_DEV];
	static char text[3072];
	net_ap_t ap[4];
	const fw_info_t *fw = fw_store_get();
	int msg = tg_send("🔍 Ищу, около 10 секунд…", NULL);
	led_set(LED_SCAN);
	int na = net_scan_ota(ap, 4), nb = ble_scan(ble, MAX_DEV - na, 8000);
	led_set(LED_IDLE);
	ESP_LOGI(TAG, "поиск: WiFi %d, BLE %d", na, nb);
	for (int i = 0; i < nb; i++) {
		ESP_LOGI(TAG, "  %s %s %d dBm", ble[i].dfu ? "[OTA]" : "[обычный]", ble[i].name,
			 ble[i].rssi);
	}
	cJSON *kb = NULL;
	int ready = 0;

	s_nonce = esp_random();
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

	int n = snprintf(text, sizeof(text), "📦 %s\n", fw ? fw->name : "Файл ещё не прислан");

	for (int i = 0; i < s_dev_n && n < (int)sizeof(text) - 400; i++) {
		target_t *t = &s_dev[i];
		char name[64], info[128], btn[96];
		const char *note = "";

		dev_describe(t, name, sizeof(name), info, sizeof(info));
		if (i == 0 && ready) {
			n += snprintf(text + n, sizeof(text) - n, "\n🚀 Ждут прошивку\n");
		} else if (i == ready) {
			n += snprintf(text + n, sizeof(text) - n, "\n💤 В обычном режиме\n");
		}
		if (i < ready) {
			if (fw) {
				board_match_t m = match(t);

				note = m == BOARD_MATCH ? "\n     ✅ файл подходит"
				       : m == BOARD_UNKNOWN ? "\n     ⚠️ плату проверить не могу"
							    : "\n     ⛔ файл от другой платы";
				if (t->wifi && m == BOARD_MATCH) {
					note = "\n     ✅ плату проверю перед заливкой";
				}
			}
			snprintf(btn, sizeof(btn), "%d. %s", i + 1, name);
			kb = row(kb, btn, 'p', i);
		}
		n += snprintf(text + n, sizeof(text) - n, "%d. %s %s%s%s%s\n", i + 1, dev_dot(t),
			      name, info[0] ? "\n     " : "", info, note);
	}
	snprintf(text + n, sizeof(text) - n, "\n%s",
		 !s_dev_n ? "🤷 Никого не нашёл. Отправь узлу start ota и ищи снова."
		 : !ready ? "Чтобы прошить узел, отправь ему start ota и ищи снова."
		 : fw     ? "Куда заливать?"
			  : "Пришли файл прошивки, потом выбери узел.");
	kb = row(kb, "🔄 Искать снова", 's', 0);
	if (msg) {
		tg_edit(msg, text, kb);
	} else {
		tg_send(text, kb);
	}
}

static void do_pick(int i)
{
	target_t *t = &s_dev[i];
	const fw_info_t *fw = fw_store_get();
	board_match_t m = match(t);
	char name[64], info[128], text[640];
	cJSON *kb = NULL;

	dev_describe(t, name, sizeof(name), info, sizeof(info));
	if (fw && m != BOARD_MISMATCH) {
		snprintf(text, sizeof(text), "Залить прошивку?\n\n📦 %s\n%s %s\n     %s%s", fw->name, dev_dot(t), name, info,
			 m == BOARD_UNKNOWN ? "\n\n⚠️ Имя загрузчика незнакомое, плату проверить "
					      "не могу. Чужая прошивка не запустится."
			 : t->wifi ? "\n\nПлату проверю после подключения, перед заливкой."
				   : "");
		kb = row(kb, "✅ Да, залить", 'y', i);
	} else {
		snprintf(text, sizeof(text), "%s %s\n     %s\n\n%s", dev_dot(t), name, info,
			 fw ? "Файл не подходит этому узлу, заливать не буду."
			    : "Сначала пришли файл прошивки.");
	}
	if (!t->wifi) {
		kb = row(kb, "↩️ Вернуть без прошивки", 'b', i);
	}
	kb = row(kb, "Отмена", 'n', 0);
	tg_send(text, kb);
}

/* ---------- Заливка ---------- */

static void on_progress(int pct)
{
	char text[64];

	/* Правка сообщения останавливает заливку на секунду: не чаще раза в 10 с. */
	if (esp_timer_get_time() - s_progress_at < 10 * 1000000LL) {
		return;
	}
	s_progress_at = esp_timer_get_time();
	snprintf(text, sizeof(text), "⏳ Заливаю… %d %%", pct);
	tg_edit(s_progress_msg, text, NULL);
}

static void do_flash(int i)
{
	target_t t = s_dev[i];
	const char *err;
	char node[96] = "", text[768];
	bool not_started = false;

	if (match(&t) == BOARD_MISMATCH) {
		tg_send("Файл не подходит этому узлу", NULL);
		return;
	}
	led_set(LED_FLASH);
	s_nonce = esp_random(); /* второе нажатие той же кнопки не сработает */
	if (t.wifi) {
		tg_send("⏳ Ухожу на точку узла. Минуту-другую меня не будет на связи.", NULL);
		err = wifi_ota_flash(t.ap.bssid, node, sizeof(node));
		net_wait(60000);
	} else {
		s_progress_msg = tg_send("⏳ Подключаюсь по BLE…", NULL);
		s_progress_at = esp_timer_get_time();
		err = ble_dfu_flash(&t.ble, on_progress);
		if (!err) {
			tg_edit(s_progress_msg, "⏳ Прошивка записана. Проверяю, запустился ли узел…",
				NULL);
			led_set(LED_SCAN);
			not_started = ble_dfu_came_back(&t.ble);
		}
	}
	led_set(err || not_started ? LED_ERROR : LED_OK);
	ESP_LOGI(TAG, "заливка: %s", err ? err : not_started ? "записано, но не запустилось" : "успех");
	if (not_started) {
		snprintf(text, sizeof(text),
			 "⚠️ Прошивка записана и CRC верный, но узел снова в загрузчике.\n"
			 "Загрузчик: %s\n\nПопробуй «Искать» → «Вернуть без прошивки»: "
			 "это перезапуск, прошивка останется.",
			 ble_dfu_bootloader()[0] ? ble_dfu_bootloader() : "версия неизвестна");
	} else if (err) {
		snprintf(text, sizeof(text), "❌ %s%s%s\n\n%s", node, node[0] ? ": " : "", err,
			 t.wifi ? "Точка узла осталась открытой: повтори или отправь stop ota."
				: "Узел остался в DFU: нажми «Искать» и повтори.");
	} else {
		snprintf(text, sizeof(text), "✅ Залито%s%s%s. Проверь версию через удалённый CLI.",
			 node[0] ? " в " : "", node, t.wifi ? "" : ", узел вышел из режима OTA");
	}
	cJSON *kb = row(NULL, "🔍 Искать", 's', 0);

	for (int k = 0; k < 5; k++) { /* сеть после WiFi OTA поднимается не сразу */
		if (tg_send(text, k == 0 ? kb : NULL)) {
			return;
		}
		vTaskDelay(pdMS_TO_TICKS(5000));
	}
}

static void do_leave(int i)
{
	if (s_dev[i].wifi) {
		return;
	}
	led_set(LED_FLASH);
	ble_dev_t dev = s_dev[i].ble;
	const char *err = ble_dfu_leave(&dev);
	char text[256];

	if (!err) {
		tg_send("↩️ Отправил сброс, проверяю…", NULL);
		led_set(LED_SCAN);
		if (ble_dfu_came_back(&dev)) {
			snprintf(text, sizeof(text),
				 "Узел снова в загрузчике: рабочей прошивки в нём нет, залей её заново.\n"
				 "Загрузчик: %s", ble_dfu_bootloader());
			err = text;
		}
	}
	led_set(err ? LED_ERROR : LED_OK);
	ESP_LOGI(TAG, "возврат: %s", err ? err : "успех");

	tg_send(err ? err : "✅ Узел вышел из режима OTA", NULL);
}

static void do_self_update(void)
{
	const fw_info_t *fw = fw_store_get();

	if (!fw || fw->kind != FW_SELF) {
		return;
	}
	led_set(LED_FLASH);
	const char *err = fw_store_self_update();

	led_set(err ? LED_ERROR : LED_OK);

	tg_send(err ? err : "Обновился, перезагружаюсь. Если новая версия не выйдет на связь, "
			    "вернусь на старую.", NULL);
	if (!err) {
		esp_restart();
	}
}

/* ---------- Входящие ---------- */

static void on_document(cJSON *doc)
{
	const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(doc, "file_name"));
	const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(doc, "file_id"));
	cJSON *size = cJSON_GetObjectItem(doc, "file_size");
	char text[384];

	if (!name || !id || !cJSON_IsNumber(size) || size->valuedouble < 1 ||
	    size->valuedouble > fw_store_capacity()) {
		tg_send("Не могу принять этот файл (предел 4 МБ)", NULL);
		return;
	}
	s_nonce = esp_random();
	int msg = tg_send("⬇️ Скачиваю…", NULL);
	led_set(LED_DOWNLOAD);
	const char *err = tg_download(id, (uint32_t)size->valuedouble);

	if (!err) {
		err = fw_store_finish(name);
	}
	led_set(err ? LED_ERROR : LED_OK);
	ESP_LOGI(TAG, "файл %s: %s", name, err ? err : "принят");
	if (err) {
		snprintf(text, sizeof(text), "❌ %s", err);
		tg_edit(msg, text, NULL);
		return;
	}
	const fw_info_t *fw = fw_store_get();

	if (fw->kind == FW_SELF) {
		tg_edit(msg, "Это прошивка для меня самого. Обновиться?",
			row(row(NULL, "✅ Обновиться", 'u', 0), "Отмена", 'n', 0));
		return;
	}
	snprintf(text, sizeof(text),
		 "✅ Файл проверен: %s\nПлата: %s, %u КБ\n\nОтправь узлу start ota и нажми «Искать».",
		 fw->name, fw->board, (unsigned)(fw->img_size / 1024));
	tg_edit(msg, text, row(NULL, "🔍 Искать", 's', 0));
}

static void on_text(const char *t)
{
	char text[1536];

	if (strcmp(t, "/scan") == 0) {
		do_scan();
	} else if (strncmp(t, "/name ", 6) == 0) {
		set_alias(t + 6);
	} else {
		const fw_info_t *fw = fw_store_get();

		snprintf(text, sizeof(text),
			 "📡 Обновлятор\n"
			 "Обновляю узлы ZephCore по воздуху\n\n"
			 "Как обновить узел:\n"
			 "1️⃣ Пришли мне файл прошивки\n"
			 "      • nRF52: …-OTA-….zip\n"
			 "      • ESP32-репитер: …-update.bin\n"
			 "2️⃣ Отправь узлу start ota\n"
			 "3️⃣ Нажми «Искать» и выбери узел\n\n"
			 "🏷 Подписать узел из списка:\n"
			 "      /name 2 Репитер балкон\n\n"
			 "⚠️ Узлам на nRF52 нужен загрузчик OTAFIX. Со штатным обновление "
			 "по воздуху может не сработать. Поставь его заранее по USB, "
			 "строго для своей платы.\n\n"
			 "📦 Файл: %s\n"
			 "⚙️ Версия: %s",
			 fw ? fw->name : "ещё не прислан", esp_app_get_description()->version);
		cJSON *kb = row(NULL, "🔍 Искать", 's', 0);

		link_row(kb, "🧰 Загрузчики OTAFIX", OTAFIX_URL);
		link_row(kb, "🧰 Загрузчик для ThinkNode M8", OTAFIX_M8_URL);
		tg_send(text, kb);
	}
}

static void on_callback(cJSON *cb)
{
	const char *data = cJSON_GetStringValue(cJSON_GetObjectItem(cb, "data"));
	const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(cb, "id"));
	unsigned long nonce = 0;
	char act = 0;
	int i = -1;

	bool ok = data && sscanf(data, "%c:%lx:%d", &act, &nonce, &i) == 3 &&
		  (act == 's' || nonce == s_nonce);

	if (id) {
		cJSON *b = cJSON_CreateObject(), *root;

		cJSON_AddStringToObject(b, "callback_query_id", id);
		if (!ok) {
			cJSON_AddStringToObject(b, "text", "Кнопка устарела, поищи заново");
		}
		tg_call("answerCallbackQuery", b, 10000, &root);
		cJSON_Delete(root);
	}
	if (!ok) {
		return;
	}
	if (act == 's') {
		do_scan();
	} else if (act == 'u') {
		do_self_update();
	} else if (act == 'n') {
		s_nonce = esp_random();
		tg_send("Отменил", NULL);
	} else if (i >= 0 && i < s_dev_n) {
		switch (act) {
		case 'p': do_pick(i); break;
		case 'y': do_flash(i); break;
		case 'b': do_leave(i); break;
		}
	}
}

static bool from_admin(cJSON *obj)
{
	cJSON *id = cJSON_GetObjectItem(cJSON_GetObjectItem(obj, "from"), "id");

	return cJSON_IsNumber(id) && (long long)id->valuedouble == ADMIN_ID;
}

static void bot_task(void *arg)
{
	int64_t offset = 0, last_ok = esp_timer_get_time();
	bool greeted = false, offline = true;

	for (;;) {
		cJSON *b = cJSON_CreateObject(), *root;

		cJSON_AddNumberToObject(b, "offset", (double)offset);
		cJSON_AddNumberToObject(b, "limit", 1);
		cJSON_AddNumberToObject(b, "timeout", greeted ? 25 : 0);
		cJSON *res = tg_call("getUpdates", b, 40000, &root);

		if (!res) {
			offline = true;
			led_set(LED_CONNECTING);
			/* Свежая прошивка без связи: перезагрузка вернёт прежнюю. */
			if (esp_timer_get_time() - last_ok > OFFLINE_US) {
				ESP_LOGE(TAG, "нет Telegram 15 минут, перезагрузка");
				esp_restart();
			}
			vTaskDelay(pdMS_TO_TICKS(5000));
			continue;
		}
		if (offline) {
			offline = false;
			led_set(LED_IDLE);
		}
		if (!greeted) {
			greeted = true;
			esp_ota_mark_app_valid_cancel_rollback();
			tg_send("🟢 Обновлятор на связи", row(NULL, "🔍 Искать", 's', 0));
		}
		cJSON *u = cJSON_DetachItemFromArray(res, 0);

		cJSON_Delete(root);
		if (u) {
			offset = (int64_t)cJSON_GetObjectItem(u, "update_id")->valuedouble + 1;

			/* Подтверждаем до обработки: иначе перезагрузка повторит команду. */
			cJSON *a = cJSON_CreateObject(), *aroot;

			cJSON_AddNumberToObject(a, "offset", (double)offset);
			cJSON_AddNumberToObject(a, "limit", 1);
			tg_call("getUpdates", a, 15000, &aroot);
			cJSON_Delete(aroot);

			cJSON *m = cJSON_GetObjectItem(u, "message");
			cJSON *cb = cJSON_GetObjectItem(u, "callback_query");

			if (m && from_admin(m)) {
				cJSON *doc = cJSON_GetObjectItem(m, "document");
				const char *t = cJSON_GetStringValue(cJSON_GetObjectItem(m, "text"));

				if (doc) {
					on_document(doc);
				} else if (t) {
					on_text(t);
				}
			} else if (cb && from_admin(cb)) {
				on_callback(cb);
			}
			cJSON_Delete(u);
		}
		last_ok = esp_timer_get_time();
	}
}

void app_main(void)
{
	esp_err_t err = nvs_flash_init();

	if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
		ESP_ERROR_CHECK(nvs_flash_erase());
		err = nvs_flash_init();
	}
	ESP_ERROR_CHECK(err);
	ESP_ERROR_CHECK(fw_store_init());
	led_init();
	s_nonce = esp_random();
	ESP_ERROR_CHECK(net_init());
	ble_init();
	xTaskCreate(bot_task, "bot", 16384, NULL, 5, NULL);
}
