#include "intake.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "arch.h"
#include "batch.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "fw_store.h"
#include "jrn.h"
#include "led.h"
#include "lib.h"
#include "nodes.h"

static const char *TAG = "intake";
static enum { IN_HEAD, IN_STORE, IN_ARCH } s_mode;
static char s_name[100];
static uint8_t s_head[ARCH_HEAD]; /* начало файла, пока не ясно, что это */
static uint32_t s_head_n, s_size, s_got;
static arch_t s_arch;
static const char *s_file_err;
static char s_file[96];
static int s_idx, s_saved, s_had, s_bad, s_other;
static uint64_t s_mine; /* файлы, сохранённые до обрыва связи: в архиве они идут в том же порядке */
EXT_RAM_BSS_ATTR static char s_list[600], s_fail[600];
#define MAX_IN 48
EXT_RAM_BSS_ATTR static char s_in[MAX_IN][96]; /* файлы этого архива, которые есть в памяти */
static int s_in_n;
static uint32_t s_res_id;

static void note(char *buf, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void note(char *buf, size_t size, const char *fmt, ...)
{
	const size_t n = strlen(buf);
	va_list ap;

	va_start(ap, fmt);
	if (vsnprintf(buf + n, size - n, fmt, ap) >= (int)(size - n)) {
		buf[n] = 0; /* строка не поместилась: число файлов в итоге всё равно верное */
	}
	va_end(ap);
}

static bool on_open(const char *name, uint32_t size)
{
	if ((!fw_name_supported(name) && !fw_boot_dfu(name)) || strlen(name) >= sizeof(s_file)) {
		s_other++;
		return false;
	}
	strcpy(s_file, name);
	op_status(-1, "💾 Сохраняю в память %s…", s_file);
	s_file_err = fw_store_begin(size) != ESP_OK ? "файл не помещается" : NULL;
	return true;
}

static void on_data(const void *data, uint32_t len)
{
	if (!s_file_err && fw_store_write(data, len) != ESP_OK) {
		s_file_err = "ошибка записи во flash";
	}
}

static void on_close(void)
{
	const uint64_t bit = s_idx < 64 ? 1ULL << s_idx : 0;
	bool had = false;
	const char *err = s_file_err ? s_file_err : fw_store_finish(s_file);

	s_idx++;
	err = err ? err : lib_save_quiet(&had);
	fw_store_clear();
	ESP_LOGI(TAG, "%s: %s", s_file, err ? err : had ? "уже в памяти" : "сохранён");
	if (!err && s_in_n < MAX_IN) {
		strcpy(s_in[s_in_n++], s_file);
	}
	if (err) {
		s_bad++;
		note(s_fail, sizeof(s_fail), "\n• %s: %s", s_file, err);
	} else if (had && !(s_mine & bit)) {
		s_had++;
	} else {
		s_mine |= bit;
		s_saved++;
		note(s_list, sizeof(s_list), "\n• %s", s_file);
	}
}

static const arch_cb_t CB = { on_open, on_data, on_close };

const char *intake_begin(const char *name, uint32_t size, bool again)
{
	snprintf(s_name, sizeof(s_name), "%s", name);
	utf8_clean(s_name);
	s_mode = IN_HEAD;
	s_head_n = s_got = 0;
	s_size = size;
	s_idx = s_saved = s_had = s_bad = s_other = 0;
	s_list[0] = s_fail[0] = 0;
	s_in_n = 0;
	s_res_id = 0;
	if (!again) {
		s_mine = 0;
	}
	fw_store_clear();
	return size == 0 || size > INTAKE_MAX ? "Файл слишком большой, предел 20 МБ" : NULL;
}

static const char *put(const void *data, uint32_t len)
{
	return s_mode == IN_ARCH ? arch_write(&s_arch, data, len)
	       : fw_store_write(data, len) == ESP_OK ? NULL : "Ошибка записи во flash";
}

const char *intake_write(const void *data, uint32_t len)
{
	const uint8_t *p = data;

	if (len > s_size - s_got) {
		return "Файл длиннее, чем обещали";
	}
	s_got += len;
	if (s_mode == IN_HEAD) {
		const uint32_t k = len < sizeof(s_head) - s_head_n ? len : sizeof(s_head) - s_head_n;

		memcpy(s_head + s_head_n, p, k);
		s_head_n += k;
		p += k;
		len -= k;
		const int r = arch_probe(s_head, s_head_n);

		if (r < 0 && s_got < s_size) {
			return NULL;
		}
		if (r == 1) {
			if (!lib_ok()) {
				return "Память прошивок недоступна";
			}
			s_mode = IN_ARCH;
			arch_begin(&s_arch, &CB);
		} else {
			if (fw_store_begin(s_size) != ESP_OK) {
				return "Файл не помещается: одна прошивка должна быть меньше 2 МБ";
			}
			s_mode = IN_STORE;
		}
		const char *err = put(s_head, s_head_n);

		if (err) {
			return err;
		}
	}
	return len ? put(p, len) : NULL;
}

bool intake_complete(void) { return s_got == s_size; }
bool intake_archive(void) { return s_mode == IN_ARCH; }

static bool from_archive(const char *file)
{
	for (int i = 0; i < s_in_n; i++) {
		if (strcmp(s_in[i], file) == 0) {
			return true;
		}
	}
	return false;
}

/* Файл уже стоит в узле. Пересобранная прошивка бывает с прежним именем: если её сохранили позже, чем шили узел,
 * это другая сборка. Точно такой же файл при повторной загрузке дату не меняет. */
static bool installed(int node, int src)
{
	const jrn_t *j = jrn_node(node_get(node));

	return batch_has(node, src) && !(j && j->when && batch_src_time(src) > j->when);
}

/* Чем шили компаньона раньше: плату он назовёт только после подключения, а журнал её уже знает. */
static const jrn_t *past(int node)
{
	const jrn_t *j = node_own(node) ? jrn_node(node_get(node)) : NULL;

	return j && strstr(j->file, "-companion") ? j : NULL;
}

/* Свой компаньон, о плате которого не знает и журнал. Пригодится ли ему архив, неизвестно. */
static bool unknown(int node)
{
	return batch_default(node) == BATCH_LEARN && node_own(node) && !past(node);
}

int intake_plan(int node)
{
	const int src = batch_default(node);

	if (src >= 0) {
		return from_archive(batch_src_name(src)) && !installed(node, src) ? src : BATCH_NONE;
	}
	const jrn_t *j = src == BATCH_LEARN ? past(node) : NULL;
	int best = BATCH_NONE;

	for (int k = 0; k < lib_count(); k++) {
		const char *f = lib_get(k)->name;

		if (!from_archive(f)) {
			continue;
		}
		if (src == BATCH_ASK && batch_src_ok(node, k) && !fw_boot_dfu(f)) {
			return src;
		}
		if (j && fw_same_line(j->file, f) && (best < 0 || batch_src_time(k) > batch_src_time(best))) {
			best = k;
		}
	}
	return best >= 0 && !installed(node, best) ? best : BATCH_NONE;
}

int intake_plans(void)
{
	int n = 0;

	for (int i = 0; s_in_n && i < nodes_count(); i++) {
		n += intake_plan(i) >= 0;
	}
	return n;
}

const char *intake_queue(void)
{
	batch_clear();
	for (int i = 0; s_in_n && i < nodes_count(); i++) {
		const int src = intake_plan(i);
		const char *err = src < 0 ? NULL : node_usable(node_get(i)) ? batch_add(i, src) : batch_add_blind(i, src);

		if (err) {
			return err;
		}
	}
	return batch_count() ? NULL : "Прошивать из архива больше некого";
}

uint32_t intake_res_id(void) { return s_res_id; }

/* Каким из уже найденных узлов пригодится архив. */
static void offer(char *out, size_t len)
{
	char name[64], info[128];
	bool ask = false, first = true;

	if (intake_plans()) {
		note(out, len, "\n\n🚀 Можно сразу прошить:");
	}
	for (int i = 0; i < nodes_count(); i++) {
		const int src = intake_plan(i);

		ask |= src == BATCH_ASK;
		if (src >= 0) {
			node_describe(node_get(i), name, sizeof(name), info, sizeof(info));
			note(out, len, "\n• %s\n     📦 %s", name, batch_src_name(src));
		}
	}
	for (int i = 0; ask && i < nodes_count(); i++) {
		if (intake_plan(i) == BATCH_ASK) {
			node_describe(node_get(i), name, sizeof(name), info, sizeof(info));
			note(out, len, "%s%s", first ? "\n\n❓ Подходит несколько прошивок, выбери узел в списке: " : ", ", name);
			first = false;
		}
	}
	first = true;
	for (int i = 0; s_in_n && i < nodes_count(); i++) {
		if (unknown(i)) {
			node_describe(node_get(i), name, sizeof(name), info, sizeof(info));
			note(out, len, "%s%s", first ? "\n\n❓ Плату ещё не знаю, подойдёт ли архив, не скажу: " : ", ", name);
			first = false;
		}
	}
}

bool intake_done(const char *err, char *out, size_t len)
{
	char sum[64];

	if (!err && !arch_done(&s_arch)) {
		err = "Архив обрезан или повреждён";
	}
	if (!err && !s_saved && !s_had && !s_bad) {
		err = "Прошивок в архиве нет. Жду внутри файлы …-OTA-….zip или …-update.bin";
	}
	const bool ok = !err && !s_bad;

	lib_summary(sum, sizeof(sum));
	snprintf(out, len, "%s %s%s%s", ok ? "✅ Архив сохранён в память:" : "❌", s_name, err ? ": " : ok ? "" : ": сохранил не всё",
		 err ? err : "");
	note(out, len, "\n\nСохранено: %d", s_saved);
	if (s_had) {
		note(out, len, ", уже было: %d", s_had);
	}
	note(out, len, "%s", s_list);
	if (s_bad) {
		note(out, len, "\n\n❌ Не сохранил: %d%s", s_bad, s_fail);
	}
	if (s_other) {
		note(out, len, "\n\nНе прошивки, пропустил: %d", s_other);
	}
	note(out, len, "\n\n%s", sum);
	offer(out, len);
	utf8_clean_text(out);
	led_set(ok ? LED_OK : LED_ERROR);
	core_touch();
	op_result(ok, out);
	EXT_RAM_BSS_ATTR static op_status_t st;

	op_get_status(&st);
	s_res_id = st.res_id;
	return ok;
}
