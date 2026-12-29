#include "lib.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>

#include "batch.h"
#include "dl.h"
#include "esp_heap_caps.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "fw_store.h"
#include "jrn.h"
#include "outbox.h"
#include "led.h"
#include "nodes.h"
#include "release.h"

#define ROOT "/lib"
#define TMP  ROOT "/.tmp"
#define STARS ROOT "/.stars" /* имена отмеченных файлов, по одному в строке */
#define RELS  ROOT "/.rels"  /* так же: скачанные из релиза */
#define MAX_FILES 64
#define RESERVE   (64 * 1024) /* служебное место LittleFS и журнал */

static const char *TAG = "lib";
static lib_file_t *s_files;
static int s_n;
static bool s_ok;
static uint32_t s_free; /* LittleFS считает место обходом всех файлов: помним ответ */
static uint8_t s_buf[4096];

bool lib_ok(void) { return s_ok; }
int lib_count(void) { return s_n; }
const lib_file_t *lib_get(int i) { return &s_files[i]; }

static uint32_t count_free(void)
{
	size_t total = 0, used = 0;

	if (esp_littlefs_info("lib", &total, &used) != ESP_OK || total < used + RESERVE) {
		return 0;
	}
	return total - used - RESERVE;
}

static void path_of(const char *name, char *out, size_t len)
{
	snprintf(out, len, ROOT "/%.100s", name);
}

static int by_name(const void *a, const void *b)
{
	return strcmp(((const lib_file_t *)a)->name, ((const lib_file_t *)b)->name);
}

/* Отметки лежат списками имён: ⭐ и «скачан из релиза». */
static bool *mark_of(lib_file_t *f, const char *list) { return strcmp(list, STARS) == 0 ? &f->star : &f->rel; }

static void load_marks(const char *list)
{
	char line[128];
	FILE *f = fopen(list, "r");

	while (f && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\n")] = 0;
		for (int i = 0; i < s_n; i++) {
			if (strcmp(s_files[i].name, line) == 0) {
				*mark_of(&s_files[i], list) = true;
			}
		}
	}
	if (f) {
		fclose(f);
	}
}

static bool save_marks(const char *list)
{
	FILE *f = fopen(TMP, "w");
	bool ok = f != NULL;

	for (int i = 0; ok && i < s_n; i++) {
		if (*mark_of(&s_files[i], list)) {
			ok = fprintf(f, "%s\n", s_files[i].name) > 0;
		}
	}
	if (f && fclose(f) != 0) {
		ok = false;
	}
	return ok && rename(TMP, list) == 0;
}

static void refresh(void)
{
	DIR *d = opendir(ROOT);
	struct dirent *e;
	char path[128];
	struct stat st;

	s_n = 0;
	while (d && s_n < MAX_FILES && (e = readdir(d))) {
		if (e->d_name[0] == '.' || strlen(e->d_name) >= sizeof(s_files[0].name)) {
			continue;
		}
		path_of(e->d_name, path, sizeof(path));
		if (stat(path, &st) == 0) {
			strcpy(s_files[s_n].name, e->d_name);
			s_files[s_n].star = s_files[s_n].rel = false;
			s_files[s_n].time = st.st_mtime > 1700000000 ? (uint32_t)st.st_mtime : 0;
			s_files[s_n++].size = st.st_size;
		}
	}
	if (d) {
		closedir(d);
	}
	qsort(s_files, s_n, sizeof(s_files[0]), by_name);
	load_marks(STARS);
	load_marks(RELS);
	s_free = count_free();
}

void lib_init(void)
{
	const esp_vfs_littlefs_conf_t c = {
		.base_path = ROOT, .partition_label = "lib", .format_if_mount_failed = true,
	};

	s_files = heap_caps_calloc(MAX_FILES, sizeof(*s_files), MALLOC_CAP_SPIRAM);
	/* Без раздела (старая разметка flash) работаем как раньше. */
	s_ok = s_files && esp_vfs_littlefs_register(&c) == ESP_OK;
	if (!s_ok) {
		ESP_LOGW(TAG, "память прошивок недоступна");
		return;
	}
	unlink(TMP);
	jrn_load();
	outbox_load();
	refresh();
	ESP_LOGI(TAG, "прошивок: %d, свободно %u КБ", s_n, (unsigned)(s_free / 1024));
}

bool lib_has(const char *name, uint32_t size)
{
	for (int i = 0; i < s_n; i++) {
		if (s_files[i].size == size && strcmp(s_files[i].name, name) == 0) {
			return true;
		}
	}
	return false;
}

int lib_find(const char *name)
{
	for (int i = 0; i < s_n; i++) {
		if (strcmp(s_files[i].name, name) == 0) {
			return i;
		}
	}
	return -1;
}

void lib_summary(char *out, size_t len)
{
	unsigned mb10 = s_free / (1024 * 1024 / 10);

	snprintf(out, len, "Прошивок: %d, свободно %u,%u МБ", s_n, mb10 / 10, mb10 % 10);
}

/* Содержимое fw_store в файл. Через временное имя: обрыв питания не оставит обрубок. */
static const char *write_out(const char *raw)
{
	char name[sizeof(s_files[0].name)];
	uint32_t size = fw_store_size();
	char path[128];
	const char *err = NULL;

	strlcpy(name, raw, sizeof(name));
	utf8_clean(name); /* имя потом уходит в Telegram и JSON */
	if (!s_ok) {
		return "Память прошивок недоступна";
	}
	if (name[0] == '.' || strchr(name, '/')) {
		return "Не подходит имя файла";
	}
	if (!lib_has(name, size) && s_n >= MAX_FILES) {
		return "Слишком много файлов, удали лишние";
	}
	if (size > s_free) {
		return "Не хватает места, удали лишние прошивки";
	}
	int fd = open(TMP, O_WRONLY | O_CREAT | O_TRUNC, 0644);

	if (fd < 0) {
		return "Не могу создать файл";
	}
	for (uint32_t off = 0; !err && off < size;) {
		uint32_t n = size - off > sizeof(s_buf) ? sizeof(s_buf) : size - off;

		if (fw_store_read_raw(off, s_buf, n) != ESP_OK || write(fd, s_buf, n) != (ssize_t)n) {
			err = "Ошибка записи в память";
		}
		off += n;
	}
	if (close(fd) != 0 && !err) { /* LittleFS дописывает данные при закрытии */
		err = "Ошибка записи в память";
	}
	path_of(name, path, sizeof(path));
	if (!err && rename(TMP, path) != 0) {
		err = "Не могу сохранить файл";
	}
	if (err) {
		unlink(TMP);
	}
	refresh();
	return err;
}

static int s_moved, s_gone; /* что изменилось при последнем скачивании из релиза */

const char *lib_note(void)
{
	static char t[192];
	int n = 0;

	t[0] = 0;
	if (s_moved) {
		n = snprintf(t, sizeof(t), "\n\n⭐ Перенёс отметку на новую сборку, файлов: %d", s_moved);
	}
	if (s_gone) {
		snprintf(t + n, sizeof(t) - n, "\n\n🗑 Удалил прежние сборки из релиза, файлов: %d", s_gone);
	}
	return t;
}

static bool set_rel(const char *name, bool on)
{
	for (int i = 0; i < s_n; i++) {
		if (strcmp(s_files[i].name, name) == 0 && s_files[i].rel != on) {
			s_files[i].rel = on;
			if (!save_marks(RELS)) {
				refresh();
				return false;
			}
		}
	}
	return true;
}

/* Временем файла релиза считаем не скачивание, а публикацию: иначе он покажется свежее своего. */
static void stamp(const char *name)
{
	char path[128];

	for (int k = 0; k < release_count(); k++) {
		const uint32_t t = release_file(k)->time;

		for (int i = 0; t && strcmp(release_file(k)->name, name) == 0 && i < s_n; i++) {
			if (strcmp(s_files[i].name, name) == 0 && s_files[i].time != t) {
				path_of(name, path, sizeof(path));
				if (utime(path, &(struct utimbuf){ .actime = t, .modtime = t }) == 0) {
					s_files[i].time = t;
				}
			}
		}
	}
}

/* Файл релиза уже в памяти: пометить его и убрать прежние сборки, тоже скачанные из релиза.
 * Свои файлы пользователя и ⭐ не удаляем. */
static void release_saved(const char *name, bool fresh)
{
	char path[128];
	int i;

	if (!set_rel(name, true)) {
		return;
	}
	stamp(name);
	if (fresh && batch_star_move(s_files, s_n, name)) {
		s_moved += save_marks(STARS);
		refresh(); /* не записалось - ⭐ осталась на прежнем файле, и он не удалится */
	}
	while ((i = batch_stale(s_files, s_n, name)) >= 0) {
		path_of(s_files[i].name, path, sizeof(path));
		ESP_LOGI(TAG, "прежняя сборка %s", s_files[i].name);
		if (unlink(path) != 0) {
			break;
		}
		s_gone++;
		refresh();
	}
}

const char *lib_save_current(void)
{
	const fw_info_t *fw = fw_store_get();
	char res[192];
	const bool same = fw && lib_has(fw->name, fw_store_size());
	const char *err = !fw ? "Нет проверенного файла"
			: fw->kind == FW_SELF ? "Это прошивка обновлятора, в памяти хранятся только узлы"
					      : write_out(fw->name);

	if (!err && !same) {
		set_rel(fw->name, false); /* свой файл под именем из релиза: сами не удалим */
	}
	ESP_LOGI(TAG, "сохранение: %s", err ? err : fw->name);
	snprintf(res, sizeof(res), "%s %s", err ? "❌" : "💾 Сохранено в память:", err ? err : fw->name);
	core_touch();
	op_result(!err, res);
	return err;
}

/* В памяти лежит точно то же, что в fw_store. */
static bool same_file(const char *name)
{
	static uint8_t b[512];
	const uint32_t size = fw_store_size();
	char path[128];
	bool same = lib_has(name, size);

	path_of(name, path, sizeof(path));
	int fd = same ? open(path, O_RDONLY) : -1;

	same = fd >= 0;
	for (uint32_t off = 0; same && off < size;) {
		const uint32_t n = size - off > sizeof(b) ? sizeof(b) : size - off;

		same = read(fd, s_buf, n) == (ssize_t)n && fw_store_read_raw(off, b, n) == ESP_OK && memcmp(s_buf, b, n) == 0;
		off += n;
	}
	if (fd >= 0) {
		close(fd);
	}
	return same;
}

const char *lib_save_quiet(bool *had)
{
	const fw_info_t *fw = fw_store_get();

	if (!fw || fw->kind == FW_SELF) {
		return "это не прошивка узла";
	}
	*had = same_file(fw->name);
	const char *err = *had ? NULL : write_out(fw->name);

	if (!err && !*had) {
		set_rel(fw->name, false); /* файл пользователя: сами не удалим */
	}
	return err;
}

const char *lib_load(int i)
{
	const lib_file_t f = s_files[i];
	const char *err = NULL;
	char path[128];

	op_status(-1, "💾 Достаю из памяти %s…", f.name);
	led_set(LED_DOWNLOAD);
	path_of(f.name, path, sizeof(path));
	int fd = open(path, O_RDONLY);

	if (fd < 0) {
		err = "Файл не открылся";
	} else if (fw_store_begin(f.size) != ESP_OK) {
		err = "Файл не помещается";
	}
	while (!err) {
		ssize_t n = read(fd, s_buf, sizeof(s_buf));

		if (n == 0) {
			break;
		}
		if (n < 0 || fw_store_write(s_buf, n) != ESP_OK) {
			err = "Ошибка чтения из памяти";
		}
	}
	if (fd >= 0) {
		close(fd);
	}
	return core_file_done(f.name, err);
}

const char *lib_delete(int i)
{
	char path[128], res[160];

	path_of(s_files[i].name, path, sizeof(path));
	const char *err = unlink(path) == 0 ? NULL : "Не получилось удалить";

	snprintf(res, sizeof(res), "%s %s", err ? "❌ Не удалён" : "🗑 Удалён из памяти:", s_files[i].name);
	ESP_LOGI(TAG, "%s", res);
	refresh();
	core_touch();
	op_result(!err, res);
	return err;
}

const char *lib_delete_all(void)
{
	char path[128], res[128];
	int gone = 0;

	for (int i = 0; i < s_n; i++) {
		path_of(s_files[i].name, path, sizeof(path));
		gone += unlink(path) == 0;
	}
	refresh();
	/* Иначе файл с прежним именем снова получил бы старую отметку. */
	save_marks(STARS);
	save_marks(RELS);
	const char *err = s_n ? "Удалились не все прошивки, попробуй ещё раз" : NULL;

	snprintf(res, sizeof(res), "%s. Удалено: %d", err ? "❌ Удалились не все прошивки" : "🗑 Память очищена", gone);
	ESP_LOGI(TAG, "%s", res);
	core_touch();
	op_result(!err, res);
	return err;
}

const char *lib_wipe(void)
{
	const uint32_t step = 64 * 1024;
	const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "lib");

	if (!p) { /* старая разметка: стирать нечего */
		return NULL;
	}
	if (s_ok) {
		esp_vfs_littlefs_unregister("lib");
	}
	s_ok = false;
	s_n = 0;
	jrn_load(); /* файлов больше нет: журнал и итоги в памяти тоже опустеют */
	outbox_load();
	led_set(LED_FLASH);
	for (uint32_t off = 0; off < p->size; off += step) {
		op_status(off / (p->size / 100), "🧹 Стираю всё, не выключай плату…");
		if (esp_partition_erase_range(p, off, step) != ESP_OK) {
			led_set(LED_ERROR);
			return "Память прошивок стёрлась не вся, повтори";
		}
		vTaskDelay(1); /* остальным задачам тоже нужно время */
	}
	ESP_LOGW(TAG, "память прошивок стёрта"); /* при включении создастся пустая */
	return NULL;
}

const char *lib_star(int i)
{
	if (fw_boot_dfu(s_files[i].name)) {
		op_result(false, "❌ Загрузчик сам не заливаю, только по твоему выбору");
		return "Загрузчик сам не заливаю, только по твоему выбору";
	}
	const bool on = !s_files[i].star;
	const size_t n = strcspn(s_files[i].name, "-") + 1; /* имя платы вместе с дефисом */
	char res[160];

	for (int k = 0; on && k < s_n; k++) {
		if (strncmp(s_files[k].name, s_files[i].name, n) == 0) {
			s_files[k].star = false;
		}
	}
	s_files[i].star = on;
	const char *err = save_marks(STARS) ? NULL : "Отметка не сохранилась";

	snprintf(res, sizeof(res), "%s %s", err ? "❌ Отметка не сохранилась:"
		 : on ? "⭐ Для автопрошивки:" : "☆ Отметка снята:", s_files[i].name);
	refresh();
	core_touch();
	op_result(!err, res);
	return err;
}

/* Какой файл заливать без человека: отмеченный, иначе единственный подходящий.
 * -1 - подходящих нет, -2 - есть из чего выбирать. */
static int auto_file(const target_t *t)
{
	int fit = -1, fits = 0, star = -1, stars = 0;

	for (int i = 0; i < s_n; i++) {
		if (!node_fits_name(t, s_files[i].name) || fw_boot_dfu(s_files[i].name)) {
			continue;
		}
		fit = i;
		fits++;
		if (s_files[i].star) {
			star = i;
			stars++;
		}
	}
	return stars == 1 ? star : fits == 0 ? -1 : fits == 1 ? fit : -2;
}

const char *lib_fetch_release(int k)
{
	const rel_file_t *f = release_file(k);
	char res[448];

	s_moved = s_gone = 0;
	op_status(-1, "⬇️ Скачиваю %s…", f->name);
	led_set(LED_DOWNLOAD);
	const char *err = core_file_done(f->name, dl_to_store(f->url, f->size));

	if (err || !s_ok || lib_has(f->name, f->size)) {
		return err;
	}
	op_status(-1, "💾 Сохраняю в память %s…", f->name);
	const char *why = write_out(f->name); /* залить можно и без копии: это не ошибка */

	if (!why) {
		release_saved(f->name, true);
	}

	ESP_LOGI(TAG, "%s: %s", f->name, why ? why : "сохранён");
	snprintf(res, sizeof(res), "✅ Файл проверен%s %s%s%s%s", why ? ":" : " и сохранён в память:", f->name,
		 why ? "\n\n⚠️ В память не сохранил: " : "", why ? why : "",
		 lib_note());
	core_touch();
	op_result(true, res);
	return NULL;
}

/* В памяти пусто: взять из релиза, если подходит ровно один файл. */
static const char *auto_release(const target_t *t)
{
	int fit = -1, fits = 0;

	if (net_local()) {
		return "В памяти нет прошивки для этого узла";
	}
	op_status(-1, "🔍 В памяти прошивки нет, смотрю релиз…");
	if (release_fetch() != NULL) {
		return "В памяти нет прошивки для этого узла, а релиз не открылся";
	}
	for (int k = 0; k < release_count(); k++) {
		if (node_fits_name(t, release_file(k)->name)) {
			fit = k;
			fits++;
		}
	}
	if (fits != 1) {
		return fits ? "В релизе несколько прошивок для этого узла. Сохрани нужную в память"
			    : "Ни в памяти, ни в релизе нет прошивки для этого узла";
	}
	return lib_fetch_release(fit);
}

bool lib_auto(void (*pct)(int), lib_progress_fn say, char *out, size_t len)
{
	int ready = nodes_scan();
	const char *err = NULL;
	char name[64], info[128], text[384];

	if (ready == 0) {
		err = "Никто не ждёт прошивку. Отправь узлу start ota и нажми кнопку ещё раз";
	} else if (ready > 1) {
		err = "Прошивку ждут сразу несколько узлов. Выбери узел в боте или на странице";
	} else {
		int i = auto_file(node_get(0));

		err = i == -2 ? "В памяти несколько прошивок для этого узла. Отметь нужную звёздочкой ⭐"
		      : i == -1 ? auto_release(node_get(0)) : lib_load(i);
	}
	if (err) {
		snprintf(out, len, "❌ %s", err);
		led_set(LED_ERROR);
		ESP_LOGW(TAG, "автопрошивка: %s", err);
		op_result(false, out);
		return false;
	}
	node_describe(node_get(0), name, sizeof(name), info, sizeof(info));
	snprintf(text, sizeof(text), "⏳ Автопрошивка: %s (%s)\n\n📦 %s", name, info, fw_store_get()->name);
	say(text);
	return node_flash(0, pct, out, len);
}

/* Скачать, проверить, сохранить. Рабочее место после этого пустое. */
static const char *fetch(const rel_file_t *f)
{
	const char *err = dl_to_store(f->url, f->size);

	if (!err) {
		err = fw_store_finish(f->name);
	}
	if (!err) {
		err = write_out(f->name);
	}
	if (!err) {
		release_saved(f->name, true);
	}
	fw_store_clear();
	ESP_LOGI(TAG, "%s: %s", f->name, err ? err : "сохранён");
	return err;
}

const char *lib_save_release(int k)
{
	const rel_file_t *f = release_file(k);
	char res[384];

	s_moved = s_gone = 0;
	op_status(-1, "⬇️ Сохраняю в память %s…", f->name);
	led_set(LED_DOWNLOAD);
	const char *err = fetch(f);

	led_set(err ? LED_ERROR : LED_OK);
	snprintf(res, sizeof(res), "%s %s%s%s%s", err ? "❌" : "💾 Сохранено в память:", f->name,
		 err ? ": " : "", err ? err : "", lib_note());
	core_touch();
	op_result(!err, res);
	return err;
}

bool lib_release_fits(uint32_t *need, uint32_t *room)
{
	*need = 0;
	*room = s_free;
	for (int k = 0; k < release_count(); k++) {
		const rel_file_t *f = release_file(k);

		if (lib_has(f->name, f->size)) {
			continue;
		}
		*need += (f->size + 4095) & ~4095u; /* место выделяется блоками */
		for (int i = 0; i < s_n; i++) {
			if (s_files[i].rel && !s_files[i].star && strcmp(s_files[i].name, f->name) != 0 &&
			    fw_same_line(s_files[i].name, f->name)) {
				*room += s_files[i].size;
			}
		}
	}
	return *need <= *room;
}

bool lib_save_all(lib_progress_fn cb, char *out, size_t len)
{
	int saved = 0, had = 0;
	char text[160], sum[288];

	s_moved = s_gone = 0;

	op_status(-1, "🔍 Смотрю последний релиз…");
	const char *err = s_ok ? release_fetch() : "Память прошивок недоступна", *bad = "";
	int n = err ? 0 : release_count();
	uint32_t need, room;

	if (!err && !lib_release_fits(&need, &room)) {
		led_set(LED_ERROR);
		snprintf(out, len, "❌ Весь релиз не поместится: нужно %u КБ, есть %u КБ.\n"
			 "Сохрани нужные файлы по одному или удали лишние.",
			 (unsigned)(need / 1024), (unsigned)(room / 1024));
		core_touch();
		op_result(false, out);
		return false;
	}

	led_set(LED_DOWNLOAD);
	for (int k = 0; !err && k < n; k++) {
		const rel_file_t *f = release_file(k);

		if (lib_has(f->name, f->size)) {
			had++;
			release_saved(f->name, false);
			continue;
		}
		snprintf(text, sizeof(text), "⬇️ Сохраняю релиз, %d из %d\n%s", k + 1, n, f->name);
		op_status(k * 100 / n, "%s", text);
		op_pct_range(k * 100 / n, (k + 1) * 100 / n);
		cb(text);
		err = fetch(f);
		if (err) {
			bad = f->name;
		} else {
			saved++;
		}
	}
	op_pct_range(0, 100);
	led_set(err ? LED_ERROR : LED_OK);
	lib_summary(sum, sizeof(sum));
	strlcat(sum, lib_note(), sizeof(sum));
	if (err) {
		snprintf(out, len, "❌ %s%s%s\nУспел сохранить: %d. Нажми ещё раз, готовые файлы пропущу.\n%s",
			 bad, bad[0] ? ": " : "", err, saved, sum);
	} else {
		snprintf(out, len, "💾 %s\nСохранено: %d, уже было: %d\n%s", release_title(), saved, had, sum);
	}
	core_touch();
	op_result(!err, out);
	return !err;
}
