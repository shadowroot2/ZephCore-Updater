#include "release.h"
#include "fw_pkg.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "nodes.h"
#include "nvs.h"

#define API_URL  "https://api.github.com/repos/shadowroot2/ZephCore/releases/latest"
#define SELF_URL "https://api.github.com/repos/shadowroot2/ZephCore-Updater/releases/latest"
#define RESP_MAX (512 * 1024) /* ответ на 39 файлов - 80 КБ */
#define MAX_FILES 40

static const char *TAG = "release";
static rel_file_t *s_files;
static int s_n;
static char s_title[96], s_tag[64];

int release_count(void) { return s_n; }
const rel_file_t *release_file(int i) { return &s_files[i]; }
const char *release_title(void) { return s_title; }

/* "2026-12-22T10:00:00Z" -> секунды. Часовой пояс на плате не задан, mktime() считает в UTC. */
static uint32_t parse_time(const char *s)
{
	struct tm t = { 0 };

	if (!s || sscanf(s, "%d-%d-%dT%d:%d:%d", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min,
			 &t.tm_sec) != 6) {
		return 0;
	}
	t.tm_year -= 1900;
	t.tm_mon--;
	const time_t r = mktime(&t);

	return r > 0 ? (uint32_t)r : 0;
}

static void collect(cJSON *assets, bool repeaters)
{
	cJSON *a;

	cJSON_ArrayForEach(a, assets) {
		const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(a, "name"));
		const char *url = cJSON_GetStringValue(cJSON_GetObjectItem(a, "browser_download_url"));
		cJSON *size = cJSON_GetObjectItem(a, "size");
		rel_file_t *f = &s_files[s_n];

		if (!name || !url || !cJSON_IsNumber(size) || !fw_name_supported(name) ||
		    (strstr(name, "-repeater") != NULL) != repeaters || s_n >= MAX_FILES ||
		    strlen(name) >= sizeof(f->name) || strlen(url) >= sizeof(f->url)) {
			continue;
		}
		strcpy(f->name, name);
		strcpy(f->url, url);
		f->size = (uint32_t)size->valuedouble;
		f->time = parse_time(cJSON_GetStringValue(cJSON_GetObjectItem(a, "updated_at")));
		s_n++;
	}
}

/* Ответ GitHub о релизе; *out освободить cJSON_Delete(). NULL при успехе. */
static const char *get_release(const char *url, cJSON **out)
{
	const char *err = NULL;
	esp_http_client_config_t cfg = {
		.url = url, .timeout_ms = 20000, .crt_bundle_attach = esp_crt_bundle_attach,
		.buffer_size = 4096, .user_agent = "zephcore-updater",
	};
	char *resp = heap_caps_malloc(RESP_MAX, MALLOC_CAP_SPIRAM);

	*out = NULL;
	if (!resp) {
		return "Не хватило памяти";
	}
	esp_http_client_handle_t c = esp_http_client_init(&cfg);

	if (!c) {
		heap_caps_free(resp);
		return "Не хватило памяти";
	}
	esp_http_client_set_header(c, "Accept", "application/vnd.github+json");
	if (esp_http_client_open(c, 0) != ESP_OK || esp_http_client_fetch_headers(c) < 0) {
		err = "Нет связи с GitHub";
	} else {
		int st = esp_http_client_get_status_code(c);
		int n = esp_http_client_read_response(c, resp, RESP_MAX - 1);

		resp[n > 0 ? n : 0] = 0;
		if (st == 403 || st == 429) {
			err = "GitHub просит подождать: слишком много запросов за час";
		} else if (st == 404) {
			err = "Релизов пока нет";
		} else if (st != 200) {
			err = "GitHub не отдал релиз";
		} else if (!(*out = cJSON_Parse(resp))) {
			err = "Не разобрал ответ GitHub";
		}
	}
	esp_http_client_cleanup(c);
	heap_caps_free(resp);
	return err;
}

/* Заменить список файлами из ответа GitHub. */
static const char *take(cJSON *j)
{
	const char *t = cJSON_GetStringValue(cJSON_GetObjectItem(j, "name"));
	const char *tag = cJSON_GetStringValue(cJSON_GetObjectItem(j, "tag_name"));
	cJSON *assets = cJSON_GetObjectItem(j, "assets");

	s_n = 0;
	snprintf(s_tag, sizeof(s_tag), "%s", tag ? tag : "");
	snprintf(s_title, sizeof(s_title), "%s", t && t[0] ? t : tag ? tag : "Последний релиз");
	utf8_clean(s_title);
	collect(assets, true); /* репитеры первыми */
	collect(assets, false);
	return s_n ? NULL : "В релизе нет подходящих прошивок";
}

static bool alloc(void)
{
	if (!s_files) {
		s_files = heap_caps_calloc(MAX_FILES, sizeof(*s_files), MALLOC_CAP_SPIRAM);
	}
	return s_files != NULL;
}

const char *release_fetch(void)
{
	cJSON *j;

	s_n = 0;
	if (!alloc()) {
		return "Не хватило памяти";
	}
	const char *err = get_release(API_URL, &j);

	if (!err) {
		err = take(j);
	}
	cJSON_Delete(j);
	ESP_LOGI(TAG, "%s: файлов %d%s%s", s_title, s_n, err ? ", " : "", err ? err : "");
	return err;
}

/* Метка релиза, о котором уже сказали, переживает перезагрузку. */
static bool told_get(char *out, size_t len)
{
	nvs_handle_t h;
	bool ok = false;

	if (nvs_open("release", NVS_READONLY, &h) == ESP_OK) {
		ok = nvs_get_str(h, "told", out, &len) == ESP_OK;
		nvs_close(h);
	}
	return ok;
}

void release_told(void)
{
	nvs_handle_t h;

	if (nvs_open("release", NVS_READWRITE, &h) == ESP_OK) {
		nvs_set_str(h, "told", s_tag);
		nvs_commit(h);
		nvs_close(h);
	}
}

const char *release_watch(bool *fresh)
{
	char told[sizeof(s_tag)];
	cJSON *j;

	*fresh = false;
	if (!alloc()) {
		return "Не хватило памяти";
	}
	const char *err = get_release(API_URL, &j);

	if (!err) {
		const char *tag = cJSON_GetStringValue(cJSON_GetObjectItem(j, "tag_name"));

		if (!tag || !s_n || strcmp(tag, s_tag) != 0) {
			err = take(j);
			core_touch(); /* номера файлов сменились: старые кнопки выбрали бы не то */
		}
	}
	cJSON_Delete(j);
	if (err) {
		return err;
	}
	if (!told_get(told, sizeof(told))) {
		release_told(); /* первая проверка: релиз для этой платы не новость */
	} else {
		*fresh = strcmp(told, s_tag) != 0;
	}
	ESP_LOGI(TAG, "%s: %s", s_tag, *fresh ? "новый" : "уже известен");
	return NULL;
}

static rel_file_t s_self;
static char s_self_ver[16];
static bool s_self_checked;

bool self_checked(void) { return s_self_checked; }
const char *self_new(void) { return s_self_ver; }
const rel_file_t *self_file(void) { return &s_self; }

const char *self_check(void)
{
	cJSON *j, *a;
	const char *err = get_release(SELF_URL, &j), *cur = esp_app_get_description()->version;

	if (!err) {
		s_self_checked = true;
		s_self_ver[0] = 0;
	}
	cJSON_ArrayForEach(a, cJSON_GetObjectItem(j, "assets")) {
		const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(a, "name"));
		const char *url = cJSON_GetStringValue(cJSON_GetObjectItem(a, "browser_download_url"));
		cJSON *size = cJSON_GetObjectItem(a, "size");
		char ver[16];

		if (name && url && cJSON_IsNumber(size) && strlen(url) < sizeof(s_self.url) &&
		    fw_self_version(name, ver, sizeof(ver)) &&
		    fw_ver_newer(ver, s_self_ver[0] ? s_self_ver : cur)) {
			strcpy(s_self_ver, ver);
			strlcpy(s_self.name, name, sizeof(s_self.name));
			strcpy(s_self.url, url);
			s_self.size = (uint32_t)size->valuedouble;
		}
	}
	cJSON_Delete(j);
	ESP_LOGI(TAG, "своя версия %s, новая: %s", cur,
		 err ? err : s_self_ver[0] ? s_self_ver : "нет");
	return err;
}
