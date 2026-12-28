#include "dl.h"
#include "fw_store.h"
#include "intake.h"
#include "nodes.h"

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* name - имя присланного файла, он идёт через intake; NULL - прямо в fw_store. *stop - повторять незачем. */
static const char *dl_once(const char *url, uint32_t size, const char *name, bool again, bool *stop)
{
	static char buf[4096];
	const char *err = NULL;
	uint32_t got = 0;
	int last = -1;
	/* GitHub переадресует на подписанный адрес длиной около 1 КБ: буферы с запасом. */
	esp_http_client_config_t cfg = {
		.url = url, .timeout_ms = 20000, .crt_bundle_attach = esp_crt_bundle_attach,
		.buffer_size = 4096, .buffer_size_tx = 4096, .user_agent = "zephcore-updater",
	};

	if (name) {
		err = intake_begin(name, size, again);
		if (err) {
			*stop = true;
			return err;
		}
	} else if (fw_store_begin(size) != ESP_OK) {
		return "Файл не помещается";
	}
	esp_http_client_handle_t c = esp_http_client_init(&cfg);

	if (!c) {
		return "Не хватило памяти";
	}
	for (int hop = 0;; hop++) {
		if (esp_http_client_open(c, 0) != ESP_OK || esp_http_client_fetch_headers(c) < 0) {
			err = "Нет связи с сервером";
			break;
		}
		int st = esp_http_client_get_status_code(c);

		if (st == 200) {
			break;
		}
		if (st < 300 || st > 308 || hop == 4 ||
		    esp_http_client_set_redirection(c) != ESP_OK) {
			err = "Сервер не отдал файл";
			break;
		}
		esp_http_client_close(c);
	}
	while (!err) {
		int n = esp_http_client_read(c, buf, sizeof(buf));

		if (n == 0) {
			break; /* недокачку поймает fw_store_finish() */
		}
		if (n < 0) {
			err = "Связь оборвалась при скачивании";
		} else if (name && (err = intake_write(buf, n)) != NULL) {
			*stop = true;
		} else if (!name && fw_store_write(buf, n) != ESP_OK) {
			err = "Ошибка записи во flash";
		} else {
			got += n;
			const int pct = (int)((uint64_t)got * 100 / size);

			if (pct != last) {
				op_pct(last = pct);
			}
		}
	}
	esp_http_client_cleanup(c);
	return err;
}

static const char *dl_retry(const char *url, uint32_t size, const char *name)
{
	const char *err = NULL;
	bool stop = false;

	for (int k = 0; k < 3; k++) {
		if (k) {
			vTaskDelay(pdMS_TO_TICKS(2000));
		}
		err = dl_once(url, size, name, k > 0, &stop);
		if (stop || (!err && (name ? intake_complete() : fw_store_complete()))) {
			return err;
		}
	}
	return err ? err : "Файл скачан не полностью";
}

const char *dl_to_store(const char *url, uint32_t size)
{
	return size == 0 || size > fw_store_capacity() ? "Файл не помещается" : dl_retry(url, size, NULL);
}

const char *dl_to_intake(const char *url, uint32_t size, const char *name) { return dl_retry(url, size, name); }
