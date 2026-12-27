#include "net.h"
#include "cfg.h"

#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

static const char *TAG = "net";
static EventGroupHandle_t s_ev;
#define EV_IP   BIT0
#define EV_DOWN BIT1
static volatile bool s_reconnect;
static volatile int s_reason;

static volatile bool s_was_up;
static volatile bool s_local;
static volatile bool s_node;

bool net_was_up(void) { return s_was_up; }
bool net_on_node(void) { return s_node; }
bool net_connected(void) { return s_ev && (xEventGroupGetBits(s_ev) & EV_IP); }
int net_last_reason(void) { return s_reason; }

static volatile uint32_t s_epoch;

uint32_t net_epoch(void) { return s_epoch; }

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
	if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
		xEventGroupClearBits(s_ev, EV_DOWN);
		xEventGroupSetBits(s_ev, EV_IP);
		s_was_up = true;
	} else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
		wifi_event_sta_disconnected_t *d = data;

		s_reason = d->reason;
		s_epoch = s_epoch + 1;
		ESP_LOGW(TAG, "отключились, причина %d", d->reason);
		xEventGroupClearBits(s_ev, EV_IP);
		xEventGroupSetBits(s_ev, EV_DOWN);
		if (s_reconnect) {
			esp_wifi_connect();
		}
	}
}

static void connect_to(const char *ssid, const char *pass, const uint8_t *bssid)
{
	wifi_config_t c = { 0 };

	/* Сначала гасим автоподключение, чтобы обработчик не вернул старую сеть. */
	s_reconnect = false;
	xEventGroupClearBits(s_ev, EV_DOWN);
	if (esp_wifi_disconnect() == ESP_OK && (xEventGroupGetBits(s_ev) & EV_IP)) {
		xEventGroupWaitBits(s_ev, EV_DOWN, pdFALSE, pdFALSE, pdMS_TO_TICKS(3000));
	}
	xEventGroupClearBits(s_ev, EV_IP | EV_DOWN);

	/* SSID в 32 байта занимает поле целиком, без нуля в конце. */
	memcpy(c.sta.ssid, ssid, strnlen(ssid, sizeof(c.sta.ssid)));
	/* Точек с одним именем бывает несколько: берём самую сильную, а не первую. */
	c.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
	c.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
	strlcpy((char *)c.sta.password, pass, sizeof(c.sta.password));
	c.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
	if (bssid) {
		c.sta.bssid_set = true;
		memcpy(c.sta.bssid, bssid, 6);
	}
	ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_config(WIFI_IF_STA, &c));
	s_reconnect = true;
	esp_wifi_connect();
}

/* Домашней сети может не быть: плату настроили для работы без роутера. */
static void connect_home(void)
{
	if (cfg()->ssid[0]) {
		connect_to(cfg()->ssid, cfg()->pass, NULL);
	}
}

esp_err_t net_init(void)
{
	wifi_init_config_t wc = WIFI_INIT_CONFIG_DEFAULT();

	s_ev = xEventGroupCreate();
	ESP_ERROR_CHECK(esp_netif_init());
	ESP_ERROR_CHECK(esp_event_loop_create_default());
	esp_netif_create_default_wifi_sta();
	ESP_ERROR_CHECK(esp_wifi_init(&wc));
	ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
	ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
	ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));
	ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
	ESP_ERROR_CHECK(esp_wifi_start());
	connect_home();
	return ESP_OK;
}

bool net_wait(uint32_t ms)
{
	return xEventGroupWaitBits(s_ev, EV_IP, pdFALSE, pdFALSE, pdMS_TO_TICKS(ms)) & EV_IP;
}

/* Перестать искать сеть: в автономном режиме поиск сбивал бы свою точку с канала. */
static void sta_off(void)
{
	s_reconnect = false;
	xEventGroupClearBits(s_ev, EV_DOWN);
	if (esp_wifi_disconnect() == ESP_OK && (xEventGroupGetBits(s_ev) & EV_IP)) {
		xEventGroupWaitBits(s_ev, EV_DOWN, pdFALSE, pdFALSE, pdMS_TO_TICKS(3000));
	}
	xEventGroupClearBits(s_ev, EV_IP | EV_DOWN);
}

int net_scan_ota(net_ap_t *out, int max)
{
	wifi_scan_config_t sc = { .ssid = (uint8_t *)OTA_SSID };
	wifi_ap_record_t rec[8];
	uint16_t n = 8;
	/* Пока плата подключается к роутеру, поиск запрещён: подключение ставим на паузу. */
	const bool paused = !s_local && !net_wait(0);
	esp_err_t err = ESP_FAIL;

	if (paused) {
		sta_off();
	}
	for (int k = 0; k < 5 && err != ESP_OK; k++) {
		if (k) {
			vTaskDelay(pdMS_TO_TICKS(200));
		}
		err = esp_wifi_scan_start(&sc, true);
	}
	if (err != ESP_OK || esp_wifi_scan_get_ap_records(&n, rec) != ESP_OK) {
		ESP_LOGW(TAG, "поиск точек узлов: %s", esp_err_to_name(err));
		n = 0;
	}
	if (paused) {
		connect_home();
	}
	n = n > max ? max : n;
	for (int i = 0; i < n; i++) {
		memcpy(out[i].bssid, rec[i].bssid, 6);
		out[i].rssi = rec[i].rssi;
	}
	return n;
}

bool net_join_ota(const uint8_t bssid[6])
{
	s_node = true;
	connect_to(OTA_SSID, "", bssid);
	return net_wait(30000);
}

bool net_local(void) { return s_local; }

int net_local_clients(void)
{
	wifi_sta_list_t l = { 0 };

	return s_local && esp_wifi_ap_get_sta_list(&l) == ESP_OK ? l.num : 0;
}

bool net_local_start(void)
{
	static esp_netif_t *netif;
	wifi_config_t ap = { .ap = { .ssid = LOCAL_SSID, .ssid_len = strlen(LOCAL_SSID),
				     .channel = 1, .max_connection = 4,
				     .authmode = WIFI_AUTH_WPA2_PSK } };

	if (!netif) {
		netif = esp_netif_create_default_wifi_ap();
	}
	strlcpy((char *)ap.ap.password, cfg()->ap_pass, sizeof(ap.ap.password));
	sta_off();
	if (esp_wifi_set_mode(WIFI_MODE_APSTA) != ESP_OK ||
	    esp_wifi_set_config(WIFI_IF_AP, &ap) != ESP_OK) {
		esp_wifi_set_mode(WIFI_MODE_STA); /* не оставляем точку без пароля */
		connect_home();
		return false;
	}
	s_local = true;
	ESP_LOGI(TAG, "роутера нет, своя сеть " LOCAL_SSID ", http://192.168.4.1");
	return true;
}

bool net_local_try_home(uint32_t ms)
{
	if (!cfg()->ssid[0]) {
		return false;
	}
	connect_home();
	if (!net_wait(ms)) {
		sta_off();
		return false;
	}
	s_local = false;
	esp_wifi_set_mode(WIFI_MODE_STA);
	ESP_LOGI(TAG, "роутер нашёлся, своя сеть закрыта");
	return true;
}

void net_go_home(void)
{
	s_node = false;
	if (s_local) {
		sta_off();
		return;
	}
	connect_home();
}
