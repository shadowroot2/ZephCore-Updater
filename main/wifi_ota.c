#include "wifi_ota.h"
#include "fw_store.h"
#include "net.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_http_client.h"
#include "esp_log.h"

#define BASE "http://192.168.100.1"
static const char *TAG = "wifi_ota";

static const char *check_identity(char *node, size_t node_len)
{
	char body[192];
	const char *err = "Узел не ответил на /identity";
	esp_http_client_config_t cfg = { .url = BASE "/identity", .timeout_ms = 10000 };
	esp_http_client_handle_t c = esp_http_client_init(&cfg);

	if (!c) {
		return "Не хватило памяти";
	}
	if (esp_http_client_open(c, 0) == ESP_OK) {
		esp_http_client_fetch_headers(c);
		int n = esp_http_client_read_response(c, body, sizeof(body) - 1);

		body[n > 0 ? n : 0] = 0;

		cJSON *j = cJSON_Parse(body);
		const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(j, "name"));
		const char *board = cJSON_GetStringValue(cJSON_GetObjectItem(j, "board"));

		if (name && board) {
			snprintf(node, node_len, "%s (%s)", name, board);
			/* Без отката ошибиться платой нельзя: только точное совпадение. */
			err = fw_match_identity(fw_store_get(), board) == BOARD_MATCH
				      ? NULL
				      : "Прошивка от другой платы, не заливаю";
		}
		cJSON_Delete(j);
	}
	esp_http_client_cleanup(c);
	return err;
}

static const char *upload(void)
{
	static char buf[4096];
	uint32_t size = fw_store_get()->img_size;
	const char *err = NULL;
	esp_http_client_config_t cfg = {
		.url = BASE "/upload", .method = HTTP_METHOD_POST, .timeout_ms = 60000,
	};
	esp_http_client_handle_t c = esp_http_client_init(&cfg);

	if (!c) {
		return "Не хватило памяти";
	}
	esp_http_client_set_header(c, "Content-Type", "application/octet-stream");
	if (esp_http_client_open(c, size) != ESP_OK) {
		err = "Не открылось соединение для заливки";
	}
	for (uint32_t off = 0; !err && off < size;) {
		uint32_t n = size - off > sizeof(buf) ? sizeof(buf) : size - off;

		if (fw_store_read(off, buf, n) != ESP_OK) {
			err = "Ошибка чтения своей flash";
			break;
		}
		for (uint32_t sent = 0; sent < n;) {
			int w = esp_http_client_write(c, buf + sent, n - sent);

			if (w <= 0) {
				err = "Соединение оборвалось во время заливки";
				break;
			}
			sent += w;
		}
		off += n;
	}
	if (!err) {
		esp_http_client_fetch_headers(c);
		int st = esp_http_client_get_status_code(c);

		ESP_LOGI(TAG, "ответ узла: %d", st);
		if (st != 200) {
			err = "Узел не подтвердил запись образа";
		}
	}
	esp_http_client_cleanup(c);
	return err;
}

const char *wifi_ota_flash(const uint8_t bssid[6], char *node, size_t node_len)
{
	const char *err;

	node[0] = 0;
	if (!net_join_ota(bssid)) {
		err = "Не смог подключиться к " OTA_SSID;
	} else {
		err = check_identity(node, node_len);
		if (!err) {
			err = upload();
		}
	}
	net_go_home();
	return err;
}
