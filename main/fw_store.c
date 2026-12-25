#include "fw_store.h"

#include <string.h>

#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"

static const esp_partition_t *s_part;
static fw_info_t s_info;
static uint32_t s_size, s_written;

esp_err_t fw_store_init(void)
{
	s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "fw");
	return s_part ? ESP_OK : ESP_ERR_NOT_FOUND;
}

uint32_t fw_store_capacity(void) { return s_part->size; }

esp_err_t fw_store_begin(uint32_t size)
{
	s_info.kind = FW_NONE;
	s_size = size;
	s_written = 0;
	if (size == 0 || size > s_part->size) {
		return ESP_ERR_INVALID_SIZE;
	}
	return esp_partition_erase_range(s_part, 0, (size + 0xFFF) & ~0xFFFu);
}

esp_err_t fw_store_write(const void *data, uint32_t len)
{
	if (len > s_size - s_written) {
		return ESP_ERR_INVALID_SIZE;
	}
	esp_err_t err = esp_partition_write(s_part, s_written, data, len);

	s_written += len;
	return err;
}

static bool part_read(void *ctx, uint32_t off, void *buf, uint32_t len)
{
	return off <= s_size && len <= s_size - off &&
	       esp_partition_read(s_part, off, buf, len) == ESP_OK;
}

const char *fw_store_finish(const char *name)
{
	if (s_written != s_size) {
		return "Файл скачан не полностью";
	}
	return fw_pkg_parse(name, s_size, part_read, NULL, &s_info);
}

const fw_info_t *fw_store_get(void) { return s_info.kind == FW_NONE ? NULL : &s_info; }

bool fw_store_complete(void) { return s_written == s_size; }
void fw_store_clear(void) { s_info.kind = FW_NONE; }
uint32_t fw_store_size(void) { return s_size; }

esp_err_t fw_store_read_raw(uint32_t off, void *buf, uint32_t len)
{
	return part_read(NULL, off, buf, len) ? ESP_OK : ESP_FAIL;
}

esp_err_t fw_store_read(uint32_t off, void *buf, uint32_t len)
{
	return part_read(NULL, s_info.img_off + off, buf, len) ? ESP_OK : ESP_FAIL;
}

const char *fw_store_self_update(void)
{
	static uint8_t buf[4096];
	const esp_partition_t *slot = esp_ota_get_next_update_partition(NULL);
	esp_ota_handle_t h;
	esp_app_desc_t desc;

	esp_err_t e = slot ? esp_ota_begin(slot, s_info.img_size, &h) : ESP_FAIL;

	if (e == ESP_ERR_OTA_ROLLBACK_INVALID_STATE) {
		return "Нынешняя версия ещё не проверена. Повтори через минуту";
	}
	if (e != ESP_OK) {
		return "Не могу открыть второй слот";
	}
	for (uint32_t off = 0; off < s_info.img_size;) {
		uint32_t n = s_info.img_size - off;

		n = n > sizeof(buf) ? sizeof(buf) : n;
		if (fw_store_read(off, buf, n) != ESP_OK || esp_ota_write(h, buf, n) != ESP_OK) {
			esp_ota_abort(h);
			return "Ошибка записи во flash";
		}
		off += n;
	}
	if (esp_ota_end(h) != ESP_OK) {
		return "Образ не прошёл проверку";
	}
	if (esp_ota_get_partition_description(slot, &desc) != ESP_OK ||
	    strcmp(desc.project_name, esp_app_get_description()->project_name) != 0) {
		return "Это прошивка не обновлятора или для другой платы";
	}
	return esp_ota_set_boot_partition(slot) == ESP_OK ? NULL : "Не могу выбрать слот";
}
