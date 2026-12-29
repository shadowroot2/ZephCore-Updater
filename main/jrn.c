#include "jrn.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "fw_pkg.h"
#include "nodes.h"
#include "release.h"

#ifndef JRN_PATH
#define JRN_PATH "/lib/.journal" /* файлы с точки в списке прошивок не видны */
#endif
#define MAGIC (0x4A000000u | sizeof(jrn_t)) /* изменится запись - старый файл не прочтём */

static const char *TAG = "jrn";
static jrn_t *s_log; /* новые записи первыми */
static int s_n;
static uint32_t s_rev;

int jrn_count(void) { return s_n; }
const jrn_t *jrn_get(int i) { return &s_log[i]; }
uint32_t jrn_rev(void) { return s_rev; }

void jrn_load(void)
{
	uint32_t magic = 0;
	FILE *f = fopen(JRN_PATH, "rb");

	if (!s_log) {
		s_log = heap_caps_calloc(JRN_MAX, sizeof(*s_log), MALLOC_CAP_SPIRAM);
	}
	s_n = 0;
	if (f && s_log && fread(&magic, sizeof(magic), 1, f) == 1 && magic == MAGIC) {
		s_n = (int)fread(s_log, sizeof(*s_log), JRN_MAX, f);
	}
	if (f) {
		fclose(f);
	}
	for (int i = 0; i < s_n; i++) { /* файл мог испортиться: строки должны кончаться */
		s_log[i].node[sizeof(s_log[i].node) - 1] = 0;
		s_log[i].file[sizeof(s_log[i].file) - 1] = 0;
		s_log[i].err[sizeof(s_log[i].err) - 1] = 0;
	}
	ESP_LOGI(TAG, "записей: %d", s_n);
}

/* Через временное имя: обрыв питания не сотрёт прежний журнал. */
static bool save(void)
{
	const uint32_t magic = MAGIC;
	FILE *f = fopen(JRN_PATH ".tmp", "wb");
	bool ok = f && fwrite(&magic, sizeof(magic), 1, f) == 1 &&
		  fwrite(s_log, sizeof(*s_log), s_n, f) == (size_t)s_n;

	if (f && fclose(f) != 0) {
		ok = false;
	}
	return ok && rename(JRN_PATH ".tmp", JRN_PATH) == 0;
}

static uint32_t now(void)
{
	time_t t = time(NULL);

	return t > 1700000000 ? (uint32_t)t : 0; /* без интернета часы идут с 1970 года */
}

static void copy(char *out, size_t len, const char *s)
{
	snprintf(out, len, "%s", s);
	utf8_clean(out);
}

void jrn_add(const uint8_t mac[6], uint8_t who, const char *node, const char *file, const char *err)
{
	if (!s_log) {
		return;
	}
	memmove(s_log + 1, s_log, (JRN_MAX - 1) * sizeof(*s_log));
	memset(s_log, 0, sizeof(*s_log));
	s_n += s_n < JRN_MAX;
	s_log->when = now();
	memcpy(s_log->mac, mac, 6);
	s_log->ok = !err;
	s_log->who = who;
	copy(s_log->node, sizeof(s_log->node), node);
	copy(s_log->file, sizeof(s_log->file), file);
	copy(s_log->err, sizeof(s_log->err), err ? err : "");
	s_rev++;
	if (!save()) {
		ESP_LOGW(TAG, "журнал не записался, помню до перезагрузки");
	}
}

const jrn_t *jrn_last(const uint8_t mac[6])
{
	for (int i = 0; i < s_n; i++) {
		if (memcmp(s_log[i].mac, mac, 6) == 0 && !fw_boot_dfu(s_log[i].file)) {
			return &s_log[i];
		}
	}
	return NULL;
}

const jrn_t *jrn_node(const target_t *t)
{
	uint8_t mac[6];

	node_mac(t, mac);
	const jrn_t *a = jrn_last(mac), *b = t->wifi ? NULL : jrn_last(t->ble.addr);

	return !a || (b && b < a) ? b : a; /* новые записи в начале */
}

bool jrn_erased(const target_t *t)
{
	uint8_t mac[6];

	node_mac(t, mac);
	for (int i = 0; i < s_n; i++) {
		if (memcmp(s_log[i].mac, mac, 6) == 0 || (!t->wifi && memcmp(s_log[i].mac, t->ble.addr, 6) == 0)) {
			return fw_boot_dfu(s_log[i].file) != NULL;
		}
	}
	return false;
}

bool jrn_is_last(int i) { return jrn_last(s_log[i].mac) == &s_log[i]; }

const char *jrn_other_build(const jrn_t *j)
{
	for (int k = 0; j->ok && k < release_count(); k++) {
		const char *f = release_file(k)->name;

		if (fw_same_line(j->file, f)) {
			return strcmp(j->file, f) ? f : NULL;
		}
	}
	return NULL;
}

void jrn_name(const jrn_t *j, char *out, size_t len)
{
	if (!node_alias(j->mac, out, len)) {
		snprintf(out, len, "%s", j->node);
	}
	utf8_clean(out);
}

void jrn_age(uint32_t when, char *out, size_t len)
{
	const uint32_t t = now(), s = t > when ? t - when : 0;

	if (!when || !t) {
		snprintf(out, len, "без даты");
	} else if (s < 60) {
		snprintf(out, len, "только что");
	} else if (s < 3600) {
		snprintf(out, len, "%u мин назад", (unsigned)(s / 60));
	} else if (s < 86400) {
		snprintf(out, len, "%u ч назад", (unsigned)(s / 3600));
	} else {
		snprintf(out, len, "%u дн. назад", (unsigned)(s / 86400));
	}
}
