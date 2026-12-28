#include "portal.h"
#include "board.h"
#include "cfg.h"

#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

static const char *TAG = "portal";
#define TIMEOUT_MS (10 * 60 * 1000)

extern const char page_start[] asm("_binary_portal_html_start");
static const char *s_err;
static SemaphoreHandle_t s_saved;
static volatile TickType_t s_seen; /* когда страницей пользовались */

/* На любой DNS-запрос отвечаем своим адресом: телефон сам откроет страницу. */
static void dns_task(void *arg)
{
	uint8_t b[300];
	struct sockaddr_in a = {
		.sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(INADDR_ANY),
	};
	int s = socket(AF_INET, SOCK_DGRAM, 0);

	if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
		ESP_LOGE(TAG, "DNS не запустился");
		vTaskDelete(NULL);
	}
	for (;;) {
		struct sockaddr_in from;
		socklen_t fl = sizeof(from);
		int n = recvfrom(s, b, sizeof(b) - 16, 0, (struct sockaddr *)&from, &fl);
		int q = 12;

		/* Только обычный запрос с одним вопросом. */
		if (n < 17 || (b[2] & 0xF8) || b[4] != 0 || b[5] != 1) {
			continue;
		}
		while (q < n && b[q]) {
			q += b[q] + 1;
		}
		q += 5; /* ноль в конце имени, тип и класс */
		if (q > n) {
			continue;
		}
		bool is_a = b[q - 4] == 0 && b[q - 3] == 1;
		static const uint8_t ans[] = { 0xC0, 12, 0, 1, 0, 1, 0, 0, 0, 30, 0, 4,
					       192, 168, 4, 1 };

		b[2] = 0x84 | (b[2] & 1);
		b[3] = 0;
		memset(b + 6, 0, 6);
		if (is_a) { /* на AAAA и прочее - пустой ответ */
			b[7] = 1;
			memcpy(b + q, ans, sizeof(ans));
			q += sizeof(ans);
		}
		sendto(s, b, q, 0, (struct sockaddr *)&from, fl);
	}
}

static esp_err_t send_json(httpd_req_t *r, cJSON *j)
{
	char *s = cJSON_PrintUnformatted(j);

	s_seen = xTaskGetTickCount();
	cJSON_Delete(j);
	httpd_resp_set_type(r, "application/json");
	httpd_resp_set_hdr(r, "Cache-Control", "no-store");
	esp_err_t e = s ? httpd_resp_sendstr(r, s) : httpd_resp_send_500(r);

	free(s);
	return e;
}

static esp_err_t page_get(httpd_req_t *r)
{
	httpd_resp_set_type(r, "text/html; charset=utf-8");
	httpd_resp_set_hdr(r, "Cache-Control", "no-store");
	return httpd_resp_sendstr(r, page_start);
}

/* Сами пароль и токен странице не отдаём, только факт, что они есть. */
static esp_err_t info_get(httpd_req_t *r)
{
	cJSON *j = cJSON_CreateObject();
	char admin[24] = "";

	if (cfg()->admin > 0) {
		snprintf(admin, sizeof(admin), "%lld", (long long)cfg()->admin);
	}
	cJSON_AddStringToObject(j, "ssid", cfg()->ssid);
	cJSON_AddStringToObject(j, "admin", admin);
	cJSON_AddBoolToObject(j, "token", cfg()->token[0] != 0);
	/* Пока сервисы не выбирали, предлагаем оба. */
	cJSON_AddBoolToObject(j, "tg", !cfg()->svc_set || !cfg()->ssid[0] || cfg()->tg);
	cJSON_AddBoolToObject(j, "web", !cfg()->svc_set || cfg()->web);
	cJSON_AddBoolToObject(j, "webpass", cfg()->web_pass[0] != 0);
	cJSON_AddStringToObject(j, "ver", esp_app_get_description()->version);
	cJSON_AddStringToObject(j, "btn", BOARD_BTN);
	cJSON_AddBoolToObject(j, "ai", cfg()->ai);
	cJSON_AddBoolToObject(j, "aikey", cfg()->ai_key[0] != 0);
	cJSON_AddBoolToObject(j, "apdef", strcmp(cfg()->ap_pass, AP_PASS_DEFAULT) == 0);
	cJSON_AddBoolToObject(j, "pindef", cfg()->ble_pin == BLE_PIN_DEFAULT);
	char z[40];
	cJSON *zones = cJSON_AddArrayToObject(j, "zones");

	cfg_zone_label(-1, z, sizeof(z));
	cJSON_AddStringToObject(j, "zone", z);
	for (int i = 0; i < cfg_zone_count(); i++) {
		cfg_zone_label(i, z, sizeof(z));
		cJSON_AddItemToArray(zones, cJSON_CreateString(z));
	}
	cJSON_AddStringToObject(j, "err", s_err);
	return send_json(r, j);
}

static esp_err_t scan_get(httpd_req_t *r)
{
	uint16_t n = 24;
	wifi_ap_record_t *ap = calloc(n, sizeof(*ap));
	cJSON *j = cJSON_CreateArray();

	/* Записи уже отсортированы по сигналу. */
	if (!ap || esp_wifi_scan_start(NULL, true) != ESP_OK ||
	    esp_wifi_scan_get_ap_records(&n, ap) != ESP_OK) {
		n = 0;
	}
	for (int i = 0; i < n; i++) {
		bool dup = ap[i].ssid[0] == 0;

		for (int k = 0; k < i; k++) {
			dup |= strcmp((char *)ap[i].ssid, (char *)ap[k].ssid) == 0;
		}
		if (dup) {
			continue;
		}
		cJSON *o = cJSON_CreateObject();

		cJSON_AddStringToObject(o, "ssid", (char *)ap[i].ssid);
		cJSON_AddNumberToObject(o, "rssi", ap[i].rssi);
		cJSON_AddBoolToObject(o, "open", ap[i].authmode == WIFI_AUTH_OPEN);
		cJSON_AddItemToArray(j, o);
	}
	free(ap);
	ESP_LOGI(TAG, "найдено сетей: %d", cJSON_GetArraySize(j));
	return send_json(r, j);
}

static const char *field(cJSON *j, const char *key)
{
	const char *s = cJSON_GetStringValue(cJSON_GetObjectItem(j, key));

	return s ? s : "";
}

static bool token_ok(const char *t)
{
	size_t digits = strspn(t, "0123456789"), len = strlen(t);

	return digits > 0 && t[digits] == ':' && len >= digits + 30 && len < sizeof(cfg()->token) &&
	       strspn(t + digits + 1, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
				      "0123456789_-") == len - digits - 1;
}

/* Пароль WPA2 - только ASCII; пароль страницы удобнее держать таким же. */
static bool ascii(const char *s)
{
	for (; *s; s++) {
		if (*s < 0x20 || *s > 0x7E) {
			return false;
		}
	}
	return true;
}

/* Пароль своих сетей, PIN компаньонов и часовой пояс. Пустое поле - оставить прежнее. */
static const char *apply_own(cfg_t *c, cJSON *j)
{
	const char *ap = field(j, "appass"), *pin = field(j, "blepin");
	const int zone = cfg_zone_find(field(j, "zone"));

	if (zone >= 0) {
		cfg_put_zone(c, zone);
	}

	if (ap[0]) {
		if (strlen(ap) < 8 || strlen(ap) > 63 || !ascii(ap)) {
			return "Пароль сети платы должен быть от 8 до 63 латинских букв, цифр и знаков";
		}
		strlcpy(c->ap_pass, ap, sizeof(c->ap_pass));
	}
	if (pin[0]) {
		if (strlen(pin) != 6 || strspn(pin, "0123456789") != 6 || pin[0] == '0') {
			return "PIN компаньонов - 6 цифр, от 100000 до 999999";
		}
		c->ble_pin = strtoul(pin, NULL, 10);
	}
	return NULL;
}

static const char *apply_web(cfg_t *c, const char *wp)
{
	if (wp[0]) {
		if (strlen(wp) < 8 || strlen(wp) > 63 || !ascii(wp)) {
			return "Пароль страницы должен быть от 8 до 63 латинских букв, цифр и знаков";
		}
		strlcpy(c->web_pass, wp, sizeof(c->web_pass));
	} else if (!c->web_pass[0]) {
		return "Придумай пароль для веб-страницы";
	}
	return NULL;
}

/* Работа без роутера: WiFi и бот не нужны, прежние их настройки не трогаем. */
static const char *apply_solo(cJSON *j)
{
	cfg_t c = *cfg();
	const char *err = apply_web(&c, field(j, "webpass"));

	err = err ? err : apply_own(&c, j);
	if (err) {
		return err;
	}
	c.web = true;
	c.tg = c.tg && c.ssid[0] && c.token[0] && c.admin > 0;
	if (cfg_save(&c) != ESP_OK) {
		return "Не сохранилось во flash";
	}
	cfg_request_solo();
	return NULL;
}

static const char *apply(cJSON *j)
{
	cfg_t c = *cfg();
	const char *ssid = field(j, "ssid"), *pass = field(j, "pass"), *token = field(j, "token");
	const char *admin = field(j, "admin"), *wp = field(j, "webpass");
	const char *ai = field(j, "aikey");
	char *end;

	if (cJSON_IsTrue(cJSON_GetObjectItem(j, "solo"))) {
		return apply_solo(j);
	}
	c.verified = false;
	c.tg = cJSON_IsTrue(cJSON_GetObjectItem(j, "tg"));
	c.web = cJSON_IsTrue(cJSON_GetObjectItem(j, "web"));
	if (!c.tg && !c.web) {
		return "Включи хотя бы один сервис: Telegram или веб-страницу";
	}
	if (!ssid[0] || strlen(ssid) >= sizeof(c.ssid)) {
		return "Укажи имя сети (до 32 байт) или выбери «Работать без роутера»";
	}
	/* Пустой пароль: для той же сети - прежний, для новой - сеть без пароля. */
	if (pass[0] || strcmp(ssid, c.ssid) != 0 || cJSON_IsTrue(cJSON_GetObjectItem(j, "open"))) {
		if (pass[0] && (strlen(pass) < 8 || strlen(pass) > 63)) {
			return "Пароль WiFi должен быть от 8 до 63 символов";
		}
		strlcpy(c.pass, pass, sizeof(c.pass));
	}
	strlcpy(c.ssid, ssid, sizeof(c.ssid));
	if (c.tg && token[0]) {
		if (!token_ok(token)) {
			return "Токен не похож на настоящий, скопируй его из BotFather целиком";
		}
		strlcpy(c.token, token, sizeof(c.token));
	} else if (c.tg && !c.token[0]) {
		return "Укажи токен бота";
	}
	if (c.tg) {
		c.admin = strtoll(admin, &end, 10);
		if (!admin[0] || *end || c.admin <= 0) {
			return "Telegram ID - это число, узнай его у @userinfobot";
		}
	}
	c.ai = cJSON_IsTrue(cJSON_GetObjectItem(j, "ai"));
	if (c.tg && c.ai && !ai[0] && !c.ai_key[0]) {
		return "Впиши ключ Gemini или выключи ИИ-помощника";
	}
	if (c.tg && c.ai && ai[0]) {
		if (strlen(ai) < 20 || strlen(ai) >= sizeof(c.ai_key) || !ascii(ai) || strchr(ai, ' ')) {
			return "Ключ Gemini не похож на настоящий, скопируй его целиком";
		}
		strlcpy(c.ai_key, ai, sizeof(c.ai_key));
	}
	const char *err = c.web ? apply_web(&c, wp) : NULL;

	err = err ? err : apply_own(&c, j);
	if (err) {
		return err;
	}
	return cfg_save(&c) == ESP_OK ? NULL : "Не сохранилось во flash";
}

static esp_err_t save_post(httpd_req_t *r)
{
	char b[1536];
	int len = 0;

	if (r->content_len == 0 || r->content_len >= sizeof(b)) {
		return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "bad size");
	}
	while (len < (int)r->content_len) {
		int n = httpd_req_recv(r, b + len, r->content_len - len);

		if (n <= 0) {
			return ESP_FAIL;
		}
		len += n;
	}
	b[len] = 0;

	cJSON *in = cJSON_Parse(b), *out = cJSON_CreateObject();
	const char *err = in ? apply(in) : "Страница прислала непонятные данные";

	cJSON_Delete(in);
	cJSON_AddStringToObject(out, "err", err ? err : "");
	esp_err_t e = send_json(r, out);

	if (!err) {
		xSemaphoreGive(s_saved);
	}
	return e;
}

/* Проверки «есть ли интернет» от iOS, Android и Windows ведём на страницу. */
static esp_err_t to_page(httpd_req_t *r, httpd_err_code_t code)
{
	httpd_resp_set_status(r, "302 Found");
	httpd_resp_set_hdr(r, "Location", "http://192.168.4.1/");
	httpd_resp_set_hdr(r, "Cache-Control", "no-store");
	return httpd_resp_sendstr(r, "ZephCore Updater");
}

void portal_run(const char *err, bool timed)
{
	wifi_init_config_t wc = WIFI_INIT_CONFIG_DEFAULT();
	httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
	httpd_handle_t srv = NULL;
	wifi_config_t ap = { .ap = { .ssid = PORTAL_SSID, .ssid_len = strlen(PORTAL_SSID),
				     .channel = 1, .max_connection = 4,
				     .authmode = WIFI_AUTH_WPA2_PSK } };
	static const httpd_uri_t uris[] = {
		{ .uri = "/", .method = HTTP_GET, .handler = page_get },
		{ .uri = "/info", .method = HTTP_GET, .handler = info_get },
		{ .uri = "/scan", .method = HTTP_GET, .handler = scan_get },
		{ .uri = "/save", .method = HTTP_POST, .handler = save_post },
	};

	strlcpy((char *)ap.ap.password, cfg()->ap_pass, sizeof(ap.ap.password));
	s_err = err;
	s_saved = xSemaphoreCreateBinary();
	ESP_ERROR_CHECK(esp_netif_init());
	ESP_ERROR_CHECK(esp_event_loop_create_default());
	esp_netif_create_default_wifi_ap();
	esp_netif_create_default_wifi_sta(); /* STA нужна только для поиска сетей */
	ESP_ERROR_CHECK(esp_wifi_init(&wc));
	ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
	ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
	ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
	ESP_ERROR_CHECK(esp_wifi_start());

	hc.stack_size = 8192;
	hc.lru_purge_enable = true;
	ESP_ERROR_CHECK(httpd_start(&srv, &hc));
	for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
		ESP_ERROR_CHECK(httpd_register_uri_handler(srv, &uris[i]));
	}
	httpd_register_err_handler(srv, HTTPD_404_NOT_FOUND, to_page);
	xTaskCreate(dns_task, "dns", 4096, NULL, 5, NULL);
	ESP_LOGI(TAG, "настройка: сеть %s, http://192.168.4.1 (%s)", PORTAL_SSID,
		 err[0] ? err : "ошибок нет");

	/* Открытая страница раз в минуту спрашивает /info: пока её заполняют, не закрываемся. */
	bool saved;

	s_seen = xTaskGetTickCount();
	do {
		saved = xSemaphoreTake(s_saved, pdMS_TO_TICKS(1000));
	} while (!saved && (!timed || xTaskGetTickCount() - s_seen < pdMS_TO_TICKS(TIMEOUT_MS)));
	if (saved) {
		/* Иначе перезагрузка свежей версии откатила бы её на прежнюю. */
		esp_ota_mark_app_valid_cancel_rollback();
		ESP_LOGI(TAG, "настройки сохранены");
	} else {
		ESP_LOGI(TAG, "никто не настроил, закрываюсь");
	}
	vTaskDelay(pdMS_TO_TICKS(1500)); /* дать странице получить ответ */
	esp_restart();
}
