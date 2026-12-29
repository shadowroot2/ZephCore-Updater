#include "batch.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cfg.h"
#include "fw_store.h"
#include "jrn.h"
#include "lib.h"
#include "net.h"
#include "release.h"

static struct {
	int node;
	bool rel;
	uint32_t size;
	char file[96]; /* имя, а не номер: память пересортируется после каждого скачивания */
} s_q[MAX_DEV];
static int s_n;
static volatile bool s_run, s_stop;

void batch_clear(void) { s_n = 0; }
int batch_count(void) { return s_n; }
void batch_stop(void) { s_stop = s_run; }
bool batch_running(void) { return s_run; }

static bool valid(int src)
{
	return src >= BATCH_REL ? src - BATCH_REL < release_count() : src >= 0 && src < lib_count();
}

const char *batch_src_name(int src)
{
	return !valid(src) ? "" : src >= BATCH_REL ? release_file(src - BATCH_REL)->name : lib_get(src)->name;
}

static uint32_t src_size(int src)
{
	return src >= BATCH_REL ? release_file(src - BATCH_REL)->size : lib_get(src)->size;
}

bool batch_src_ok(int node, int src)
{
	if (!valid(src) || !node_fits_name(node_get(node), batch_src_name(src))) {
		return false;
	}
	return src < BATCH_REL || (!net_local() && !lib_has(batch_src_name(src), src_size(src)));
}

bool batch_has(int node, int src)
{
	const jrn_t *j = jrn_node(node_get(node));

	return j && j->ok && strcmp(j->file, batch_src_name(src)) == 0 && !jrn_erased(node_get(node));
}

/* Когда появился файл. Копия из релиза в памяти не свежее самого релиза. */
uint32_t batch_src_time(int src)
{
	if (src >= BATCH_REL) {
		return release_file(src - BATCH_REL)->time;
	}
	const lib_file_t *f = lib_get(src);

	for (int k = 0; k < release_count(); k++) {
		const rel_file_t *r = release_file(k);

		if (r->size == f->size && strcmp(r->name, f->name) == 0) {
			return r->time;
		}
	}
	return f->time;
}

const char *batch_src_date(int src, char out[24], bool after)
{
	const time_t t = valid(src) ? batch_src_time(src) : 0, local = t + cfg_tz() * 60;
	struct tm d;

	out[0] = 0;
	if (t && gmtime_r(&local, &d)) {
		strftime(out, 24, after ? " · %d.%m.%y %H:%M" : "%d.%m.%y %H:%M · ", &d);
	}
	return out;
}

/* Всего файлов в памяти и в релизе, n-й из них. */
static int src_total(void) { return lib_count() + release_count(); }
static int src_at(int n) { return n < lib_count() ? n : BATCH_REL + n - lib_count(); }

/* Самая свежая доступная сборка той же прошивки. Время равно - остаётся src. */
static int freshest(int node, int src)
{
	uint32_t t = batch_src_time(src);

	for (int n = 0; n < src_total(); n++) {
		const int k = src_at(n);

		if (k != src && fw_same_line(batch_src_name(k), batch_src_name(src)) && batch_src_time(k) > t &&
		    batch_src_ok(node, k)) {
			src = k;
			t = batch_src_time(k);
		}
	}
	return src;
}

/* Компаньону сами предлагаем только компаньона, а профилю MAMA - только MAMA. Остальное вручную. */
static bool role_ok(const target_t *t, const char *file)
{
	if (t->board[0] && (strcmp(t->board, FW_MAMA) == 0) != (strstr(file, "-mama") != NULL)) {
		return false;
	}
	return !t->comp || strstr(file, "-companion");
}

bool batch_star_move(lib_file_t *f, int n, const char *name)
{
	int to = -1, from = -1;

	for (int i = 0; i < n; i++) {
		if (strcmp(f[i].name, name) == 0) {
			to = i;
		} else if (f[i].star && fw_same_line(f[i].name, name)) {
			from = i;
		}
	}
	if (to < 0 || from < 0 || f[from].time > f[to].time) { /* отмечена своя сборка, она свежее */
		return false;
	}
	f[from].star = false;
	f[to].star = true;
	return true;
}

int batch_stale(const lib_file_t *f, int n, const char *name)
{
	for (int i = 0; i < n; i++) {
		bool busy = !f[i].rel || f[i].star || strcmp(f[i].name, name) == 0 || !fw_same_line(f[i].name, name);

		for (int k = 0; s_run && k < s_n; k++) {
			busy |= strcmp(s_q[k].file, f[i].name) == 0;
		}
		if (!busy) {
			return i;
		}
	}
	return -1;
}

int batch_default(int node)
{
	const target_t *t = node_get(node);
	int fit = BATCH_NONE, fits = 0, star = -1, stars = 0, same = -1, sames = 0;
	bool other = false; /* есть файлы этой платы, но для другой роли */

	if (!node_usable(t)) {
		return t->comp ? BATCH_LEARN : BATCH_NONE;
	}
	const jrn_t *j = jrn_node(t);

	if (j && !role_ok(t, j->file)) {
		j = NULL; /* роль с тех пор сменили без нас */
	}
	for (int n = 0; n < src_total(); n++) {
		int src = src_at(n);

		if (!batch_src_ok(node, src) || fw_boot_dfu(batch_src_name(src))) { /* загрузчик выбирает только человек */
			continue;
		}
		if (!role_ok(t, batch_src_name(src))) {
			other = true;
			continue;
		}
		const int top = freshest(node, src);

		if (src < BATCH_REL && lib_get(src)->star) { /* ⭐ выбирает прошивку, а сборку берём свежую */
			star = top;
			stars++;
		}
		if (top != src) {
			continue;
		}
		fit = src;
		fits++;
		if (j && fw_same_line(j->file, batch_src_name(src))) {
			same = src;
			sames++;
		}
	}
	/* Загрузчик не сообщает роль, а журнал её помнит: репитер не станет компаньоном. */
	if (j && fits) { /* другую роль сами не предлагаем */
		return sames == 1 ? same
		       : stars == 1 && fw_same_line(j->file, batch_src_name(star)) ? star : BATCH_ASK;
	}
	return stars == 1 ? star : fits > 1 || (!fits && other) ? BATCH_ASK : fit;
}

static const char *put(int node, int src)
{
	for (int i = 0; i < s_n; i++) {
		if (s_q[i].node == node) {
			return "Узел указан дважды";
		}
	}
	if (s_n >= MAX_DEV) {
		return "Слишком много узлов";
	}
	s_q[s_n].node = node;
	s_q[s_n].rel = src >= BATCH_REL;
	s_q[s_n].size = src_size(src);
	snprintf(s_q[s_n].file, sizeof(s_q[s_n].file), "%s", batch_src_name(src));
	s_n++;
	return NULL;
}

const char *batch_add(int node, int src)
{
	if (node < 0 || node >= nodes_count() || !node_usable(node_get(node))) {
		return "Плата этого узла ещё неизвестна, выбери его заново";
	}
	return batch_src_ok(node, src) ? put(node, src) : "Файл не подходит узлу";
}

const char *batch_add_blind(int node, int src)
{
	return node >= 0 && node < nodes_count() && node_get(node)->comp && src >= 0 && src < lib_count()
		? put(node, src) : "Файл не подходит узлу";
}

const char *batch_parse(const char *s)
{
	const char *err = NULL;

	batch_clear();
	while (!err && *s) {
		char *e;
		long node = strtol(s, &e, 10);

		if (e == s || *e != ':') {
			return "Не понял список узлов";
		}
		s = e + 1;
		long src = strtol(s, &e, 10);

		if (e == s || (*e && *e != ',')) {
			return "Не понял список узлов";
		}
		s = *e ? e + 1 : e;
		err = batch_add((int)node, (int)src);
	}
	return err ? err : s_n ? NULL : "Отметь хотя бы один узел";
}

/* Положить файл в рабочее место. Подряд одинаковые не перечитываем. */
static const char *prepare(int i)
{
	const fw_info_t *fw = fw_store_get();

	if (fw && fw_store_size() == s_q[i].size && strcmp(fw->name, s_q[i].file) == 0) {
		return NULL;
	}
	for (int k = 0; k < lib_count(); k++) {
		if (lib_get(k)->size == s_q[i].size && strcmp(lib_get(k)->name, s_q[i].file) == 0) {
			return lib_load(k);
		}
	}
	for (int k = 0; s_q[i].rel && k < release_count(); k++) {
		if (strcmp(release_file(k)->name, s_q[i].file) == 0) {
			return lib_fetch_release(k);
		}
	}
	return "Файл пропал из памяти";
}

static void add(char *out, size_t len, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void add(char *out, size_t len, const char *fmt, ...)
{
	size_t n = strlen(out);
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(out + n, len - n, fmt, ap);
	va_end(ap);
}

bool batch_run(node_progress_fn cb, void (*say)(const char *text), char *out, size_t len)
{
	static char why[1100], notes[480];
	char name[64], info[128], text[320];
	int done = 0;
	bool failed = false;

	s_stop = false;
	s_run = true;
	why[0] = notes[0] = 0;
	for (; done < s_n && !s_stop; done++) {
		node_describe(node_get(s_q[done].node), name, sizeof(name), info, sizeof(info));
		snprintf(text, sizeof(text), "📋 Узел %d из %d: %s", done + 1, s_n, name);
		node_set_prefix(text);
		add(text, sizeof(text), "\n\n📦 %s", s_q[done].file);
		say(text);
		const char *err = prepare(done);

		if (err) {
			snprintf(why, sizeof(why), "❌ %s", err);
			failed = true;
		} else {
			failed = !node_flash(s_q[done].node, cb, why, sizeof(why));
			if (!failed && node_note()[0]) {
				add(notes, sizeof(notes), "\n⚠️ %s: %s", name, node_note());
			}
		}
		if (failed) {
			break;
		}
	}
	node_set_prefix("");
	s_run = false;

	const bool all = done == s_n;

	snprintf(out, len, "%s Очередь: прошито %d из %d%s\n", all ? "✅" : failed ? "❌" : "⏹", done, s_n,
		 all ? "" : failed ? ", остановился на ошибке" : ", остановлена по просьбе");
	for (int i = 0; i < s_n; i++) {
		node_describe(node_get(s_q[i].node), name, sizeof(name), info, sizeof(info));
		add(out, len, "\n%s %s", i < done ? "✅" : i == done && failed ? "❌" : "⏸", name);
		node_batt(node_get(s_q[i].node), info, sizeof(info));
		if (i < done && info[0]) {
			add(out, len, "\n     %s", info);
		}
	}
	utf8_clean_text(notes); /* могли разрезать букву пополам */
	if (notes[0]) {
		add(out, len, "\n\nПрошиты, но часы и advert не удались:%s", notes);
	}
	if (failed) {
		add(out, len, "\n\n%s", why);
	}
	add(out, len, "%s", all ? "\n\nПроверь версии через удалённый CLI."
		    : done + failed < s_n ? "\n\n⏸ Эти узлы не тронуты." : "");
	op_result(all, out);
	batch_clear();
	return all;
}
