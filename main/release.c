#include "release.h"
#include "fw_pkg.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"

#define API_URL  "https://api.github.com/repos/shadowroot2/ZephCore/releases/latest"
#define RESP_MAX (512 * 1024) /* ответ на 39 файлов - 80 КБ */
#define MAX_FILES 40

static const char *TAG = "release";
static rel_file_t *s_files;
static int s_n;
static char s_title[96];

int release_count(void) { return s_n; }
const rel_file_t *release_file(int i) { return &s_files[i]; }
const char *release_title(void) { return s_title; }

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
		s_n++;
	}
}

const char *release_fetch(void)
{
	const char *err = NULL;
	esp_http_client_config_t cfg = {
		.url = API_URL, .timeout_ms = 20000, .crt_bundle_attach = esp_crt_bundle_attach,
		.buffer_size = 4096, .user_agent = "zephcore-updater",
	};
	char *resp = heap_caps_malloc(RESP_MAX, MALLOC_CAP_SPIRAM);

	s_n = 0;
	if (!s_files) {
		s_files = heap_caps_calloc(MAX_FILES, sizeof(*s_files), MALLOC_CAP_SPIRAM);
	}
	if (!resp || !s_files) {
		heap_caps_free(resp);
		return "Не хватило памяти";
	}
	esp_http_client_handle_t c = esp_http_client_init(&cfg);

	esp_http_client_set_header(c, "Accept", "application/vnd.github+json");
	if (esp_http_client_open(c, 0) != ESP_OK || esp_http_client_fetch_headers(c) < 0) {
		err = "Нет связи с GitHub";
	} else {
		int st = esp_http_client_get_status_code(c);
		int n = esp_http_client_read_response(c, resp, RESP_MAX - 1);

		resp[n > 0 ? n : 0] = 0;
		if (st == 403 || st == 429) {
			err = "GitHub просит подождать: слишком много запросов за час";
		} else if (st != 200) {
			err = "GitHub не отдал релиз";
		} else {
			cJSON *j = cJSON_Parse(resp);
			const char *t = cJSON_GetStringValue(cJSON_GetObjectItem(j, "name"));
			cJSON *assets = cJSON_GetObjectItem(j, "assets");

			if (!t || !t[0]) {
				t = cJSON_GetStringValue(cJSON_GetObjectItem(j, "tag_name"));
			}
			snprintf(s_title, sizeof(s_title), "%s", t ? t : "Последний релиз");
			collect(assets, true); /* репитеры первыми */
			collect(assets, false);
			err = !j ? "Не разобрал ответ GitHub"
			      : s_n ? NULL : "В релизе нет подходящих прошивок";
			cJSON_Delete(j);
		}
	}
	ESP_LOGI(TAG, "%s: файлов %d%s%s", s_title, s_n, err ? ", " : "", err ? err : "");
	esp_http_client_cleanup(c);
	heap_caps_free(resp);
	return err;
}
