/* ZephCore Updater: принимает прошивку в Telegram и заливает её в выбранный узел. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ble.h"
#include "fw_store.h"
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

/* ---------- Подписи узлов: NVS, ключ - MAC ---------- */

static const uint8_t *dev_mac(const target_t *t) { return t->wifi ? t->ap.bssid : t->ble.addr; }

static void mac_key(const target_t *t, char out[16])
{
	const uint8_t *m = dev_mac(t);

	snprintf(out, 16, "%02x%02x%02x%02x%02x%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}

static void dev_title(const target_t *t, char *out, size_t len)
{
	const uint8_t *m = dev_mac(t);
	const char *name = t->wifi ? OTA_SSID : t->ble.name[0] ? t->ble.name : "без имени";
	char key[16], alias[48] = "";
	size_t alen = sizeof(alias);
	nvs_handle_t h;

	mac_key(t, key);
	if (nvs_open("alias", NVS_READONLY, &h) == ESP_OK) {
		if (nvs_get_str(h, key, alias, &alen) != ESP_OK) {
			alias[0] = 0;
		}
		nvs_close(h);
	}
	/* У BLE-адреса NimBLE младший байт первый, у BSSID - последний. */
	snprintf(out, len, "%s%s%s · %s · %02X:%02X · %d dBm", alias, alias[0] ? " · " : "", name,
		 t->wifi ? "WiFi" : "BLE", t->wifi ? m[4] : m[1], t->wifi ? m[5] : m[0],
		 t->wifi ? t->ap.rssi : t->ble.rssi);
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
		tg_send("Формат: /name 2 Кухня (номер из последнего поиска)", NULL);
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
	static char text[2048];
	net_ap_t ap[4];
	const fw_info_t *fw = fw_store_get();
	int msg = tg_send("🔍 Ищу, около 10 секунд…", NULL);
	int na = net_scan_ota(ap, 4), nb = ble_scan(ble, MAX_DEV - na, 8000);
	cJSON *kb = NULL;
	int ready = 0;

	s_nonce = esp_random();
	s_dev_n = 0;
	for (int i = 0; i < na; i++) {
		s_dev[s_dev_n++] = (target_t){ .wifi = true, .ap = ap[i] };
	}
	for (int i = 0; i < nb; i++) {
		s_dev[s_dev_n++] = (target_t){ .ble = ble[i] };
	}

	int n = snprintf(text, sizeof(text), "Файл: %s\n\n", fw ? fw->name : "нет, пришли его мне");

	for (int i = 0; i < s_dev_n && n < (int)sizeof(text) - 256; i++) {
		target_t *t = &s_dev[i];
		char title[128], btn[160];
		const char *st;
		bool dfu = t->wifi || t->ble.dfu;

		dev_title(t, title, sizeof(title));
		if (!dfu) {
			st = "не в OTA, отправь start ota";
		} else if (!fw) {
			st = "готов, нет файла";
		} else {
			switch (match(t)) {
			case BOARD_MATCH:   st = "✅ готов"; break;
			case BOARD_UNKNOWN: st = "⚠️ плату проверить не могу"; break;
			default:            st = "⛔ файл от другой платы"; break;
			}
		}
		n += snprintf(text + n, sizeof(text) - n, "%d. %s\n    %s\n", i + 1, title, st);
		if (dfu) {
			ready++;
			snprintf(btn, sizeof(btn), "%d. %s", i + 1, title);
			kb = row(kb, btn, 'p', i);
		}
	}
	if (!s_dev_n) {
		n += snprintf(text + n, sizeof(text) - n, "Никого не нашёл.\n");
	}
	snprintf(text + n, sizeof(text) - n, "\n%s",
		 ready ? "Куда заливать?" : "Отправь узлу start ota и ищи снова.");
	kb = row(kb, "🔍 Искать снова", 's', 0);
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
	char title[128], text[512];
	cJSON *kb = NULL;

	dev_title(t, title, sizeof(title));
	if (fw && m != BOARD_MISMATCH) {
		snprintf(text, sizeof(text), "Залить\n%s\nв\n%s?%s", fw->name, title,
			 m == BOARD_UNKNOWN ? "\n\n⚠️ Имя загрузчика незнакомое, плату проверить "
					      "не могу. Чужая прошивка не запустится."
			 : t->wifi ? "\n\nПлату проверю после подключения, перед заливкой."
				   : "");
		kb = row(kb, "✅ Да, залить", 'y', i);
	} else {
		snprintf(text, sizeof(text), "%s\n%s", title,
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
	char node[96] = "", text[384];

	if (match(&t) == BOARD_MISMATCH) {
		tg_send("Файл не подходит этому узлу", NULL);
		return;
	}
	s_nonce = esp_random(); /* второе нажатие той же кнопки не сработает */
	if (t.wifi) {
		tg_send("⏳ Ухожу на точку узла. Минуту-другую меня не будет на связи.", NULL);
		err = wifi_ota_flash(t.ap.bssid, node, sizeof(node));
		net_wait(60000);
	} else {
		s_progress_msg = tg_send("⏳ Подключаюсь по BLE…", NULL);
		s_progress_at = esp_timer_get_time();
		err = ble_dfu_flash(&t.ble, on_progress);
	}
	if (err) {
		snprintf(text, sizeof(text), "❌ %s%s%s\n\n%s", node, node[0] ? ": " : "", err,
			 t.wifi ? "Точка узла осталась открытой: повтори или отправь stop ota."
				: "Узел остался в DFU: нажми «Искать» и повтори.");
	} else {
		snprintf(text, sizeof(text), "✅ Залито%s%s. Проверь версию через удалённый CLI.",
			 node[0] ? " в " : "", node);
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
	const char *err = ble_dfu_leave(&s_dev[i].ble);

	tg_send(err ? err : "↩️ Отправил сброс. Если заливка не начиналась, узел вернётся на "
			    "старой прошивке.", NULL);
}

static void do_self_update(void)
{
	const fw_info_t *fw = fw_store_get();

	if (!fw || fw->kind != FW_SELF) {
		return;
	}
	const char *err = fw_store_self_update();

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
	const char *err = tg_download(id, (uint32_t)size->valuedouble);

	if (!err) {
		err = fw_store_finish(name);
	}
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
	char text[384];

	if (strcmp(t, "/scan") == 0) {
		do_scan();
	} else if (strncmp(t, "/name ", 6) == 0) {
		set_alias(t + 6);
	} else {
		const fw_info_t *fw = fw_store_get();

		snprintf(text, sizeof(text),
			 "ZephCore Updater %s\nФайл: %s\n\n"
			 "1. Пришли …-OTA-….zip (nRF52) или …-update.bin (ESP32-репитер)\n"
			 "2. Отправь узлу start ota\n3. /scan и выбери узел\n\n"
			 "/name 2 Кухня - подписать узел из списка",
			 esp_app_get_description()->version, fw ? fw->name : "нет");
		tg_send(text, NULL);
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
	bool greeted = false;

	for (;;) {
		cJSON *b = cJSON_CreateObject(), *root;

		cJSON_AddNumberToObject(b, "offset", (double)offset);
		cJSON_AddNumberToObject(b, "limit", 1);
		cJSON_AddNumberToObject(b, "timeout", greeted ? 25 : 0);
		cJSON *res = tg_call("getUpdates", b, 40000, &root);

		if (!res) {
			/* Свежая прошивка без связи: перезагрузка вернёт прежнюю. */
			if (esp_timer_get_time() - last_ok > OFFLINE_US) {
				ESP_LOGE(TAG, "нет Telegram 15 минут, перезагрузка");
				esp_restart();
			}
			vTaskDelay(pdMS_TO_TICKS(5000));
			continue;
		}
		if (!greeted) {
			greeted = true;
			esp_ota_mark_app_valid_cancel_rollback();
			tg_send("🟢 Обновлятор на связи. /scan - поиск узлов", NULL);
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
	s_nonce = esp_random();
	ESP_ERROR_CHECK(net_init());
	ble_init();
	xTaskCreate(bot_task, "bot", 16384, NULL, 5, NULL);
}
