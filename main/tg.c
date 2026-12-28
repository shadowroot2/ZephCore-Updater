#include "tg.h"
#include "dl.h"
#include "cfg.h"
#include "net.h"
#include "nodes.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "lwip/sockets.h"

static const char *TAG = "tg";
static int s_status;

static volatile bool s_online;

int tg_last_status(void) { return s_status; }
bool tg_online(void) { return s_online; }
void tg_set_online(bool on) { s_online = on; }

/* Русская буква приходит шестью байтами, и длинное сообщение с цитатой занимает десятки КБ.
 * Не поместится - не разберём и застрянем на нём навсегда. */
#define RESP_MAX (192 * 1024)

/* Соединения держим открытыми: новое с шифрованием занимает около секунды, а запросов на одно
 * нажатие кнопки несколько. Задач тоже несколько, поэтому каждая берёт свободное. */
#define CONNS   2 /* бот и отчёты; остальным, если оба заняты, откроем разовое */
#define IDLE_US (50 * 1000000LL) /* дольше без дела - роутер или Telegram могли его забыть */

typedef struct {
	esp_http_client_handle_t c;
	bool busy, live; /* live: прошлый запрос прошёл, соединение осталось открытым */
	bool got;        /* на текущий запрос начал приходить ответ */
	int64_t used;
	uint32_t epoch;
	char *buf;
	int len;
} conn_t;

static conn_t s_conn[CONNS];
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static esp_err_t on_http(esp_http_client_event_t *e)
{
	conn_t *k = e->user_data;
	int on = 1;

	switch (e->event_id) {
	case HTTP_EVENT_ON_CONNECTED: /* заголовок и тело уходят порознь: не ждать между ними */
		setsockopt(esp_http_client_get_socket(e->client), IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
		break;
	case HTTP_EVENT_ON_HEADER:
		k->got = true;
		break;
	case HTTP_EVENT_ON_DATA: {
		const int n = e->data_len < RESP_MAX - 1 - k->len ? e->data_len : RESP_MAX - 1 - k->len;

		memcpy(k->buf + k->len, e->data, n);
		k->len += n;
		break;
	}
	default:
		break;
	}
	return ESP_OK;
}

/* Свободное соединение, лучше открытое и самое свежее. NULL - все заняты. */
static conn_t *conn_take(void)
{
	conn_t *best = NULL;

	taskENTER_CRITICAL(&s_mux);
	for (int i = 0; i < CONNS; i++) {
		conn_t *k = &s_conn[i];

		if (!k->busy && (!best || k->live > best->live || (k->live == best->live && k->used > best->used))) {
			best = k;
		}
	}
	if (best) {
		best->busy = true;
	}
	taskEXIT_CRITICAL(&s_mux);
	return best;
}

static void conn_drop(conn_t *k)
{
	if (k->c) {
		esp_http_client_cleanup(k->c);
	}
	k->c = NULL;
	k->live = false;
}

/* Можно ли слать в прежнее соединение. Пока мы молчим, в нём пусто: есть что прочитать - его закрыли. */
static bool conn_ok(const conn_t *k)
{
	char b;

	if (!k->live || k->epoch != net_epoch() || esp_timer_get_time() - k->used > IDLE_US) {
		return false;
	}
	return recv(esp_http_client_get_socket(k->c), &b, 1, MSG_PEEK | MSG_DONTWAIT) < 0 &&
	       (errno == EAGAIN || errno == EWOULDBLOCK);
}

static esp_err_t conn_send(conn_t *k, const char *url, const char *payload, int timeout_ms)
{
	if (!k->c) {
		esp_http_client_config_t cfg = {
			.url = url, .method = HTTP_METHOD_POST, .timeout_ms = timeout_ms,
			.crt_bundle_attach = esp_crt_bundle_attach, .buffer_size = 1024, .buffer_size_tx = 1024,
			.event_handler = on_http, .user_data = k,
		};

		k->c = esp_http_client_init(&cfg);
		if (!k->c) {
			return ESP_ERR_NO_MEM;
		}
		esp_http_client_set_header(k->c, "Content-Type", "application/json");
	}
	k->got = false;
	k->len = 0;
	k->epoch = net_epoch();
	esp_err_t err = esp_http_client_set_url(k->c, url);

	if (err == ESP_OK) {
		esp_http_client_set_timeout_ms(k->c, timeout_ms);
		esp_http_client_set_post_field(k->c, payload, strlen(payload));
		err = esp_http_client_perform(k->c);
	}
	return err;
}

/* URL содержат токен: в лог их не пишем. */
cJSON *tg_call(const char *method, cJSON *body, int timeout_ms, cJSON **root)
{
	const bool poll = strcmp(method, "getUpdates") == 0;
	char url[160];
	char *resp = heap_caps_malloc(RESP_MAX, MALLOC_CAP_SPIRAM);
	char *payload = cJSON_PrintUnformatted(body);
	cJSON *result = NULL;
	conn_t once = { 0 }; /* все заняты - разовое */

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

	conn_t *k = conn_take();

	k = k ? k : &once;
	k->buf = resp;
	const bool reused = conn_ok(k);

	if (!reused) {
		conn_drop(k);
	}
	esp_err_t err = conn_send(k, url, payload, timeout_ms);

	/* Прежнее соединение закрыли у нас под рукой, и ответа не было: повторяем в новом. После
	 * таймаута не повторяем: запрос мог дойти, и сообщение пришло бы дважды. */
	if (err != ESP_OK && reused && !k->got && err != ESP_ERR_HTTP_EAGAIN) {
		conn_drop(k);
		err = conn_send(k, url, payload, timeout_ms);
	}
	const int status = k->got ? esp_http_client_get_status_code(k->c) : 0;

	if (poll) {
		s_status = status;
	}
	if (err == ESP_OK) {
		resp[k->len] = 0;
		*root = cJSON_Parse(resp);
		if (cJSON_IsTrue(cJSON_GetObjectItem(*root, "ok"))) {
			result = cJSON_GetObjectItem(*root, "result");
		} else {
			const char *d = cJSON_GetStringValue(
				cJSON_GetObjectItem(*root, "description"));

			ESP_LOGW(TAG, "%s: HTTP %d %s", method, status, d ? d : "");
		}
	} else {
		ESP_LOGW(TAG, "%s: нет связи, HTTP %d", method, status);
	}
	k->live = err == ESP_OK && k != &once && esp_http_client_is_persistent_connection(k->c);
	if (!k->live) {
		conn_drop(k);
	}
	k->buf = NULL;
	k->used = esp_timer_get_time();
	taskENTER_CRITICAL(&s_mux);
	k->busy = false;
	taskEXIT_CRITICAL(&s_mux);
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

const char *tg_download(const char *file_id, uint32_t size, const char *name)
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
	return dl_to_intake(url, size, name);
}
