#include "ai.h"
#include "board.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "cfg.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nodes.h"

static const char *TAG = "ai";

#define API      "https://generativelanguage.googleapis.com/v1beta/models/"
#define DOCS_URL "https://raw.githubusercontent.com/shadowroot2/ZephCore/master/"
#define RESP_MAX (128 * 1024)
#define PREV_AGE_US (30 * 60 * 1000000LL)   /* сколько помним прошлый вопрос */
#define ANSWER_MAX  3600 /* предел сообщения Telegram - 4096 знаков UTF-16, остаток под ссылки */
#define LINKS_MAX   3
#define VIEW_URL "https://github.com/shadowroot2/ZephCore/blob/master/"

/* Вторая модель выручает, когда первую сняли, перегрузили или кончился её лимит. */
static const char *const MODELS[] = { "gemini-3.5-flash-lite", "gemini-flash-latest" };

/* Модель сама открывает нужные файлы. Инструмент принимает до 20 ссылок в запросе. */
static const struct {
	const char *path, *about;
} DOCS[] = {
	{ "docs/cli/companion.md", "команды компаньона: пин-код, Bluetooth, экран, звук" },
	{ "docs/cli/repeater.md", "команды репитера" },
	{ "docs/cli/bridge.md", "команды моста" },
	{ "docs/CLI_commands.md", "все команды подробно, в том числе сервер комнат и наблюдатель" },
	{ "docs/features/functions.md", "функции прошивки" },
	{ "docs/features/ui.md", "экран, меню и кнопки" },
	{ "docs/features/hardware.md", "железо: питание, датчики, GPS" },
	{ "docs/FORWARDER.md", "пересылка пакетов" },
	{ "docs/MESHTIMESYNC.md", "синхронизация времени" },
	{ "docs/OFFGRID.md", "режим offgrid" },
	{ "docs/supported_boards.md", "поддерживаемые платы" },
	{ "README.md", "обзор прошивки, установка и сборка" },
};

#define NDOCS (sizeof(DOCS) / sizeof(DOCS[0]))

extern const char updater_readme[] asm("_binary_README_md_start");

static const char RULES[] =
	"Ты помощник по прошивке ZephCore (MeshCore на Zephyr, сборка ShadoW) и по обновлятору "
	"ZephCore Updater. Отвечай на языке вопроса, коротко и по делу, до 2500 знаков.\n"
	"Используй только документацию: README обновлятора ниже и файлы ZephCore по ссылкам из "
	"сообщения. На вопрос о ZephCore не отвечай по памяти: сначала открой файлы, "
	"подходящие по теме и роли. Роль не названа или ответа там нет - открой и другие, для "
	"команд это docs/CLI_commands.md. Термин может быть "
	"английским или другим словом, например пин-код - это pin или passkey. Если ответа нет ни в "
	"одном файле или файлы не открылись, так и скажи, ничего не додумывай. Команды и параметры приводи точно как в документации, без изменений.\n"
	"Указывай, для какой роли команда (репитер, компаньон, сервер комнат) и работает ли она "
	"удалённо, если это написано. Предупреждай, если команда стирает данные или может "
	"оставить узел без связи.\n"
#if CONFIG_ZU_BOARD_STICKS3
	"Этот обновлятор собран на M5Stack StickS3: вместо кнопки BOOT у него " BOARD_BTN
	", вместо светодиода экран, под прошивки 3 МБ.\n"
#endif
	"Ты не управляешь узлами и обновлятором и ничего не выполняешь, только объясняешь.\n"
	"Пиши простым текстом без Markdown, таблиц и HTML, каждую команду с новой строки.\n"
	"Последней строкой укажи: Источник: имя файла точно как в списке (или README обновлятора) и раздел. "
	"Если файлов несколько, перечисли до трёх в этой же строке. Ссылки не пиши, их добавят "
	"автоматически.\n";

static int64_t s_prev_at;
static char *s_prev_q, *s_prev_a;
static int s_opened; /* сколько файлов открыто для последнего ответа */

/* Дочитать ответ сервера в buf. Длина или -1, если он пришёл не целиком. */
static int read_all(esp_http_client_handle_t c, char *buf, int max)
{
	int len = 0;

	while (len < max) {
		int n = esp_http_client_read(c, buf + len, max - len);

		if (n < 0) {
			return -1;
		}
		if (n == 0) {
			break;
		}
		len += n;
	}
	buf[len] = 0;
	return esp_http_client_is_complete_data_received(c) ? len : -1;
}

static void add_turn(cJSON *list, const char *role, const char *text)
{
	cJSON *t = cJSON_CreateObject(), *p = cJSON_CreateObject();

	if (role) {
		cJSON_AddStringToObject(t, "role", role);
	}
	cJSON_AddStringToObject(p, "text", text);
	cJSON_AddItemToArray(cJSON_AddArrayToObject(t, "parts"), p);
	cJSON_AddItemToArray(list, t);
}

/* Вопрос вместе со списком ссылок: открываются только адреса из самого сообщения. */
static char *with_links(const char *question)
{
	const size_t max = strlen(question) + 4096;
	char *b = heap_caps_malloc(max, MALLOC_CAP_SPIRAM);

	if (!b) {
		return NULL;
	}
	size_t n = snprintf(b, max, "Вопрос: %s\n\nФайлы документации ZephCore:\n", question);

	for (size_t i = 0; i < NDOCS && n < max; i++) {
		n += snprintf(b + n, max - n, "%s (%s): " DOCS_URL "%s\n", DOCS[i].path, DOCS[i].about,
			      DOCS[i].path);
	}
	return b;
}

static char *build(const char *question)
{
	char *ask = with_links(question);

	if (!ask) {
		return NULL;
	}
	cJSON *j = cJSON_CreateObject(), *sys = cJSON_AddObjectToObject(j, "systemInstruction");
	cJSON *parts = cJSON_AddArrayToObject(sys, "parts"), *p;
	cJSON *list = cJSON_AddArrayToObject(j, "contents");

	p = cJSON_CreateObject();
	cJSON_AddStringToObject(p, "text", RULES);
	cJSON_AddItemToArray(parts, p);
	p = cJSON_CreateObject();
	cJSON_AddStringToObject(p, "text", "=== README обновлятора ===");
	cJSON_AddItemToArray(parts, p);
	p = cJSON_CreateObject();
	cJSON_AddItemToObject(p, "text", cJSON_CreateStringReference(updater_readme)); /* без копии */
	cJSON_AddItemToArray(parts, p);
	if (s_prev_q && s_prev_a && esp_timer_get_time() - s_prev_at < PREV_AGE_US) {
		add_turn(list, "user", s_prev_q);
		add_turn(list, "model", s_prev_a);
	}
	add_turn(list, "user", ask);
	free(ask);
	p = cJSON_CreateObject();
	cJSON_AddObjectToObject(p, "url_context");
	cJSON_AddItemToArray(cJSON_AddArrayToObject(j, "tools"), p);
	cJSON *gen = cJSON_AddObjectToObject(j, "generationConfig");

	/* По умолчанию эта модель почти не размышляет и в длинном тексте пропускает нужное. */
	cJSON_AddNumberToObject(gen, "maxOutputTokens", 8192);
	cJSON_AddStringToObject(cJSON_AddObjectToObject(gen, "thinkingConfig"), "thinkingLevel", "LOW");
	char *s = cJSON_PrintUnformatted(j);

	cJSON_Delete(j);
	return s;
}

/* Убрать разметку, которую Telegram покажет как мусор, и обрезать по целому знаку. */
static void plain(const char *in, char *out, size_t len)
{
	size_t n = 0;
	int units = 0;

	while (*in) {
		uint8_t b = (uint8_t)*in;
		size_t w = b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;

		if (*in == '`' || (in[0] == '*' && in[1] == '*')) {
			in += *in == '`' ? 1 : 2;
			continue;
		}
		if (n + w + 4 > len || units >= ANSWER_MAX) {
			strcpy(out + n, "…");
			return;
		}
		for (size_t i = 0; i < w && *in; i++) {
			out[n++] = *in++;
		}
		units += w == 4 ? 2 : 1;
	}
	while (n && (out[n - 1] == '\n' || out[n - 1] == ' ')) {
		n--;
	}
	out[n] = 0;
}

/* Файлы из последней строки «Источник» превратить в ссылки. Адрес модели не доверяем: выдумает. */
static void add_links(char *out, size_t len)
{
	const char *src = NULL;
	int links = 0;

	for (const char *p = out; (p = strstr(p, "Источник")); p++) {
		src = p;
	}
	const size_t end = strlen(out); /* в добавленных ссылках уже не ищем */

	for (size_t i = 0; src && i < NDOCS && links < LINKS_MAX; i++) {
		const char *slash = strrchr(DOCS[i].path, '/'), *base = slash ? slash + 1 : DOCS[i].path;
		const char *hit = strstr(src, base);

		if (hit && hit < out + end) {
			size_t n = strlen(out);

			snprintf(out + n, len - n, "\n🔗 " VIEW_URL "%s", DOCS[i].path);
			links++;
		}
	}
}

/* Сколько файлов модель действительно открыла. */
static int opened(cJSON *cand)
{
	cJSON *m = cJSON_GetObjectItem(cand, "urlContextMetadata"), *e;
	int ok = 0;

	cJSON_ArrayForEach(e, cJSON_GetObjectItem(m, "urlMetadata")) {
		const char *u = cJSON_GetStringValue(cJSON_GetObjectItem(e, "retrievedUrl"));
		const char *st = cJSON_GetStringValue(cJSON_GetObjectItem(e, "urlRetrievalStatus"));

		ESP_LOGI(TAG, "%s: %s", u ? u : "?", st ? st : "?");
		ok += st && strcmp(st, "URL_RETRIEVAL_STATUS_SUCCESS") == 0;
	}
	return ok;
}

/* Разобрать ответ модели. */
static const char *take_answer(cJSON *j, char *out, size_t len)
{
	cJSON *cand = cJSON_GetArrayItem(cJSON_GetObjectItem(j, "candidates"), 0), *p;
	size_t n = 0;
	char *raw = heap_caps_calloc(1, len, MALLOC_CAP_SPIRAM);

	if (!raw) {
		return "Не хватило памяти";
	}
	cJSON_ArrayForEach(p, cJSON_GetObjectItem(cJSON_GetObjectItem(cand, "content"), "parts")) {
		const char *t = cJSON_GetStringValue(cJSON_GetObjectItem(p, "text"));

		if (t && !cJSON_IsTrue(cJSON_GetObjectItem(p, "thought")) && n < len) {
			n += strlcpy(raw + n, t, len - n);
		}
	}
	s_opened = opened(cand);
	utf8_clean_text(raw);
	plain(raw, out, len);
	free(raw);
	return out[0] ? NULL : "Модель не дала ответа, переформулируй вопрос";
}

/* Один запрос. *next: есть смысл спросить другую модель. */
static const char *request(const char *model, const char *body, char *out, size_t len, bool *next)
{
	char url[160];
	const char *err = NULL;
	const int size = strlen(body);

	*next = false;
	snprintf(url, sizeof(url), API "%s:generateContent", model);
	esp_http_client_config_t hc = {
		.url = url, .method = HTTP_METHOD_POST, .timeout_ms = 90000, /* модель ещё ходит по ссылкам */
		.crt_bundle_attach = esp_crt_bundle_attach, .buffer_size = 4096,
	};
	char *resp = heap_caps_malloc(RESP_MAX, MALLOC_CAP_SPIRAM);
	esp_http_client_handle_t c = resp ? esp_http_client_init(&hc) : NULL;

	if (!c) {
		free(resp);
		return "Не хватило памяти";
	}
	esp_http_client_set_header(c, "Content-Type", "application/json");
	esp_http_client_set_header(c, "x-goog-api-key", cfg()->ai_key); /* не в URL: тот бывает в логах */
	const bool open = esp_http_client_open(c, size) == ESP_OK;
	bool sent = open;

	for (int off = 0; sent && off < size;) {
		int n = esp_http_client_write(c, body + off, size - off > 4096 ? 4096 : size - off);

		sent = n > 0;
		off += n;
	}
	if (!sent || esp_http_client_fetch_headers(c) < 0 || read_all(c, resp, RESP_MAX - 1) < 0) {
		int tls = 0, flags = 0;

		esp_http_client_get_and_clear_last_tls_error(c, &tls, &flags);
		ESP_LOGE(TAG, "%s: связь, TLS -0x%x, сертификат 0x%x, errno %d", model, -tls, flags,
			 esp_http_client_get_errno(c));
		err = !open ? "Не удалось подключиться к Gemini, попробуй ещё раз"
		      : !sent ? "Связь оборвалась, пока я отправлял вопрос в Gemini. Попробуй ещё раз"
			      : "Gemini не ответил вовремя, попробуй ещё раз";
	} else {
		int st = esp_http_client_get_status_code(c);
		cJSON *j = cJSON_Parse(resp);
		const char *msg = cJSON_GetStringValue(
			cJSON_GetObjectItem(cJSON_GetObjectItem(j, "error"), "message"));

		ESP_LOGI(TAG, "%s: HTTP %d %s", model, st, msg ? msg : "");
		if (st == 200) {
			err = take_answer(j, out, len);
		} else if (st == 401 || strstr(resp, "API_KEY_INVALID")) {
			err = "Google не принял ключ Gemini. Проверь его и впиши заново: /setup";
		} else if (msg && strstr(msg, "location")) {
			err = "Gemini не работает в стране, где стоит плата";
		} else if (st == 403) {
			err = "Google закрыл доступ для этого ключа. Посмотри его в Google AI Studio";
		} else if (st == 429) {
			err = "Бесплатный лимит Gemini исчерпан. Подожди минуту, а если не поможет - до завтра";
			*next = true;
		} else if (st == 404) {
			err = "Модель Gemini больше не доступна. Обнови обновлятор: /update";
			*next = true;
		} else if (st >= 500) {
			err = "Gemini перегружен, попробуй позже";
			*next = true;
		} else {
			err = "Gemini не принял запрос";
		}
		cJSON_Delete(j);
	}
	esp_http_client_cleanup(c);
	free(resp);
	return err;
}

static char *keep(char *old, const char *s)
{
	char *p = heap_caps_malloc(strlen(s) + 1, MALLOC_CAP_SPIRAM);

	free(old);
	return p ? strcpy(p, s) : NULL;
}

const char *ai_ask(const char *question, char *out, size_t len)
{
	const char *err = NULL;
	bool next = true;
	char *body = build(question);

	if (!body) {
		return "Не хватило памяти";
	}
	for (size_t i = 0; next && i < sizeof(MODELS) / sizeof(MODELS[0]); i++) {
		const char *e = request(MODELS[i], body, out, len, &next);

		/* Причину показываем от первой модели, она основная. */
		err = i == 0 || !e ? e : err;
	}
	free(body);
	if (!err) {
		s_prev_q = keep(s_prev_q, question);
		s_prev_a = keep(s_prev_a, out);
		s_prev_at = esp_timer_get_time();
		add_links(out, len);
		if (!s_opened && !strstr(out, "README обновлятора")) {
			strlcat(out, "\n\n⚠️ Модель не открыла документацию, ответ может быть неточным.", len);
		}
	}
	return err;
}
