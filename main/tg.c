#include "tg.h"
#include "dl.h"
#include "cfg.h"
#include "nodes.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"

static const char *TAG = "tg";
static int s_status;

static volatile bool s_online;

int tg_last_status(void) { return s_status; }
bool tg_online(void) { return s_online; }
void tg_set_online(bool on) { s_online = on; }

/* Русская буква приходит шестью байтами, и длинное сообщение с цитатой занимает десятки КБ.
 * Не поместится - не разберём и застрянем на нём навсегда. */
#define RESP_MAX (192 * 1024)

/* Зовут две задачи сразу (бот ждёт сообщений, веб шлёт отчёт), поэтому буфер свой у
 * каждого вызова. URL содержат токен: в лог их не пишем. */
cJSON *tg_call(const char *method, cJSON *body, int timeout_ms, cJSON **root)
{
	char *resp = heap_caps_malloc(RESP_MAX, MALLOC_CAP_SPIRAM);
	bool poll = strcmp(method, "getUpdates") == 0;
	char url[160];
	char *payload = cJSON_PrintUnformatted(body);
	cJSON *result = NULL;

	*root = NULL;
	if (poll) {
		s_status = 0;
	}
	cJSON_Delete(body);
	if (!payload || !resp) {
		free(payload);
		free(resp);
		return NULL;
	}
	snprintf(url, sizeof(url), "https://api.telegram.org/bot%s/%s", cfg()->token, method);
	esp_http_client_config_t cfg = {
		.url = url, .method = HTTP_METHOD_POST, .timeout_ms = timeout_ms,
		.crt_bundle_attach = esp_crt_bundle_attach, .buffer_size_tx = 1024,
	};
	esp_http_client_handle_t c = esp_http_client_init(&cfg);
	int len = strlen(payload);

	if (!c) {
		free(payload);
		free(resp);
		return NULL;
	}
	esp_http_client_set_header(c, "Content-Type", "application/json");
	if (esp_http_client_open(c, len) == ESP_OK &&
	    esp_http_client_write(c, payload, len) == len &&
	    esp_http_client_fetch_headers(c) >= 0) {
		if (poll) {
			s_status = esp_http_client_get_status_code(c);
		}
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
	free(resp);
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

	cJSON_AddNumberToObject(b, "chat_id", (double)cfg()->admin);
	cJSON *t = cJSON_AddStringToObject(b, "text", text);

	if (t) { /* с битым UTF-8 Telegram отвергнет всё сообщение */
		utf8_clean_text(t->valuestring);
	}
	/* Без карточки сайта под сообщением. */
	cJSON_AddBoolToObject(cJSON_AddObjectToObject(b, "link_preview_options"), "is_disabled", true);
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

bool tg_edit(int msg_id, const char *text, cJSON *kb)
{
	cJSON *b = message(text, kb), *root;

	cJSON_AddNumberToObject(b, "message_id", msg_id);
	bool ok = tg_call("editMessageText", b, 15000, &root) != NULL;

	cJSON_Delete(root);
	return ok;
}

const char *tg_download(const char *file_id, uint32_t size)
{
	char url[384];
	cJSON *b = cJSON_CreateObject(), *root;

	cJSON_AddStringToObject(b, "file_id", file_id);
	cJSON *r = tg_call("getFile", b, 15000, &root);
	const char *path = cJSON_GetStringValue(cJSON_GetObjectItem(r, "file_path"));

	if (!path) {
		cJSON_Delete(root);
		return "Telegram не отдал файл";
	}
	snprintf(url, sizeof(url), "https://api.telegram.org/file/bot%s/%s", cfg()->token, path);
	cJSON_Delete(root);
	return dl_to_store(url, size);
}
