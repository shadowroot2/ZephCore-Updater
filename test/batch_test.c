/* Очередь и журнал без платы: узлы, память, релиз и заливка подставные.
 * cc -Wall -Wextra -DJRN_PATH='"/tmp/zu-journal"' -I test/stub -I main test/batch_test.c \
 *    main/batch.c main/jrn.c main/fw_pkg.c -o test/batch_test && test/batch_test */
#include "batch.h"
#include "fw_store.h"
#include "jrn.h"
#include "lib.h"
#include "release.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static target_t dev[3];
static lib_file_t lib[8];
static rel_file_t rel[8];
static int ndev = 3, nlib, nrel, flashed, fail_at = -1, stop_at = -1, loads, fetched;
static bool local, alias;
static int tz;
int cfg_tz(void) { return tz; }
static fw_info_t cur;
static uint32_t cur_size;
static char last_res[2000];

int nodes_count(void) { return ndev; }
const target_t *node_get(int i) { return &dev[i]; }
bool node_ready(const target_t *t) { return t->ble.dfu; }
bool node_usable(const target_t *t) { return t->ble.dfu || (t->comp && t->board[0]); }
static bool shift; /* как на плате: ключ - MAC загрузчика, на единицу больше */
void node_mac(const target_t *t, uint8_t out[6]) { memcpy(out, t->ble.addr, 6); out[0] += shift && !t->ble.dfu; }
bool node_alias(const uint8_t m[6], char *o, size_t n) { (void)m; if (alias) snprintf(o, n, "Балкон"); return alias; }
bool node_fits_name(const target_t *t, const char *f) { const char *b = fw_boot_dfu(f); return b ? fw_boot_fits(b, t->board, t->ble.name) : t->board[0] ? fw_name_fits_board(f, t->board) : fw_name_fits_dfu(f, t->ble.name); }
void node_describe(const target_t *t, char *n, size_t nl, char *i, size_t il)
{ snprintf(n, nl, "Узел %d", t->ble.addr[0]); snprintf(i, il, "%s", t->ble.name); }
static bool batt;
void node_batt(const target_t *t, char *o, size_t n) { snprintf(o, n, "%s", batt && t ? "🔋 78% (3.95v)" : ""); }
void node_set_prefix(const char *s) { (void)s; }
void utf8_clean(char *s) { (void)s; }
void op_result(bool ok, const char *t) { (void)ok; snprintf(last_res, sizeof(last_res), "%s", t); }
bool net_local(void) { return local; }
int lib_count(void) { return nlib; }
const lib_file_t *lib_get(int i) { return &lib[i]; }
bool lib_has(const char *n, uint32_t s)
{ for (int i = 0; i < nlib; i++) if (lib[i].size == s && !strcmp(lib[i].name, n)) return true; return false; }
int release_count(void) { return nrel; }
const rel_file_t *release_file(int i) { return &rel[i]; }
const fw_info_t *fw_store_get(void) { return cur.name[0] ? &cur : NULL; }
uint32_t fw_store_size(void) { return cur_size; }
const char *lib_load(int i) { strcpy(cur.name, lib[i].name); cur_size = lib[i].size; loads++; return NULL; }
const char *lib_fetch_release(int k)
{ /* как на плате: скачанный файл попадает в память и сдвигает номера */
	strcpy(cur.name, rel[k].name); cur_size = rel[k].size; fetched++;
	memmove(lib + 1, lib, sizeof(lib[0]) * nlib++);
	lib[0] = (lib_file_t){ .size = rel[k].size };
	strcpy(lib[0].name, rel[k].name);
	return NULL;
}
bool node_flash(int i, node_progress_fn cb, char *out, size_t len)
{
	(void)cb;
	assert(node_fits_name(&dev[i], cur.name));
	if (stop_at == flashed) batch_stop();
	bool ok = flashed++ != fail_at;
	snprintf(out, len, ok ? "ок" : "❌ обрыв");
	jrn_add(dev[i].ble.addr, 1, "RAK4631 · 00:01", cur.name, ok ? NULL : "обрыв");
	return ok;
}
static const char *note = "";
const char *node_note(void) { return note; }
void utf8_clean_text(char *s) { (void)s; }
static void say(const char *t) { (void)t; }
static void node(int i, const char *boot, bool dfu)
{ memset(&dev[i], 0, sizeof(dev[i])); dev[i].ble.addr[0] = i + 1; dev[i].ble.dfu = dfu; strcpy(dev[i].ble.name, boot); }
static void L(const char *n, uint32_t s, bool star) { lib[nlib] = (lib_file_t){ .size = s, .star = star }; strcpy(lib[nlib++].name, n); }
static void R(const char *n, uint32_t s) { memset(&rel[nrel], 0, sizeof(rel[0])); rel[nrel].size = s; strcpy(rel[nrel++].name, n); }
static void reset(void) { nlib = nrel = flashed = loads = fetched = 0; fail_at = stop_at = -1; local = false; cur.name[0] = 0; unlink(JRN_PATH); jrn_load(); }

int main(void)
{
	char out[1536], s[64];

	node(0, "4631_DFU", true); node(1, "4631_DFU", true); node(2, "XIAO_DFU", true);
	reset();
	{ /* узел в обычном режиме находит свою запись, менял загрузчик MAC или нет */
		const uint8_t same[6] = { 1 }, next[6] = { 2 };

		dev[0].ble.dfu = false;
		shift = true;
		assert(!jrn_node(&dev[0]));
		jrn_add(same, 1, "A", "a.zip", NULL);
		assert(jrn_node(&dev[0]) && !strcmp(jrn_node(&dev[0])->file, "a.zip"));
		jrn_add(next, 1, "A", "b.zip", NULL);
		assert(!strcmp(jrn_node(&dev[0])->file, "b.zip"));
		jrn_add(same, 1, "A", "c.zip", NULL);
		assert(!strcmp(jrn_node(&dev[0])->file, "c.zip"));
		shift = false;
		dev[0].ble.dfu = true;
		reset();
	}
	assert(batch_default(0) == BATCH_NONE);
	L("rak4631-repeater-OTA-1.zip", 10, false);
	assert(batch_default(0) == 0 && batch_default(2) == BATCH_NONE);
	R("rak4631-repeater-OTA-1.zip", 10); /* та же копия - выбора нет */
	assert(batch_default(0) == 0 && !batch_src_ok(0, BATCH_REL));
	R("rak4631-companion-OTA-2.zip", 20);
	assert(batch_default(0) == BATCH_ASK);
	local = true; /* без интернета релиз не предлагаем */
	assert(batch_default(0) == 0 && !batch_src_ok(0, BATCH_REL + 1));
	local = false;
	lib[0].star = true;
	assert(batch_default(0) == 0);

	/* Журнал помнит роль: компаньону не предложим отмеченный репитер. */
	jrn_add(dev[0].ble.addr, 1, "n", "rak4631-companion-OTA-1.zip", NULL);
	assert(batch_default(0) == BATCH_REL + 1 && batch_default(1) == 0);
	assert(jrn_other_build(jrn_get(0)) && !batch_has(0, BATCH_REL + 1));
	nrel = 1;
	assert(batch_default(0) == BATCH_ASK && !jrn_other_build(jrn_get(0)));
	nrel = 2;
	jrn_add(dev[0].ble.addr, 1, "n", "rak4631-companion-OTA-2.zip", NULL);
	assert(batch_has(0, BATCH_REL + 1) && !jrn_other_build(jrn_get(0)));
	assert(jrn_is_last(0) && !jrn_is_last(1));

	/* Разбор списка со страницы. */
	assert(batch_parse("") && batch_parse("0") && batch_parse("0:") && batch_parse("0:x") && batch_parse("9:0"));
	assert(batch_parse("0:0,0:0") && batch_parse("2:0") && batch_parse("0:99") && batch_parse("-1:0") && batch_parse("0:-1"));
	assert(!batch_parse("0:0,1:101") && batch_count() == 2);
	dev[1].ble.dfu = false;
	assert(batch_parse("1:0"));
	dev[1].ble.dfu = true;

	/* Компаньон в обычном режиме: сначала плата, потом файл, и только своя роль. */
	reset();
	dev[1].ble.dfu = false; dev[1].comp = true; dev[1].ble.name[0] = 0;
	batch_clear(); /* плата неизвестна: обычной очереди нельзя, из архива можно, но только из памяти */
	assert(batch_add(1, 0) && batch_add_blind(1, BATCH_REL) && batch_add_blind(9, 0) && batch_add_blind(0, 0) && !batch_count());
	const int nl = nlib;

	nlib = 1;
	assert(!batch_add_blind(1, 0) && batch_add_blind(1, 0) && batch_count() == 1);
	nlib = nl;
	batch_clear();
	L("rak4631-repeater-OTA-1.zip", 1, true);
	assert(batch_default(1) == BATCH_LEARN && batch_parse("1:0") && !strcmp(batch_src_name(BATCH_LEARN), ""));
	strcpy(dev[1].board, "RAK 4631");
	assert(batch_default(1) == BATCH_ASK && !batch_parse("1:0")); /* другую роль - только вручную */
	L("rak4631-companion-OTA-1.zip", 2, false); L("t1000_e-companion-OTA-1.zip", 3, false);
	assert(batch_default(1) == 1 && batch_parse("1:2"));
	jrn_add(dev[1].ble.addr, 1, "n", "rak4631-repeater-OTA-0.zip", NULL);
	assert(batch_default(1) == 1);
	assert(!batch_parse("1:1,0:0") && batch_run(NULL, say, out, sizeof(out)) && flashed == 2);
	strcpy(dev[1].board, "T1000-E");
	unlink(JRN_PATH); jrn_load();
	assert(batch_default(1) == 2);
	/* Новая сборка забирает ⭐ только у своей платы, роли и варианта. */
	reset();
	L("t1000_e-companion-OTA-1.zip", 1, true);
	L("t1000_e-companion-OTA-2.zip", 2, false);
	L("rak4631-repeater-OTA-1.zip", 3, true);
	L("rak4631-companion-OTA-2.zip", 4, false);
	L("lilygo_techo-companion-OTA-1.zip", 5, true);
	L("lilygo_techo-companion-433-OTA-2.zip", 6, false);
	assert(batch_star_move(lib, nlib, "t1000_e-companion-OTA-2.zip") && !lib[0].star && lib[1].star);
	assert(!batch_star_move(lib, nlib, "t1000_e-companion-OTA-2.zip") && lib[1].star);
	assert(!batch_star_move(lib, nlib, "rak4631-companion-OTA-2.zip") && lib[2].star && !lib[3].star);
	assert(!batch_star_move(lib, nlib, "lilygo_techo-companion-433-OTA-2.zip") && lib[4].star && !lib[5].star);
	assert(!batch_star_move(lib, nlib, "t1000_e-companion-OTA-3.zip") && lib[1].star); /* не сохранился */

	/* Из сборок одной прошивки - самая свежая, своя она или из релиза. */
	reset();
	L("rak4631-repeater-OTA-own.zip", 1, false);
	R("rak4631-repeater-OTA-rel.zip", 2);
	R("rak4631-companion-OTA-rel.zip", 3);
	jrn_add(dev[0].ble.addr, 1, "n", "rak4631-repeater-OTA-0.zip", NULL);
	rel[0].time = rel[1].time = 100;
	assert(batch_default(0) == BATCH_REL); /* своя без времени */
	lib[0].time = 50;
	assert(batch_default(0) == BATCH_REL);
	lib[0].time = 200;
	assert(batch_default(0) == 0);
	L("rak4631-repeater-OTA-rel.zip", 2, false); /* копию релиза скачали позже своей: она не свежее */
	lib[1].time = 300;
	assert(batch_default(0) == 0);
	rel[0].time = 250; /* вышел новый релиз */
	assert(batch_default(0) == 1);
	rel[0].time = 100;
	L("rak4631-repeater-OTA-own2.zip", 4, false); /* две своих */
	lib[2].time = 220;
	assert(batch_default(0) == 2);
	lib[2].time = lib[0].time = 0; nrel = 0; lib[1].time = 0;
	assert(batch_default(0) == BATCH_ASK); /* сравнить не по чему */
	{
		char d[24];

		assert(!strcmp(batch_src_date(0, d, false), "") && !strcmp(batch_src_date(BATCH_ASK, d, true), ""));
		lib[0].time = 1798434000; /* 2026-12-28 05:00 UTC */
		assert(!strcmp(batch_src_date(0, d, false), "28.12.26 05:00 · "));
		tz = -330;
		assert(!strcmp(batch_src_date(0, d, true), " · 27.12.26 23:30"));
		tz = 0;
		lib[0].time = 0;
	}
	unlink(JRN_PATH); jrn_load(); /* узел незнаком: ⭐ на прежней, предложим свежую */
	lib[1].star = true; lib[1].time = 100; lib[2].time = 220;
	assert(batch_default(0) == 2);
	assert(!batch_star_move(lib, nlib, "rak4631-repeater-OTA-own.zip") && lib[1].star); /* отмеченная свежее */

	/* Удаляем только прежнюю сборку из релиза: не свою, не ⭐, не другую роль и не саму новую. */
	const char *fresh = "t1000_e-companion-OTA-9.zip";

	reset();
	L("t1000_e-companion-OTA-1.zip", 1, false);
	L("t1000_e-repeater-OTA-1.zip", 2, false);
	L("t1000_e-companion-433-OTA-1.zip", 3, false);
	L(fresh, 4, false);
	lib[1].rel = lib[2].rel = lib[3].rel = true;
	assert(batch_stale(lib, nlib, fresh) == -1); /* прежняя - свой файл */
	lib[0].rel = true;
	assert(batch_stale(lib, nlib, fresh) == 0);
	lib[0].star = true;
	assert(batch_stale(lib, nlib, fresh) == -1);

	/* MAMA и обычная M3 друг друга сами не заменяют. */
	reset();
	L("thinknode_m3-companion-OTA-1.zip", 1, true);
	strcpy(dev[1].board, "M3-MAMA");
	assert(batch_default(1) == BATCH_ASK && !batch_parse("1:0"));
	L("thinknode_m3-companion-mama-OTA-1.zip", 2, false);
	assert(batch_default(1) == 1);
	strcpy(dev[1].board, "ThinkNode M3");
	assert(batch_default(1) == 0);
	node(1, "4631_DFU", true);

	/* Три узла, скачивание сдвигает номера памяти, одинаковый файл читаем один раз. */
	reset();
	L("xiao_nrf52840-repeater-OTA-1.zip", 5, false);
	R("rak4631-repeater-OTA-9.zip", 9);
	assert(!batch_parse("0:100,1:100,2:0") && batch_run(NULL, say, out, sizeof(out)));
	assert(flashed == 3 && fetched == 1 && loads == 1 && strstr(out, "прошито 3 из 3") && !batch_count() && !batch_running());
	puts(out);

	/* Ошибка на втором: третий не тронут. */
	reset();
	L("rak4631-repeater-OTA-1.zip", 1, false); L("xiao_nrf52840-repeater-OTA-1.zip", 5, false);
	fail_at = 1;
	batt = true;
	assert(!batch_parse("0:0,1:0,2:1") && !batch_run(NULL, say, out, sizeof(out)));
	assert(flashed == 2 && strstr(out, "прошито 1 из 3") && strstr(out, "⏸ Узел 3") && strstr(out, "❌ обрыв"));
	assert(!strcmp(out, last_res) && !jrn_get(0)->ok);
	{ /* заряд только у прошитого */
		const char *q = strstr(out, "✅ Узел 1\n     🔋 78% (3.95v)");

		assert(q && !strstr(strstr(q, "🔋") + 1, "🔋"));
	}
	batt = false;
	puts(out);

	/* Остановка: текущий узел доделан, следующий не начат. */
	reset();
	L("rak4631-repeater-OTA-1.zip", 1, false);
	stop_at = 0;
	assert(!batch_parse("0:0,1:0") && !batch_run(NULL, say, out, sizeof(out)));
	assert(flashed == 1 && strstr(out, "прошито 1 из 2") && strstr(out, "по просьбе"));
	batch_stop(); /* вне работы ничего не значит */
	assert(!batch_parse("0:0") && batch_run(NULL, say, out, sizeof(out)));

	/* Прошито, но часы и advert не удались: очередь удачная, предупреждение видно. */
	note = "advert узел не принял";
	assert(!batch_parse("0:0") && batch_run(NULL, say, out, sizeof(out)));
	assert(strstr(out, "прошито 1 из 1") && strstr(out, "⚠️ Узел 1: advert узел не принял"));
	note = "";
	assert(!batch_parse("0:0") && batch_run(NULL, say, out, sizeof(out)) && !strstr(out, "⚠️"));

	/* Самый длинный итог не выходит за буфер. */
	assert(!batch_parse("0:0") && batch_run(NULL, say, out, 40) && strlen(out) < 40);

	/* Журнал переживает перезагрузку, держит последние записи и не верит битому файлу. */
	reset();
	for (int i = 0; i < JRN_MAX + 5; i++) {
		snprintf(s, sizeof(s), "f%d", i);
		jrn_add(dev[0].ble.addr, 1, "RAK · 1", s, NULL);
	}
	jrn_load();
	assert(jrn_count() == JRN_MAX && !strcmp(jrn_get(0)->file, "f54") && jrn_get(0)->when);
	jrn_name(jrn_get(0), s, sizeof(s)); assert(!strcmp(s, "RAK · 1"));
	alias = true; jrn_name(jrn_get(0), s, sizeof(s)); assert(!strcmp(s, "Балкон"));
	jrn_age(jrn_get(0)->when, s, sizeof(s)); assert(!strcmp(s, "только что"));
	jrn_age(jrn_get(0)->when - 7300, s, sizeof(s)); assert(!strcmp(s, "2 ч назад"));
	jrn_age(0, s, sizeof(s)); assert(!strcmp(s, "без даты"));
	assert(truncate(JRN_PATH, 700) == 0); jrn_load(); assert(jrn_count() == 2);
	FILE *f = fopen(JRN_PATH, "wb"); fputs("мусор вместо журнала", f); fclose(f);
	jrn_load(); assert(jrn_count() == 0);
	unlink(JRN_PATH);
	/* Загрузчик: сам не предлагается, выбору прошивки не мешает, а прошивку после него считаем стёртой. */
	{
		const char *B = "thinknode_m6_bootloader-0.9.2-OTAFIX2.3-BP1.4_s140_6.1.1.zip", *A = "thinknode_m6-repeater-OTA-1.zip";

		reset(), tz = 0, shift = false, ndev = 1;
		node(0, "TNM6_DFU", true);
		L(B, 10, false);
		assert(batch_src_ok(0, 0) && batch_default(0) == BATCH_NONE);
		L(A, 20, false);
		assert(batch_default(0) == 1);
		jrn_add(dev[0].ble.addr, 1, "M6", A, NULL);
		assert(batch_has(0, 1) && !jrn_erased(&dev[0]));
		jrn_add(dev[0].ble.addr, 1, "M6", B, NULL);
		assert(!batch_has(0, 1) && jrn_erased(&dev[0]) && !strcmp(jrn_node(&dev[0])->file, A));
		assert(!jrn_is_last(0) && jrn_is_last(1) && batch_default(0) == 1);
		jrn_add(dev[0].ble.addr, 1, "M6", A, NULL);
		assert(batch_has(0, 1) && !jrn_erased(&dev[0]));
		node(0, "TNM3_DFU", true);
		assert(!batch_src_ok(0, 0));
	}
	puts("очередь и журнал: все проверки прошли");
	return 0;
}
