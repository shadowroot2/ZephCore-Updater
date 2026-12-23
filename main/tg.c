#include "tg.h"
#include "fw_store.h"
#include "secrets.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"

static const char *TAG = "tg";
#define RESP_MAX (64 * 1024)

/* URL содержат токен: в лог их не пишем. */
cJSON *tg_call(const char *method, cJSON *body, int timeout_ms, cJSON **root)
{
	static char *resp;
	char url[160];
	char *payload = cJSON_PrintUnformatted(body);
	cJSON *result = NULL;

	*root = NULL;
	cJSON_Delete(body);
	if (!resp) {
		resp = heap_caps_malloc(RESP_MAX, MALLOC_CAP_SPIRAM);
	}
	if (!payload || !resp) {
		free(payload);
		return NULL;
	}
	snprintf(url, sizeof(url), "https://api.telegram.org/bot%s/%s", BOT_TOKEN, method);
	esp_http_client_config_t cfg = {
		.url = url, .method = HTTP_METHOD_POST, .timeout_ms = timeout_ms,
		.crt_bundle_attach = esp_crt_bundle_attach, .buffer_size_tx = 1024,
	};
	esp_http_client_handle_t c = esp_http_client_init(&cfg);
	int len = strlen(payload);

	esp_http_client_set_header(c, "Content-Type", "application/json");
	if (esp_http_client_open(c, len) == ESP_OK &&
	    esp_http_client_write(c, payload, len) == len &&
	    esp_http_client_fetch_headers(c) >= 0) {
		int n = esp_http_client_read_response(c, resp, RESP_MAX - 1);

		resp[n > 0 ? n : 0] = 0;
		*root = cJSON_Parse(resp);
		if (cJSON_IsTrue(cJSON_GetObjectItem(*root, "ok"))) {
			result = cJSON_GetObjectItem(*root, "result");
		} else {
			const char *d = cJSON_GetStringValue(
				cJSON_GetObjectItem(*root, "description"));

			ESP_LOGW(TAG, "%s: HTTP %d %s", method,
				 esp_http_client_get_status_code(c), d ? d : "");
		}
	} else {
		ESP_LOGW(TAG, "%s: нет связи", method);
	}
	esp_http_client_cleanup(c);
	free(payload);
	if (!result) {
		cJSON_Delete(*root);
		*root = NULL;
	}
	return result;
}

static cJSON *message(const char *text, cJSON *kb)
{
	cJSON *b = cJSON_CreateObject();

	cJSON_AddNumberToObject(b, "chat_id", (double)ADMIN_ID);
	cJSON_AddStringToObject(b, "text", text);
	if (kb) {
		cJSON_AddItemToObject(cJSON_AddObjectToObject(b, "reply_markup"),
				      "inline_keyboard", kb);
	}
	return b;
}

int tg_send(const char *text, cJSON *kb)
{
	cJSON *root;
	cJSON *r = tg_call("sendMessage", message(text, kb), 15000, &root);
	cJSON *id = cJSON_GetObjectItem(r, "message_id");
	int msg = cJSON_IsNumber(id) ? id->valueint : 0;

	cJSON_Delete(root);
	return msg;
}

void tg_edit(int msg_id, const char *text, cJSON *kb)
{
	cJSON *b = message(text, kb), *root;

	cJSON_AddNumberToObject(b, "message_id", msg_id);
	tg_call("editMessageText", b, 15000, &root);
	cJSON_Delete(root);
}

const char *tg_download(const char *file_id, uint32_t size)
{
	static char buf[4096];
	char url[384];
	cJSON *b = cJSON_CreateObject(), *root;
	const char *err = NULL;

	cJSON_AddStringToObject(b, "file_id", file_id);
	cJSON *r = tg_call("getFile", b, 15000, &root);
	const char *path = cJSON_GetStringValue(cJSON_GetObjectItem(r, "file_path"));

	if (!path) {
		cJSON_Delete(root);
		return "Telegram не отдал файл";
	}
	snprintf(url, sizeof(url), "https://api.telegram.org/file/bot%s/%s", BOT_TOKEN, path);
	cJSON_Delete(root);
	if (fw_store_begin(size) != ESP_OK) {
		return "Файл не помещается";
	}

	esp_http_client_config_t cfg = {
		.url = url, .timeout_ms = 20000, .crt_bundle_attach = esp_crt_bundle_attach,
		.buffer_size_tx = 1024,
	};
	esp_http_client_handle_t c = esp_http_client_init(&cfg);

	if (esp_http_client_open(c, 0) != ESP_OK || esp_http_client_fetch_headers(c) < 0 ||
	    esp_http_client_get_status_code(c) != 200) {
		err = "Не скачался файл";
	}
	while (!err) {
		int n = esp_http_client_read(c, buf, sizeof(buf));

		if (n == 0) {
			break; /* недокачку поймает fw_store_finish() */
		}
		if (n < 0) {
			err = "Связь оборвалась при скачивании";
		} else if (fw_store_write(buf, n) != ESP_OK) {
			err = "Ошибка записи во flash";
		}
	}
	esp_http_client_cleanup(c);
	return err;
}
