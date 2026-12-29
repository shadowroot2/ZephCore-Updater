/* ZephCore Updater: принимает прошивку в Telegram и заливает её в выбранный узел. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ai.h"
#include "batch.h"
#include "board.h"
#include "ble.h"
#include "cfg.h"
#include "chat.h"
#include "display.h"
#include "fw_store.h"
#include "intake.h"
#include "jrn.h"
#include "led.h"
#include "lib.h"
#include "menu.h"
#include "net.h"
#include "portal.h"
#include "release.h"
#include "nodes.h"
#include "outbox.h"
#include "tg.h"
#include "ui.h"
#include "web.h"

#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "freertos/idf_additions.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "driver/gpio.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

static const char *TAG = "main";
static bool s_solo; /* попросили работать без роутера: сами его не ищем */
static bool s_pending; /* свежая версия, ещё не признана рабочей */
#define OTAFIX_URL   "https://github.com/oltaco/Adafruit_nRF52_Bootloader_OTAFIX/releases/latest"
/* В официальном OTAFIX платы M8 нет, загрузчик приложен к релизу ShadoW */
#define OTAFIX_M8_URL "https://github.com/shadowroot2/ZephCore/releases/tag/shadow-v20261222.1"
#define BOOT_BUTTON  ((gpio_num_t)BOARD_BTN_GPIO)
#define FIRST_TRY_US (75 * 1000000LL) /* столько ждём первую связь с новыми настройками */
#define OFFLINE_US   (15 * 60 * 1000000LL) /* без Telegram столько - перезагрузка */

static int s_sel = -1; /* узел, для которого сейчас выбирают прошивку */
static uint32_t s_scan; /* поиск, который видел пользователь бота */
static int s_progress_msg;
static int s_cb_msg; /* сообщение, в котором нажали кнопку */
static int64_t s_progress_at;

/* ---------- Кнопки ---------- */

static cJSON *row(cJSON *kb, const char *text, char act, int idx)
{
	char data[32];
	cJSON *r = cJSON_CreateArray(), *b = cJSON_CreateObject();

	if (!kb) {
		kb = cJSON_CreateArray();
	}
	snprintf(data, sizeof(data), "%c:%08lx:%d", act, (unsigned long)core_gen(), idx);
	cJSON_AddStringToObject(b, "text", text);
	cJSON_AddStringToObject(b, "callback_data", data);
	cJSON_AddItemToArray(r, b);
	cJSON_AddItemToArray(kb, r);
	return kb;
}

/* Последняя кнопка опасная: Telegram покажет её красной. */
static cJSON *danger(cJSON *kb)
{
	cJSON *r = cJSON_GetArrayItem(kb, cJSON_GetArraySize(kb) - 1);

	cJSON_AddStringToObject(cJSON_GetArrayItem(r, 0), "style", "danger");
	return kb;
}

static cJSON *link_row(cJSON *kb, const char *text, const char *url)
{
	cJSON *r = cJSON_CreateArray(), *b = cJSON_CreateObject();

	cJSON_AddStringToObject(b, "text", text);
	cJSON_AddStringToObject(b, "url", url);
	cJSON_AddItemToArray(r, b);
	cJSON_AddItemToArray(kb, r);
	return kb;
}

/* Итог поверх прежнего сообщения, а если его нет или правка не прошла - новым. */
/* Сообщение о начале дела. Сначала экран: Telegram отвечает секунды. */
static int begin(const char *text)
{
	op_status(-1, "%s", text);
	return tg_send(text, NULL);
}

static void show(int msg, const char *text, cJSON *kb)
{
	cJSON *copy = msg ? cJSON_Duplicate(kb, true) : kb;

	if (msg && tg_edit(msg, text, kb)) {
		cJSON_Delete(copy);
	} else {
		tg_send(text, copy);
	}
}

static void set_alias(const char *arg)
{
	char *end;
	long i = strtol(arg, &end, 10);

	while (*end == ' ') {
		end++;
	}
	if (s_scan != nodes_scan_id()) {
		tg_send("Список узлов изменился. Нажми «Поиск устройств» и посмотри номер.", NULL);
		return;
	}
	/* Пустой аргумент даст i = 0 и подсказку. */
	if (i < 1 || i > nodes_count() || !*end || strlen(end) >= 48) {
		tg_send("Формат: /name 2 Репитер балкон (номер из последнего поиска)", NULL);
		return;
	}
	tg_send(node_set_alias(i - 1, end) ? "Подписал" : "Не сохранилось", NULL);
}

/* Что стояло на узле по журналу: "\n     📒 файл, 3 ч назад". Пусто, если его не прошивали. */
static void last_line(const target_t *t, char *out, size_t len)
{
	char age[40];
	const jrn_t *j = jrn_node(t);

	out[0] = 0;
	if (j) {
		jrn_age(j->when, age, sizeof(age));
		snprintf(out, len, "\n     %s %s, %s", j->ok ? "📒" : "📒❌", j->file, age);
	}
}

/* ---------- Поиск ---------- */

static void show_nodes(int msg, const char *note)
{
	EXT_RAM_BSS_ATTR static char text[4096];
	const int own = nodes_own();
	int ready = 0;
	cJSON *kb = NULL;

	for (int i = 0; i < nodes_count(); i++) {
		ready += node_ready(node_get(i));
	}
	s_scan = nodes_scan_id();
	s_sel = -1;

	int n = snprintf(text, sizeof(text), "📡 Узлы рядом\n");

	/* Сначала ждущие прошивку. После заливки узел становится обычным, а номер у него прежний,
	 * поэтому номера могут идти не подряд. */
	for (int k = 0, shown = 0; k < 2 * nodes_count() && n < (int)sizeof(text) - 600; k++) {
		const int i = k % nodes_count();
		const target_t *t = node_get(i);
		const bool dfu = node_ready(t);
		char name[64], info[128], btn[96], last[192] = "";

		if (dfu != (k < nodes_count())) {
			continue;
		}
		node_describe(t, name, sizeof(name), info, sizeof(info));
		if (dfu && !shown++) {
			n += snprintf(text + n, sizeof(text) - n, "\n🚀 Ждут прошивку\n");
		} else if (!dfu && shown++ == ready) {
			n += snprintf(text + n, sizeof(text) - n, "\n📱 Компаньоны, переведу в OTA сам\n");
		}
		snprintf(btn, sizeof(btn), "%s%d. %s", dfu ? "" : "📱 ", i + 1, name);
		kb = row(kb, btn, 'p', i);
		last_line(t, last, sizeof(last));
		n += snprintf(text + n, sizeof(text) - n, "%d. %s %s%s%s%s\n", i + 1, node_dot(t),
			      name, info[0] ? "\n     " : "", info, last);
	}
	if (note) {
		n += snprintf(text + n, sizeof(text) - n, "\n%.600s\n", note);
		n = n < (int)sizeof(text) ? n : (int)sizeof(text) - 1;
	}
	snprintf(text + n, sizeof(text) - n, "\n%s",
		 !nodes_count() ? "🤷 Никого не нашёл. Отправь узлу start ota и ищи снова."
		 : nodes_count() > ready
			 ? "Какой узел обновить? К компаньону подключусь по Bluetooth с PIN из настроек, "
			   "телефон от него отключи. Репитеру сначала отправь start ota."
			 : "Какой узел обновить?");
	if (nodes_count() > 1) {
		kb = row(kb, "📋 Прошить несколько…", 'Q', 0);
		kb = row(kb, "🚀 Прошить все…", 'a', 0);
	}
	if (own) {
		char btn[64];

		snprintf(btn, sizeof(btn), "🔋 Узнать заряд и версию: %d", own);
		kb = row(kb, btn, 'z', 0);
	}
	kb = row(kb, "🔄 Искать снова", 's', 0);
	show(msg, text, kb);
}

static void do_scan(void)
{
	int msg = begin("🔍 Ищу, около 10 секунд…");

	nodes_scan();
	show_nodes(msg, NULL);
}

/* Заряд и версия своих компаньонов. Номера узлов прежние, поэтому список показываем тот же. */
static void do_battery(void)
{
	int msg = begin("🔋 Подключаюсь к своим компаньонам, несколько секунд на каждый…");

	show_nodes(msg, nodes_ask());
}

/* Узел и скачанный файл известны: спросить подтверждение. */
static void ask_flash(int msg)
{
	const target_t *t = node_get(s_sel);
	const fw_info_t *fw = fw_store_get();
	board_match_t m = node_match(t);
	char name[64], info[128], text[960];
	cJSON *kb = NULL;

	node_describe(t, name, sizeof(name), info, sizeof(info));
	if (fw && fw->kind == FW_NRF_BOOT && m == BOARD_MATCH) {
		int n = snprintf(text, sizeof(text), "⚠️ Это загрузчик, а не прошивка. Сменить его в узле?\n\n📦 %s\n\n%s %s\n     %s\n\n",
				 fw->name, node_dot(t), name, info);

		node_boot_note(s_sel, text + n, sizeof(text) - n);
		kb = danger(row(kb, "⚠️ Сменить загрузчик", 'y', s_sel));
	} else if (fw && m != BOARD_MISMATCH) {
		snprintf(text, sizeof(text), "✅ Файл проверен. Залить?\n\n📦 %s\n\n%s %s\n     %s%s",
			 fw->name, node_dot(t), name, info,
			 m == BOARD_UNKNOWN ? "\n\n⚠️ Имя загрузчика незнакомое, плату проверить "
					      "не могу. Чужая прошивка не запустится."
			 : t->wifi ? "\n\nПлату проверю после подключения, перед заливкой."
			 : !node_ready(t) ? "\n\nПодключусь к узлу и сам отправлю start ota."
				   : "");
		kb = row(kb, "✅ Да, залить", 'y', s_sel);
		if (lib_ok() && !lib_has(fw->name, fw_store_size())) {
			kb = row(kb, "💾 Сохранить в память", 'K', 0);
		}
	} else {
		snprintf(text, sizeof(text), "⛔ %s\nне подходит узлу %s, заливать не буду.",
			 fw ? fw->name : "Файл", name);
	}
	kb = row(kb, "📥 Другая прошивка", 'p', s_sel);
	kb = row(kb, "Отмена", 'n', 0);
	show(msg, text, kb);
}

/* Узел выбран: спросить, откуда взять прошивку. */
static void do_pick(int i)
{
	const target_t *t = node_get(i);
	int msg = 0;

	if (!node_usable(t)) { /* компаньон: файл подбираем по плате, а её знает только он сам */
		msg = begin("🔗 Подключаюсь к узлу и узнаю плату, до полуминуты…");
		const char *err = nodes_learn(1u << i);

		if (err) {
			show(msg, err, row(row(NULL, "🔄 Ещё раз", 'p', i), "🔍 Поиск устройств", 's', 0));
			return;
		}
	}
	const fw_info_t *fw = fw_store_get();
	char name[64], info[128], text[384], label[128];
	cJSON *kb = NULL;

	s_sel = i;
	core_touch();
	node_describe(t, name, sizeof(name), info, sizeof(info));
	snprintf(text, sizeof(text), "%s %s\n     %s\n\nОткуда взять прошивку?", node_dot(t), name, info);
	if (fw && fw->kind != FW_SELF && node_match(t) != BOARD_MISMATCH) {
		const bool boot = fw->kind == FW_NRF_BOOT;

		snprintf(label, sizeof(label), "%s Уже скачан: %s", boot ? "⚠️" : "📦", fw->name);
		kb = row(kb, label, 'c', i);
		if (boot) {
			danger(kb);
		}
	}
	for (int k = 0; k < lib_count(); k++) {
		if (node_fits_name(t, lib_get(k)->name)) {
			kb = row(kb, "💾 Из памяти", 'm', i);
			break;
		}
	}
	kb = row(kb, "📥 Из последнего релиза", 'r', i);
	row(kb, "📎 Прислать файл", 'f', i);
	if (t->ble.dfu) {
		row(kb, "↩️ Вернуть без прошивки", 'b', i);
	}
	row(kb, "Отмена", 'n', 0);
	show(msg, text, kb);
}

/* Сохранённые прошивки, подходящие узлу. */
static void do_from_lib(int i)
{
	const target_t *t = node_get(i);
	char name[64], info[128], text[256], label[128], d[24];
	cJSON *kb = NULL;

	s_sel = i;
	core_touch();
	node_describe(t, name, sizeof(name), info, sizeof(info));
	for (int k = 0; k < lib_count(); k++) {
		if (node_fits_name(t, lib_get(k)->name)) {
			const bool boot = fw_boot_dfu(lib_get(k)->name);

			snprintf(label, sizeof(label), "%s%s%s", boot ? "⚠️ " : "", batch_src_date(k, d, false), lib_get(k)->name);
			kb = row(kb, label, 'l', k);
			if (boot) {
				danger(kb);
			}
		}
	}
	kb = row(kb, "⬅️ Назад", 'p', i);
	row(kb, "Отмена", 'n', 0);
	snprintf(text, sizeof(text), "💾 Какую прошивку залить в %s?", name);
	tg_send(text, kb);
}

/* Дальше файл придёт обычным сообщением: on_document() видит выбранный узел. */
static void ask_file(int i)
{
	const target_t *t = node_get(i);
	char name[64], info[128], text[384];

	s_sel = i;
	core_touch();
	node_describe(t, name, sizeof(name), info, sizeof(info));
	snprintf(text, sizeof(text), "📎 Жду файл для узла %s\n\nНужен %s", name,
		 t->wifi ? "…-update.bin" : "…-OTA-….zip или загрузчик …_bootloader-….zip");
	tg_send(text, row(row(NULL, "⬅️ Назад", 'p', i), "Отмена", 'n', 0));
}

/* Прошивки последнего релиза, подходящие узлу. */
static void do_release(int i)
{
	const target_t *t = node_get(i);
	char name[64], info[128], text[512], label[128], d[24];
	cJSON *kb = NULL;
	int found = 0;

	s_sel = i;
	core_touch();
	int msg = begin("🔍 Смотрю последний релиз…");
	const char *err = release_fetch();

	node_describe(t, name, sizeof(name), info, sizeof(info));
	for (int k = 0; !err && k < release_count(); k++) {
		const char *f = release_file(k)->name;
		char l[96];

		if (node_fits_name(t, f)) {
			fw_name_label(f, l, sizeof(l));
			snprintf(label, sizeof(label), "📥 %s%s", batch_src_date(BATCH_REL + k, d, false), l);
			kb = row(kb, label, 'd', k);
			found++;
		}
	}
	if (err) {
		snprintf(text, sizeof(text), "❌ Релиз не открылся: %s", err);
		kb = row(kb, "🔄 Ещё раз", 'r', i);
	} else if (found) {
		snprintf(text, sizeof(text), "📥 %s\n\nКакую прошивку залить в %s?%s", release_title(), name,
			 t->wifi ? "\n\n⚠️ Модель платы узнаю только при заливке. Чужую прошивку не залью." : "");
	} else {
		snprintf(text, sizeof(text), "📥 %s\n\n🤷 Для узла %s в релизе ничего нет.",
			 release_title(), name);
	}
	if (!found) {
		kb = row(kb, "📎 Прислать файл", 'f', i);
	}
	row(kb, "⬅️ Назад", 'p', i);
	row(kb, "Отмена", 'n', 0);
	show(msg, text, kb);
}

/* ---------- Заливка ---------- */

static void on_progress(int pct)
{
	char text[640];

	if (!s_progress_msg) {
		return;
	}
	if (pct < 0) {
		snprintf(text, sizeof(text), "%s%s", node_prefix(), node_stage(pct));
		tg_edit(s_progress_msg, text, NULL);
		return;
	}
	/* Правка сообщения останавливает заливку на секунду: не чаще раза в 10 с. */
	if (esp_timer_get_time() - s_progress_at < 10 * 1000000LL) {
		return;
	}
	snprintf(text, sizeof(text), "%s⏳ Заливаю… %d %%", node_prefix(), pct);
	if (!tg_edit(s_progress_msg, text, NULL)) {
		s_progress_msg = 0; /* связь пропала: ожидание тормозило бы заливку, дальше молча */
	}
	s_progress_at = esp_timer_get_time();
}

/* После WiFi OTA домашняя сеть поднимается не сразу. */
static void send_result(const char *text)
{
	for (int k = 0; k < 5; k++) {
		if (tg_send(text, row(NULL, "🔍 Поиск устройств", 's', 0))) {
			return;
		}
		vTaskDelay(pdMS_TO_TICKS(5000));
	}
	outbox_add(text); /* пришлём, когда вернётся связь */
}

/* Итоги, которые не дошли. Зовём, когда Telegram только что ответил. */
static void send_outbox(bool back)
{
	EXT_RAM_BSS_ATTR static char text[3600];
	static int tries;

	tries = back ? 0 : tries;
	if (!outbox_any() || !op_try(OP_SYS, 0)) {
		return; /* идёт работа с веб-страницы: пришлём после неё */
	}
	snprintf(text, sizeof(text), "📨 Связи не было, присылаю итог:\n\n%s", outbox_text());
	/* Опрос проходит, а сообщение нет: Telegram его не берёт, не повторяем вечно. */
	if (tg_send(text, row(NULL, "🔍 Поиск устройств", 's', 0)) || ++tries >= 5) {
		tries = 0;
		outbox_clear();
	}
	op_end();
}

/* sure - замену загрузчика подтвердили второй раз. */
static void do_flash(int i, bool sure)
{
	EXT_RAM_BSS_ATTR static char text[1536];
	const fw_info_t *fw = fw_store_get();

	if (node_match(node_get(i)) == BOARD_MISMATCH) {
		tg_send("Файл не подходит этому узлу", NULL);
		return;
	}
	if (fw->kind == FW_NRF_BOOT && !sure) {
		char name[64], info[128];

		s_sel = i;
		core_touch();
		node_describe(node_get(i), name, sizeof(name), info, sizeof(info));
		snprintf(text, sizeof(text), "⚠️⚠️ ВНИМАНИЕ: точно сменить загрузчик в %s?\n\n"
			 "Если узел в это время останется без питания, он может больше не включиться, и оживить его выйдет только "
			 "по проводу.\n\nПроверь, что он заряжен и рядом, и не трогай его до конца.", name);
		show(s_cb_msg, text, row(danger(row(NULL, "⚠️ Да, я уверен", 'G', i)), "Отмена", 'n', 0));
		return;
	}
	core_touch(); /* второе нажатие той же кнопки не сработает */
	s_sel = -1;
	s_progress_at = esp_timer_get_time();
	s_progress_msg = begin(node_get(i)->wifi
		? "⏳ Ухожу на точку узла. Минуту-другую меня не будет на связи."
		: "⏳ Подключаюсь по BLE…");
	node_flash(i, on_progress, text, sizeof(text));
	send_result(text);
}

static void do_leave(int i)
{
	char text[384];

	core_touch();
	s_sel = -1;
	s_progress_msg = begin("↩️ Подключаюсь к узлу…");
	node_leave(i, on_progress, text, sizeof(text));
	send_result(text);
}

/* ---------- Очередь ---------- */

static bool s_q_on[MAX_DEV], s_q_all; /* s_q_all - начали с «Прошить все» */
static int s_q_src[MAX_DEV];

static void show_queue(int msg)
{
	EXT_RAM_BSS_ATTR static char text[4096];
	char name[64], info[128], label[128], d[24];
	cJSON *kb = NULL;
	int on = 0, learn = 0, n = snprintf(text, sizeof(text), "%s\nЗалью по одному. "
				 "При первой ошибке остановлюсь, остальные не трону.\n",
				 s_q_all ? "🚀 Прошить все узлы" : "📋 Прошить несколько узлов");

	for (int i = 0; i < nodes_count() && n < (int)sizeof(text) - 600; i++) {
		const int src = s_q_src[i];

		node_describe(node_get(i), name, sizeof(name), info, sizeof(info));
		n += snprintf(text + n, sizeof(text) - n, "\n%s %d. %s%s%s\n     %s%s%s%s\n",
			      s_q_on[i] ? "☑️" : "▫️", i + 1, name, info[0] ? " · " : "", info,
			      src == BATCH_NONE ? "🤷 подходящей прошивки нет"
			      : src == BATCH_LEARN ? "📱 компаньон, плату узнаю после отметки"
			      : src == BATCH_ASK ? "❓ подходит несколько прошивок, выбери"
			      : src >= BATCH_REL ? "📥 " : "💾 ",
			      batch_src_date(src, d, false), src < 0 ? "" : batch_src_name(src),
			      src >= 0 && batch_has(i, src) ? " (уже стоит)" : "");
		if (src >= 0 || src == BATCH_LEARN) {
			snprintf(label, sizeof(label), "%s %d. %s", s_q_on[i] ? "☑️" : "▫️", i + 1, name);
			kb = row(kb, label, 'q', i);
		}
		if (src != BATCH_NONE && src != BATCH_LEARN) {
			snprintf(label, sizeof(label), "📦 Файл для %d. %s", i + 1, name);
			kb = row(kb, label, 'h', i);
		}
		on += s_q_on[i];
		learn += s_q_on[i] && src == BATCH_LEARN;
	}
	snprintf(text + n, sizeof(text) - n, "\n⚠️ Загрузчик не сообщает роль узла: проверь, что файл ей соответствует.");
	if (s_q_all && learn) {
		n = strlen(text);
		snprintf(text + n, sizeof(text) - n, "\n\n📱 Среди компаньонов могут быть соседские: лишние сними.");
	}
	if (learn) { /* сначала платы: файл узлу подбираем по ней */
		snprintf(label, sizeof(label), "🔗 Дальше: узнать платы (%d)", learn);
		kb = row(kb, label, 'v', 0);
	} else if (on) {
		snprintf(label, sizeof(label), "🚀 Прошить отмеченные: %d", on);
		kb = row(kb, label, 'Y', 0);
	}
	show(msg, text, row(kb, "Отмена", 'n', 0));
}

static void do_queue(bool all)
{
	int msg = 0;

	if (!release_count() && !net_local()) { /* без релиза выбор только из памяти */
		msg = begin("🔍 Смотрю последний релиз…");
		release_fetch();
	}
	core_touch();
	s_sel = -1;
	s_q_all = all;
	for (int i = 0; i < MAX_DEV; i++) {
		s_q_src[i] = i < nodes_count() ? batch_default(i) : BATCH_NONE;
		/* Компаньоны работают, и среди них бывают соседские: без «Прошить все» их отмечает человек. */
		s_q_on[i] = s_q_src[i] >= 0 ? (all || node_ready(node_get(i))) && !batch_has(i, s_q_src[i])
					    : all && s_q_src[i] == BATCH_LEARN;
	}
	show_queue(msg);
}

/* Узнать платы отмеченных компаньонов и подобрать им файлы. */
static void learn_queue(void)
{
	uint32_t mask = 0;

	for (int i = 0; i < nodes_count(); i++) {
		mask |= s_q_on[i] && s_q_src[i] == BATCH_LEARN ? 1u << i : 0;
	}
	core_touch(); /* второе нажатие той же кнопки не сработает */
	int msg = begin("🔗 Подключаюсь к отмеченным узлам, до полуминуты на каждый…");
	const char *err = nodes_learn(mask);

	for (int i = 0; i < nodes_count(); i++) {
		if (mask & 1u << i) {
			s_q_src[i] = batch_default(i);
			s_q_on[i] = s_q_src[i] >= 0 && !(s_q_all && batch_has(i, s_q_src[i]));
		}
	}
	if (err) {
		tg_send(err, NULL);
	}
	show_queue(err ? 0 : msg);
}

/* Файлы на выбор для узла очереди. */
static void show_queue_files(int i)
{
	char name[64], info[128], text[384], label[128], l[96], d[24];
	cJSON *kb = NULL;

	node_describe(node_get(i), name, sizeof(name), info, sizeof(info));
	for (int k = 0; k < lib_count(); k++) {
		if (batch_src_ok(i, k) && !fw_boot_dfu(lib_get(k)->name)) { /* загрузчики - только по одному */
			snprintf(label, sizeof(label), "💾 %s%s", batch_src_date(k, d, false), lib_get(k)->name);
			kb = row(kb, label, 'J', i * 1000 + k);
		}
	}
	for (int k = 0; k < release_count(); k++) {
		if (batch_src_ok(i, BATCH_REL + k)) {
			fw_name_label(release_file(k)->name, l, sizeof(l));
			snprintf(label, sizeof(label), "📥 %s%s", batch_src_date(BATCH_REL + k, d, false), l);
			kb = row(kb, label, 'J', i * 1000 + BATCH_REL + k);
		}
	}
	snprintf(text, sizeof(text), "Какую прошивку залить в %s (%s)?\n\n💾 из памяти, 📥 из релиза", name, info);
	show(s_cb_msg, text, row(kb, "⬅️ Назад", 'j', 0));
}

static void on_batch(const char *text)
{
	if (!s_progress_msg || !tg_edit(s_progress_msg, text, NULL)) {
		s_progress_msg = tg_send(text, NULL);
	}
	s_progress_at = esp_timer_get_time();
}

/* arch - кнопка под итогом архива: узлы и файлы в нём уже названы, прошиваем без вопросов. */
static void run_queue(bool arch)
{
	EXT_RAM_BSS_ATTR static char text[1536];
	const char *err = NULL;

	if (arch) {
		err = intake_queue();
	} else {
		batch_clear();
	}
	for (int i = 0; !arch && !err && i < nodes_count(); i++) {
		err = s_q_on[i] ? batch_add(i, s_q_src[i]) : NULL;
	}
	if (err || !batch_count()) {
		tg_send(err ? err : "Отметь хотя бы один узел", NULL);
		return;
	}
	core_touch(); /* второе нажатие той же кнопки не сработает */
	s_progress_msg = 0;
	batch_run(on_progress, on_batch, text, sizeof(text));
	core_touch();
	send_result(text);
}

/* Кнопки очереди. false - кнопка не отсюда. */
static bool on_queue_button(char act, int i)
{
	const int node = act == 'J' ? i / 1000 : i;

	if (!strchr("QaUqhJjYv", act)) {
		return false;
	}
	if (act == 'Q' || act == 'a') {
		do_queue(act == 'a');
	} else if (act == 'j') {
		show_queue(s_cb_msg);
	} else if (act == 'Y' || act == 'U') {
		run_queue(act == 'U');
	} else if (act == 'v') {
		learn_queue();
	} else if (i >= 0 && node < nodes_count()) {
		if (act == 'h') {
			show_queue_files(node);
			return true;
		}
		if (act == 'q') {
			s_q_on[node] = !s_q_on[node] && (s_q_src[node] >= 0 || s_q_src[node] == BATCH_LEARN);
		} else if (batch_src_ok(node, i % 1000)) {
			s_q_src[node] = i % 1000;
			s_q_on[node] = true;
		}
		show_queue(s_cb_msg);
	}
	return true;
}

/* ---------- Журнал ---------- */

static void do_log(void)
{
	EXT_RAM_BSS_ATTR static char text[4096];
	char name[96], age[40];
	int n = snprintf(text, sizeof(text), "📒 Журнал прошивок\n"), old = 0;
	cJSON *kb = NULL;

	if (!jrn_count()) {
		tg_send("📒 Журнал пуст\n\nЗдесь появятся узлы, которые я прошью: когда, какой файл и чем "
			"кончилось.", NULL);
		return;
	}
	/* Предел Telegram - 4096 знаков. Байтов не меньше, чем знаков: считаем по ним. */
	n += snprintf(text + n, sizeof(text) - n, "\n📡 Что стоит на узлах\n\n");
	for (int i = 0; i < jrn_count() && n < 1900; i++) {
		const jrn_t *j = jrn_get(i);

		if (!jrn_is_last(i)) {
			continue;
		}
		const bool other = jrn_other_build(j) != NULL;

		jrn_name(j, name, sizeof(name));
		n += snprintf(text + n, sizeof(text) - n, "%s %s\n     %s\n", !j->ok ? "❌" : other ? "🆕" : "✅",
			      name, j->ok ? j->file : "последняя прошивка не удалась");
		old += other;
	}
	if (old) {
		n += snprintf(text + n, sizeof(text) - n, "\n🆕 в последнем релизе другая сборка\n");
	}
	n += snprintf(text + n, sizeof(text) - n, "\n🕘 Последние прошивки\n\n");
	for (int i = 0; i < jrn_count() && i < 10 && n < 3500; i++) {
		const jrn_t *j = jrn_get(i);

		jrn_name(j, name, sizeof(name));
		jrn_age(j->when, age, sizeof(age));
		n += snprintf(text + n, sizeof(text) - n, "%s %s, %s\n     %s%s%s\n", j->ok ? "✅" : "❌", name, age,
			      j->file, j->err[0] ? "\n     " : "", j->err);
	}
	snprintf(text + n, sizeof(text) - n, "\nЗнаю только о том, что прошивал сам.");
	if (old && !net_local()) {
		kb = row(NULL, "📥 Сохранить весь релиз", 'A', 0);
	}
	tg_send(text, kb);
}

static void do_self_update(void)
{
	const char *err = core_self_update();

	tg_send(err ? err : "Обновился, перезагружаюсь. Если новая версия не выйдет на связь, "
			    "вернусь на старую.", NULL);
	if (!err) {
		esp_restart();
	}
}

/* ---------- Входящие ---------- */

/* Файл скачан (или нет, тогда err): проверить и предложить следующий шаг. */
static void file_checked(int msg, const char *err)
{
	char text[512];

	if (err) {
		snprintf(text, sizeof(text), "❌ %s", err);
		show(msg, text, s_sel >= 0 ? row(NULL, "🔄 Выбрать снова", 'p', s_sel) : NULL);
		return;
	}
	const fw_info_t *fw = fw_store_get();

	if (fw->kind == FW_SELF) {
		show(msg, "Это прошивка для меня самого. Обновиться?",
			row(row(NULL, "✅ Обновиться", 'u', 0), "Отмена", 'n', 0));
		return;
	}
	if (s_sel >= 0) {
		ask_flash(msg);
		return;
	}
	snprintf(text, sizeof(text),
		 "%s: %s\nПлата: %s, %u КБ\n\nТеперь нажми «Поиск устройств» и выбери узел. Репитеру сначала отправь start ota.",
		 fw->kind == FW_NRF_BOOT ? "⚠️ Это загрузчик, файл проверен" : "✅ Файл проверен",
		 fw->name, fw->board, (unsigned)(fw->img_size / 1024));
	cJSON *kb = row(NULL, "🔍 Поиск устройств", 's', 0);

	if (lib_ok() && !lib_has(fw->name, fw_store_size())) {
		row(kb, "💾 Сохранить в память", 'K', 0);
	}
	show(msg, text, kb);
}

static void file_ready(int msg, const char *name, const char *err)
{
	file_checked(msg, core_file_done(name, err));
}

static void on_document(cJSON *doc)
{
	const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(doc, "file_name"));
	const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(doc, "file_id"));
	cJSON *size = cJSON_GetObjectItem(doc, "file_size");

	if (!name || !id || !cJSON_IsNumber(size) || size->valuedouble < 1 ||
	    size->valuedouble > INTAKE_MAX) {
		tg_send("Не могу принять этот файл: предел 2 МБ, а для архива с прошивками 20 МБ", NULL);
		return;
	}
	core_touch();
	int msg = begin("⬇️ Скачиваю…");
	op_status(-1, "⬇️ Скачиваю %s…", name);

	led_set(LED_DOWNLOAD);
	intake_begin(name, (uint32_t)size->valuedouble, false); /* Telegram может не отдать файл: прошлый архив забываем */
	const char *err = tg_download(id, (uint32_t)size->valuedouble, name);

	if (intake_archive()) { /* прошивки уже в памяти */
		EXT_RAM_BSS_ATTR static char text[1536];

		intake_done(err, text, sizeof(text));
		const int plans = intake_plans();
		char label[64];
		cJSON *kb = NULL;

		if (plans) { /* узлы уже найдены: предлагаем сразу */
			snprintf(label, sizeof(label), "🚀 Прошить найденные узлы: %d", plans);
			kb = row(kb, label, 'U', 0);
		}
		kb = row(kb, "💾 К списку", 'F', 0);

		show(msg, text, s_sel >= 0 ? row(kb, "⬅️ К узлу", 'p', s_sel) : kb);
		return;
	}
	file_ready(msg, name, err);
}

/* ---------- Прошивки из релиза ---------- */

static void do_release_file(int i)
{
	if (s_sel < 0 || i < 0 || i >= release_count()) {
		return;
	}
	const rel_file_t *f = release_file(i);
	char text[192];

	core_touch();
	snprintf(text, sizeof(text), "⬇️ Скачиваю %s…", f->name);
	int msg = begin(text);

	file_checked(msg, lib_fetch_release(i));
	if (lib_note()[0]) {
		tg_send(lib_note() + 2, NULL); /* без пустой строки в начале */
	}
}

/* ---------- Память прошивок ---------- */

static void do_files(void)
{
	EXT_RAM_BSS_ATTR static char text[3600];
	char sum[96], d[24];
	cJSON *kb = NULL;

	if (!lib_ok()) {
		tg_send("Память прошивок недоступна", NULL);
		return;
	}
	core_touch();
	lib_summary(sum, sizeof(sum));
	int n = snprintf(text, sizeof(text), "💾 Прошивки в памяти\n%s\n\n", sum);

	for (int i = 0; i < lib_count(); i++) {
		const lib_file_t *f = lib_get(i);

		if (n > (int)sizeof(text) - 400) {
			n += snprintf(text + n, sizeof(text) - n, "…и ещё %d\n", lib_count() - i);
			break;
		}
		n += snprintf(text + n, sizeof(text) - n, "%d. %s%s%s%s, %u КБ\n", i + 1,
			      fw_boot_dfu(f->name) ? "⚠️ " : f->star ? "⭐ " : "",
			      f->rel ? "📥 " : "", batch_src_date(i, d, false), f->name, (unsigned)(f->size / 1024));
	}
	snprintf(text + n, sizeof(text) - n, "\nСвой файл: пришли его сюда и нажми «Сохранить в память». Архив с прошивками (zoo.zip) сохраню сразу весь.\n"
		 "⭐ этот файл зальёт кнопка " BOARD_BTN " на плате, один на каждую модель.\n"
		 "📥 скачан из релиза: новая сборка заменит его сама.\n"
		 "⚠️ загрузчик: ставится только вручную, по одному узлу.");
	kb = row(kb, "📥 Сохранить весь релиз", 'A', 0);
	row(kb, "📥 Выбрать из релиза", 'R', 0);
	if (lib_count()) {
		row(kb, "⭐ Для кнопки " BOARD_BTN "…", 'Z', 0);
		row(kb, "🗑 Удалить…", 'D', 0);
	}
	tg_send(text, kb);
}

static int s_lib_msg;

static void on_lib(const char *text)
{
	tg_edit(s_lib_msg, text, NULL);
}

static cJSON *files_kb(void) { return row(NULL, "💾 К списку", 'F', 0); }

static void do_save_all(void)
{
	char text[640];

	core_touch();
	s_lib_msg = begin("🔍 Смотрю последний релиз…");
	lib_save_all(on_lib, text, sizeof(text));
	show(s_lib_msg, text, files_kb());
}

/* Файлы релиза для сохранения, без привязки к узлу. */
static void do_release_lib(void)
{
	int msg = begin("🔍 Смотрю последний релиз…");
	const char *err = release_fetch();
	char text[256], label[128], l[96], d[24];
	cJSON *kb = NULL;

	core_touch();
	for (int k = 0; !err && k < release_count(); k++) {
		const rel_file_t *f = release_file(k);

		fw_name_label(f->name, l, sizeof(l));
		snprintf(label, sizeof(label), "%s %s%s", lib_has(f->name, f->size) ? "✅" : "💾",
			 batch_src_date(BATCH_REL + k, d, false), l);
		kb = row(kb, label, 'S', k);
	}
	kb = row(kb, "💾 К списку", 'F', 0);
	snprintf(text, sizeof(text), "%s %s%s", err ? "❌" : "📥", err ? err : release_title(),
		 err ? "" : "\n\nЧто сохранить в память? ✅ уже есть");
	show(msg, text, kb);
}

static void do_save_one(int k)
{
	const rel_file_t *f = release_file(k);
	char text[448];

	core_touch();
	if (lib_has(f->name, f->size)) {
		tg_send("✅ Эта прошивка уже в памяти", files_kb());
		return;
	}
	snprintf(text, sizeof(text), "⬇️ Сохраняю в память %s…", f->name);
	int msg = begin(text);
	const char *err = lib_save_release(k);

	snprintf(text, sizeof(text), "%s %s%s%s%s", err ? "❌" : "💾 Сохранено:", f->name, err ? ": " : "",
		 err ? err : "", lib_note());
	show(msg, text, files_kb());
}

static void do_delete_list(void)
{
	cJSON *kb = NULL;

	core_touch();
	for (int i = 0; i < lib_count(); i++) {
		char label[128], d[24];

		snprintf(label, sizeof(label), "🗑 %s%s%s", fw_boot_dfu(lib_get(i)->name) ? "⚠️ " : "",
			 batch_src_date(i, d, false), lib_get(i)->name);
		kb = row(kb, label, 'X', i);
	}
	if (lib_count() > 1) {
		kb = row(kb, "🗑 Удалить все", 'x', 0);
	}
	tg_send("Какую прошивку удалить из памяти?", row(kb, "Отмена", 'n', 0));
}

static void ask_delete_all(void)
{
	char text[160];

	core_touch();
	snprintf(text, sizeof(text), "Удалить из памяти все прошивки: %d?\n\nСвои файлы и отмеченные ⭐ тоже. Журнал останется.",
		 lib_count());
	show(s_cb_msg, text, row(row(NULL, "🗑 Да, удалить все", 'W', 0), "Отмена", 'n', 0));
}

static void do_star_list(void)
{
	cJSON *kb = NULL;

	core_touch();
	for (int i = 0; i < lib_count(); i++) {
		char label[128], d[24];

		if (fw_boot_dfu(lib_get(i)->name)) {
			continue;
		}
		snprintf(label, sizeof(label), "%s %s%s", lib_get(i)->star ? "⭐" : "☆", batch_src_date(i, d, false),
			 lib_get(i)->name);
		kb = row(kb, label, 'z', i);
	}
	tg_send("Какой файл заливать по кнопке " BOARD_BTN "?\nОтмеченный ⭐ - один на каждую модель платы.",
		row(kb, "💾 К списку", 'F', 0));
}

/* Кнопки памяти. false - кнопка не отсюда. */
static bool on_lib_button(char act, int i)
{
	const char *err;

	switch (act) {
	case 'F': do_files(); return true;
	case 'A': do_save_all(); return true;
	case 'R': do_release_lib(); return true;
	case 'D': do_delete_list(); return true;
	case 'Z': do_star_list(); return true;
	case 'z':
		if (i >= 0 && i < lib_count()) {
			err = lib_star(i);
			if (err) {
				tg_send(err, NULL);
			}
			do_star_list();
		}
		return true;
	case 'S':
		if (i >= 0 && i < release_count()) {
			do_save_one(i);
		}
		return true;
	case 'X':
		if (i >= 0 && i < lib_count()) {
			err = lib_delete(i);
			tg_send(err ? err : "🗑 Удалил", files_kb());
		}
		return true;
	case 'x':
		if (lib_count()) {
			ask_delete_all();
		}
		return true;
	case 'W':
		err = lib_delete_all();
		show(s_cb_msg, err ? err : "🗑 Удалил все прошивки из памяти", files_kb());
		return true;
	case 'l':
		if (s_sel >= 0 && i >= 0 && i < lib_count()) {
			core_touch();
			int msg = begin("💾 Достаю из памяти…");

			err = lib_load(i);
			file_checked(msg, err);
		}
		return true;
	case 'K':
		err = lib_save_current();
		if (s_sel >= 0 && !err) {
			ask_flash(0); /* узел уже выбран: продолжаем с тем же файлом */
		} else {
			tg_send(err ? err : "💾 Сохранил в память", files_kb());
		}
		return true;
	}
	return false;
}

/* ---------- Своя новая версия ---------- */

static void do_check(void)
{
	int msg = begin("🔍 Проверяю обновления…");
	const char *err = self_check(), *cur = esp_app_get_description()->version;
	char text[192];
	cJSON *kb = NULL;

	core_touch();
	if (err) {
		snprintf(text, sizeof(text), "❌ %s\nСейчас стоит версия %s", err, cur);
	} else if (self_new()[0]) {
		snprintf(text, sizeof(text), "🆕 Вышла версия обновлятора %s\nСейчас стоит %s", self_new(), cur);
		kb = row(row(NULL, "⬆️ Обновить", 'g', 0), "Отмена", 'n', 0);
	} else {
		snprintf(text, sizeof(text), "✅ Стоит последняя версия, %s", cur);
	}
	show(msg, text, kb);
}

static void do_self_release(void)
{
	char text[160];

	if (!self_new()[0]) { /* кнопка из старого сообщения: версия уже стоит или забыта */
		do_check();
		return;
	}
	core_touch();
	snprintf(text, sizeof(text), "⬇️ Обновляюсь до версии %s…", self_new());
	int msg = begin(text);
	const char *err = core_self_release();

	if (err) {
		snprintf(text, sizeof(text), "❌ %s", err);
		show(msg, text, NULL);
		return;
	}
	tg_edit(msg, "✅ Обновился, перезагружаюсь. Если новая версия не выйдет на связь, вернусь на старую.",
		NULL);
	esp_restart();
}

/* ---------- Смена настроек из чата ---------- */

static void ask_setup(void)
{
	core_touch();
	cJSON *kb = row(NULL, "⚙️ Открыть настройку", 'o', 0);

	row(kb, "🗑 Стереть и открыть", 'e', 0);
	row(kb, "🧹 Стереть всё…", 'E', 0);
	row(kb, "Отмена", 'n', 0);
	tg_send("🔧 Настройка\n\n"
		"Сначала прочитай, потом жми кнопку: после неё я отключусь от Telegram.\n\n"
		"Как подключиться:\n"
		"1️⃣ Будь рядом с платой, скопируй токен бота, если меняешь его\n"
		"2️⃣ Нажми кнопку ниже и подожди, пока " BOARD_SETUP_SIGN "\n"
		"3️⃣ В настройках WiFi телефона выбери сеть " PORTAL_SSID ". Пароль: тот, что ты задал для сетей платы, сначала это " AP_PASS_DEFAULT "\n"
		"4️⃣ Страница откроется сама. Если нет, набери в браузере http://192.168.4.1\n"
		"5️⃣ Найди свою сеть, впиши данные и нажми «Сохранить и подключиться»\n"
		"6️⃣ Верни телефон в обычный WiFi и жди «🟢 Обновлятор на связи»\n\n"
		"⚙️ Открыть настройку: прежние данные останутся. Без изменений вернусь сам "
		"через 10 минут.\n\n"
		"🗑 Стереть и открыть: удалю WiFi, токен, Telegram ID, пароли, PIN и ключ Gemini. Пароль сети станет " AP_PASS_DEFAULT ". Без новой настройки "
		"рядом с платой уже не вернусь.", kb);
}

static void do_setup(bool erase)
{
	core_touch();
	if (erase && cfg_erase() != ESP_OK) {
		tg_send("❌ Не получилось стереть настройки", NULL);
		return;
	}
	if (!erase) {
		cfg_request_portal("");
	}
	led_set(LED_SETUP);
	tg_send(erase ? "🗑 Стёр, отключаюсь. Подключайся к сети " PORTAL_SSID ", пароль " AP_PASS_DEFAULT "."
		      : "⚙️ Отключаюсь. Подключайся к сети " PORTAL_SSID ", шаги выше.", NULL);
	esp_restart();
}

static void ask_wipe(void)
{
	core_touch();
	tg_send("🧹 Стереть всё?\n\n"
		"Удалю настройки, пароли, ключ Gemini, все прошивки в памяти, журнал и подписи узлов. "
		"Вернуть их будет нельзя.\n\n"
		"Останется только прошивка обновлятора. Плата откроет сеть " PORTAL_SSID " и будет ждать "
		"новую настройку рядом с собой.",
		row(row(NULL, "🧹 Да, стереть всё", 'T', 0), "Отмена", 'n', 0));
}

static void do_wipe(void)
{
	char text[256];

	core_touch();
	int msg = begin("🧹 Стираю всё, это займёт до минуты. Не выключай плату…");
	const char *err = lib_wipe();

	if (!err && cfg_erase() != ESP_OK) {
		err = "Не получилось стереть настройки";
	}
	if (err) {
		snprintf(text, sizeof(text), "❌ %s", err);
		show(msg, text, NULL);
		return;
	}
	show(msg, "🧹 Всё стёрто, отключаюсь. Для новой настройки подключись к сети " PORTAL_SSID ", пароль " AP_PASS_DEFAULT ".", NULL);
	led_set(LED_SETUP);
	cfg_wipe_flash(); /* последним: до этого места подключение ещё нужно */
	esp_restart();
}

static void ask_reboot(void)
{
	core_touch();
	tg_send("🔄 Перезагрузить обновлятор?\n\nНапишу, когда снова буду на связи.",
		row(row(NULL, "🔄 Да, перезагрузить", 'B', 0), "Отмена", 'n', 0));
}

static void do_reboot(void)
{
	core_touch();
	chat_flush(5000); /* итог дела со страницы или экрана мог ещё не уйти */
	tg_send("🔄 Перезагружаюсь…", NULL);
#if CONFIG_ZU_BOARD_STICKS3
	display_bye(BYE_REBOOT);
	vTaskDelay(pdMS_TO_TICKS(10000)); /* экран не завёлся - перезагрузимся сами */
#endif
	esp_restart();
}

#if CONFIG_ZU_BOARD_STICKS3
static void ask_off(void)
{
	core_touch();
	tg_send("⏻ Выключить обновлятор?\n\n⚠️ Отсюда его уже не включить: только кнопкой питания на самом Stick.",
		row(row(NULL, "⏻ Да, выключить", 'O', 0), "Отмена", 'n', 0));
}

static void do_off(void)
{
	char up[32], text[160];

	core_touch();
	chat_flush(5000);
	ui_uptime(up, sizeof(up), esp_timer_get_time() / 1000000);
	snprintf(text, sizeof(text), "⏻ Выключаюсь. Включить: кнопкой питания\n\n⏱ Проработал %s", up);
	tg_send(text, NULL);
	display_bye(BYE_OFF);
	vTaskDelay(pdMS_TO_TICKS(15000));
	tg_send("❌ Не получилось выключиться: экран не отвечает", NULL);
}
#endif

/* Вопрос по документации. Кнопки прежних сообщений остаются рабочими. */
static void do_ask(const char *question)
{
	EXT_RAM_BSS_ATTR static char answer[9000];
	char text[256];
	int msg = begin("🧠 Читаю документацию…");

	op_status(-1, "🧠 Отвечаю на вопрос в Telegram…");
	const char *err = ai_ask(question, answer, sizeof(answer));

	if (err) {
		snprintf(text, sizeof(text), "❌ %s", err);
	}
	show(msg, err ? text : answer, NULL);
}

/* Состояние помощника и кнопка, которая его переключает. */
static void show_ai(int msg)
{
	core_touch();
	if (!cfg()->ai_key[0]) {
		show(msg, "🧠 ИИ-помощник: нет ключа\n\nОтвечает на вопросы о ZephCore по документации. "
			  "Нужен бесплатный ключ Gemini: aistudio.google.com/apikey\n\nСоздай его, "
			  "отправь /setup, на странице настройки включи «ИИ-помощник» и впиши ключ.",
		     row(NULL, "⚙️ К настройке", 'w', 0));
		return;
	}
	const bool on = cfg_ai();

	show(msg, on ? "🧠 ИИ-помощник включён\n\nНапиши вопрос о ZephCore обычным сообщением."
		     : "🧠 ИИ-помощник выключен\n\nКлюч сохранён, вопросы в Google не отправляются.",
	     row(NULL, on ? "Выключить" : "Включить", 'i', !on));
}

#if !CONFIG_ZU_BOARD_STICKS3
static void show_led(void)
{
	const bool on = cfg()->led;

	core_touch();
	show(0, on ? "💡 Светодиод включён\n\n" BOARD_LED_NOTE : "💡 Светодиод выключен\n\n" BOARD_LED_NOTE,
	     row(NULL, on ? "Выключить" : "Включить", 'L', !on));
}
#endif

static void on_text(const char *t)
{
	char text[2560];

	if (strcmp(t, "/scan") == 0) {
		do_scan();
	} else if (strcmp(t, "/files") == 0) {
		do_files();
	} else if (strcmp(t, "/log") == 0) {
		do_log();
	} else if (strcmp(t, "/update") == 0) {
		do_check();
	} else if (strcmp(t, "/setup") == 0) {
		ask_setup();
#if !CONFIG_ZU_BOARD_STICKS3
	} else if (strcmp(t, "/led") == 0) {
		show_led();
#endif
	} else if (strcmp(t, "/reboot") == 0) {
		ask_reboot();
#if CONFIG_ZU_BOARD_STICKS3
	} else if (strcmp(t, "/poweroff") == 0) {
		ask_off();
#endif
	} else if (strcmp(t, "/name") == 0 || strncmp(t, "/name ", 6) == 0) {
		set_alias(t + 5);
	} else if (strcmp(t, "/ai") == 0) {
		show_ai(0);
	} else if (t[0] != '/' && cfg_ai()) {
		do_ask(t);
	} else {
		const fw_info_t *fw = fw_store_get();
		char web[96] = "выключена, включить: /setup";

		if (cfg()->web) {
			web_address(web, sizeof(web));
		}
		snprintf(text, sizeof(text),
			 "📡 Обновлятор ZephCore\nby ShadoW\n\n"
			 "Обновляю узлы ZephCore по воздуху\n\n"
			 "Как обновить узел:\n"
			 "1️⃣ Репитеру отправь start ota, компаньон просто отключи от телефона\n"
			 "2️⃣ Нажми «Поиск устройств» и выбери узел\n"
			 "3️⃣ Возьми прошивку из памяти, из релиза или пришли файл:\n"
			 "      • nRF52: …-OTA-….zip\n"
			 "      • ESP32-репитер: …-update.bin\n"
			 "      • загрузчик nRF52: …_bootloader-….zip ⚠️\n\n"
			 "🏷 Подписать узел из списка:\n"
			 "      /name 2 Репитер балкон\n\n"
			 "🔧 Сменить WiFi, бота или пароль: /setup\n"
			 "💾 Прошивки в памяти: /files\n"
			 "📒 Журнал прошивок: /log\n"
			 "⬆️ Обновить сам обновлятор: /update\n"
#if !CONFIG_ZU_BOARD_STICKS3
			 "💡 Светодиод: /led\n"
#endif
			 "🔄 Перезагрузить: /reboot\n"
#if CONFIG_ZU_BOARD_STICKS3
			 "⏻ Выключить: /poweroff\n"
#endif
			 "\n"
			 "🧠 %s\n\n"
			 "⚠️ Узлам на nRF52 нужен загрузчик OTAFIX. Со штатным обновление "
			 "по воздуху может не сработать. Поставь его заранее по USB, "
			 "строго для своей платы.\n\n"
			 "🌐 Веб-страница: %s\n"
			 "📦 Файл: %s\n"
			 "⚙️ v.%s",
			 cfg_ai() ? "Вопрос о ZephCore напиши обычным сообщением, отвечу по документации"
				  : "ИИ-помощник выключен, включить: /ai",
			 web, fw ? fw->name : "ещё не выбран", esp_app_get_description()->version);
		cJSON *kb = row(NULL, "🔍 Поиск устройств", 's', 0);

		link_row(kb, "🧰 Загрузчики OTAFIX", OTAFIX_URL);
		link_row(kb, "🧰 Загрузчик для ThinkNode M8", OTAFIX_M8_URL);
		tg_send(text, kb);
	}
}

static void on_callback(cJSON *cb)
{
	const char *data = cJSON_GetStringValue(cJSON_GetObjectItem(cb, "data"));
	const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(cb, "id"));
	cJSON *mid = cJSON_GetObjectItem(cJSON_GetObjectItem(cb, "message"), "message_id");
	unsigned long nonce = 0;
	char act = 0;
	int i = -1;

	bool ok = data && sscanf(data, "%c:%lx:%d", &act, &nonce, &i) == 3 &&
		  (nonce == core_gen() || (act && strchr("sgARFH", act))); /* эти без номеров, действуют всегда */

	if (id) {
		cJSON *b = cJSON_CreateObject(), *root;

		cJSON_AddStringToObject(b, "callback_query_id", id);
		if (!ok) {
			cJSON_AddStringToObject(b, "text", "Кнопка устарела, поищи заново");
		}
		tg_call("answerCallbackQuery", b, 10000, &root);
		cJSON_Delete(root);
	}
	if (!ok) {
		return;
	}
	s_cb_msg = cJSON_IsNumber(mid) ? mid->valueint : 0;
	if (act == 's') {
		do_scan();
	} else if (act == 'z') {
		do_battery();
	} else if (act == 'd') {
		do_release_file(i);
	} else if (on_queue_button(act, i) || on_lib_button(act, i)) {
		return;
	} else if (act == 'H') {
		do_log();
	} else if (act == 'g') {
		do_self_release();
	} else if (act == 'w') {
		ask_setup();
	} else if (act == 'i') {
		if (cfg_set_ai(i == 1) != ESP_OK) {
			tg_send("❌ Не сохранилось", NULL);
		}
		show_ai(0);
#if !CONFIG_ZU_BOARD_STICKS3
	} else if (act == 'L') {
		if (cfg_set_led(i == 1) != ESP_OK) {
			tg_send("❌ Не сохранилось", NULL);
		}
		show_led();
#endif
	} else if (act == 'u') {
		do_self_update();
	} else if (act == 'o' || act == 'e') {
		do_setup(act == 'e');
	} else if (act == 'B') {
		do_reboot();
#if CONFIG_ZU_BOARD_STICKS3
	} else if (act == 'O') {
		do_off();
#endif
	} else if (act == 'E') {
		ask_wipe();
	} else if (act == 'T') {
		do_wipe();
	} else if (act == 'n') {
		core_touch();
		s_sel = -1;
		tg_send("Отменил", NULL);
	} else if (i >= 0 && i < nodes_count()) {
		switch (act) {
		case 'p': do_pick(i); break;
		case 'r': do_release(i); break;
		case 'm': do_from_lib(i); break;
		case 'f': ask_file(i); break;
		case 'c':
			s_sel = i;
			core_touch();
			ask_flash(0);
			break;
		case 'y': do_flash(i, false); break;
		case 'G': do_flash(i, true); break;
		case 'b': do_leave(i); break;
		}
	}
}

static bool from_admin(cJSON *obj)
{
	cJSON *id = cJSON_GetObjectItem(cJSON_GetObjectItem(obj, "from"), "id");

	return cJSON_IsNumber(id) && (long long)id->valuedouble == cfg()->admin;
}

/* Новые настройки не подошли: назад на страницу настройки, с причиной. Проверенные ранее
 * настройки сюда не попадают, иначе выключенный роутер открывал бы точку. */
static void check_first_try(int64_t started)
{
	const char *why = NULL;
	int st = tg_last_status(), r = net_last_reason();

	if (cfg()->verified) {
		return;
	}
	if (cfg()->tg && (st == 401 || st == 404)) {
		why = "Telegram не принял токен бота, проверь его";
	} else if (esp_timer_get_time() - started > FIRST_TRY_US) {
		if (cfg()->web && net_was_up()) {
			/* Страница работает, значит WiFi верный. Telegram подождём. */
			cfg_set_verified();
			return;
		}
		if (st == 409) {
			why = "Этого бота уже использует другая плата или программа. Создай отдельного";
		} else if (net_wait(0)) {
			why = "WiFi подключился, но Telegram не отвечает. Проверь интернет";
		} else if (r == WIFI_REASON_NO_AP_FOUND) {
			why = "Сеть WiFi не найдена. Проверь имя и что она работает на 2,4 ГГц";
		} else {
			why = "Не удалось подключиться к WiFi. Скорее всего, неверный пароль";
		}
	}
	if (why) {
		ESP_LOGW(TAG, "%s", why);
		cfg_request_portal(why);
		esp_restart();
	}
}

/* BOOT: 3 секунды - автопрошивка, 10 секунд - стереть настройки и открыть настройку.
 * Короче 3 секунд - ничего. Действуем при отпускании: с зажатой BOOT чип
 * после перезагрузки ушёл бы в режим прошивки. */
static void button_task(void *arg)
{
	const int STEP = 50;

	for (;; vTaskDelay(pdMS_TO_TICKS(STEP))) {
		int ms = 0;
		bool wipe = false;

		while (gpio_get_level(BOOT_BUTTON) == 0) {
			vTaskDelay(pdMS_TO_TICKS(STEP));
			ms += STEP;
			/* Занят - не отвечаем: видно, что кнопка сейчас не действует. */
			if (op_active() && !wipe) {
				led_hold(HOLD_NONE);
				continue;
			}
			if (ms < 10000) {
				led_hold(ms < 3000 ? HOLD_PRESSED : HOLD_AUTO);
			}
			/* Замок: пока держат кнопку, заливка уже не начнётся. */
			if (ms >= 10000 && !wipe && op_try(OP_BTN, 0)) {
				wipe = true;
				led_hold(HOLD_WIPE);
			}
		}
		if (!wipe) {
			led_hold(HOLD_NONE);
		}
		if (ms >= 3000 && ms < 10000) {
			ESP_LOGI(TAG, "кнопка: автопрошивка%s", web_auto_flash() ? "" : ", но я занят");
		} else if (wipe && cfg_erase() == ESP_OK) {
			ESP_LOGW(TAG, "кнопка: настройки стёрты");
			esp_restart();
		} else if (wipe) {
			led_hold(HOLD_NONE);
			led_set(LED_ERROR);
			op_end();
		}
	}
}

/* Список команд для кнопки «Меню». Виден только в чате с админом. */
static void set_commands(void)
{
	static const struct { const char *cmd, *text; } CMDS[] = {
		{ "start", "📡 Справка" },
		{ "scan", "🔍 Поиск устройств и обновление" },
		{ "name", "🏷 Подписать узел: /name 2 Репитер балкон" },
		{ "files", "💾 Прошивки в памяти" },
		{ "log", "📒 Журнал: что и когда прошито" },
		{ "ai", "🧠 ИИ-помощник: включить или выключить" },
#if !CONFIG_ZU_BOARD_STICKS3
		{ "led", "💡 Светодиод: включить или выключить" },
#endif
		{ "update", "⬆️ Обновить сам обновлятор" },
		{ "setup", "🔧 Сменить WiFi, бота или пароль" },
		{ "reboot", "🔄 Перезагрузить обновлятор" },
#if CONFIG_ZU_BOARD_STICKS3
		{ "poweroff", "⏻ Выключить обновлятор" },
#endif
	};
	cJSON *b = cJSON_CreateObject(), *root;
	cJSON *list = cJSON_AddArrayToObject(b, "commands");
	cJSON *scope = cJSON_AddObjectToObject(b, "scope");

	for (size_t i = 0; i < sizeof(CMDS) / sizeof(CMDS[0]); i++) {
		cJSON *c = cJSON_CreateObject();

		cJSON_AddStringToObject(c, "command", CMDS[i].cmd);
		cJSON_AddStringToObject(c, "description", CMDS[i].text);
		cJSON_AddItemToArray(list, c);
	}
	cJSON_AddStringToObject(scope, "type", "chat");
	cJSON_AddNumberToObject(scope, "chat_id", (double)cfg()->admin);
	bool ok = tg_call("setMyCommands", b, 15000, &root) != NULL;

	cJSON_Delete(root);
	ESP_LOGI(TAG, "меню команд: %s", ok ? "готово" : "не получилось");
}

static void mark_valid(void)
{
	esp_ota_mark_app_valid_cancel_rollback();
	s_pending = false;
}

/* При старте и раз в неделю спрашиваем GitHub о новой версии себя и предлагаем её в чате. */
static void auto_check(void)
{
	static int64_t next;
	static char told[16];
	char text[128];

	if (esp_timer_get_time() < next || s_pending || net_local() || !op_try(OP_SYS, 0)) {
		return;
	}
	const char *err = self_check();

	/* GitHub не ответил - пробуем через час, а не через неделю. */
	next = esp_timer_get_time() + (err ? 1 : 7 * 24) * 3600 * 1000000LL;
	if (!err && cfg()->tg && self_new()[0] && strcmp(told, self_new()) != 0) {
		strlcpy(told, self_new(), sizeof(told));
		snprintf(text, sizeof(text), "🆕 Вышла версия обновлятора %s\nСейчас стоит %s", told,
			 esp_app_get_description()->version);
		if (!tg_send(text, row(NULL, "⬆️ Обновить", 'g', 0))) {
			told[0] = 0; /* не дошло - предложим снова через час */
			next = esp_timer_get_time() + 3600 * 1000000LL;
		}
	}
	op_end();
}

/* Раз в сутки спрашиваем GitHub о релизе ZephCore и сообщаем о новом. */
static void auto_release(void)
{
	static int64_t next;
	EXT_RAM_BSS_ATTR static char text[1800];
	char name[96];
	bool fresh;

	if (esp_timer_get_time() < next || s_pending || net_local() || !op_try(OP_SYS, 0)) {
		return;
	}
	const char *err = release_watch(&fresh);

	next = esp_timer_get_time() + (err ? 1 : 24) * 3600 * 1000000LL;
	if (!err && fresh && cfg()->tg) {
		int n = snprintf(text, sizeof(text), "🆕 Вышел новый релиз ZephCore\n%s\n", release_title()), old = 0;

		for (int i = 0; i < jrn_count() && n < 1200; i++) {
			if (jrn_is_last(i) && jrn_other_build(jrn_get(i))) {
				jrn_name(jrn_get(i), name, sizeof(name));
				n += snprintf(text + n, sizeof(text) - n, "%s• %s\n",
					      old++ ? "" : "\nПо журналу на них стоит другая сборка:\n", name);
			}
		}
		if (lib_ok()) {
			snprintf(text + n, sizeof(text) - n, "\nСохранить прошивки в память?");
		}
		if (tg_send(text, lib_ok() ? row(row(NULL, "📥 Сохранить весь релиз", 'A', 0),
						 "📥 Выбрать из релиза", 'R', 0) : NULL)) {
			release_told();
		} else {
			next = esp_timer_get_time() + 3600 * 1000000LL; /* не дошло - повторим */
		}
	}
	op_end();
}

/* Нет роутера минуту - открываем свою сеть с той же страницей. */
#define LOCAL_AFTER_US (60 * 1000000LL)
#define LOCAL_RETRY_US (60 * 1000000LL)

static void local_task(void *arg)
{
	int64_t down = 0, since = 0, tried = 0;

	for (;; vTaskDelay(pdMS_TO_TICKS(1000))) {
		int64_t now = esp_timer_get_time();

		if (s_pending && web_idle_s() < 60) {
			mark_valid(); /* на страницу вошли: версия рабочая и без Telegram */
		}
		if (op_active()) {
			down = 0;
			continue;
		}
		if (!net_local()) {
			if (net_wait(0)) {
				down = 0;
				s_solo = false;
				continue;
			}
			down = down ? down : now;
			/* Новые непроверенные настройки ведут на страницу настройки. */
			if ((!s_solo && ((!cfg()->verified && !net_was_up()) || now - down < LOCAL_AFTER_US)) ||
			    !op_try(OP_SYS, 0)) {
				continue;
			}
			if (net_local_start()) {
				led_set_local(true);
				led_set(LED_IDLE);
			}
			since = tried = esp_timer_get_time();
			down = 0;
			op_end();
			continue;
		}
		if (s_pending && now - since > OFFLINE_US && op_try(OP_SYS, 0)) {
			ESP_LOGE(TAG, "свежая версия не нашла роутер, возвращаю прежнюю");
			esp_restart();
		}
		/* Поиск роутера сбивает точку с канала: не мешаем тому, кто работает. */
		if (!s_solo && now - tried > LOCAL_RETRY_US &&
		    (net_local_clients() == 0 || web_idle_s() > 180) && op_try(OP_SYS, 0)) {
			if (net_local_try_home(12000)) {
				led_set_local(false);
			}
			tried = esp_timer_get_time();
			op_end();
		}
	}
}

/* Вместо бота, когда Telegram выключен: следит за WiFi. */
static void watch_task(void *arg)
{
	const int64_t started = esp_timer_get_time();
	int64_t last_ok = started;
	bool up = false;

	for (;; vTaskDelay(pdMS_TO_TICKS(2000))) {
		if (op_active() || net_local()) {
			last_ok = esp_timer_get_time();
			continue;
		}
		if (net_wait(0)) {
			last_ok = esp_timer_get_time();
			if (!up) {
				up = true;
				led_set(LED_IDLE);
				cfg_set_verified();
				mark_valid();
			}
			auto_check();
			auto_release();
			continue;
		}
		if (up) {
			up = false;
			led_set(LED_CONNECTING);
		}
		check_first_try(started);
		if (esp_timer_get_time() - last_ok > OFFLINE_US && op_try(OP_SYS, 0)) {
			ESP_LOGE(TAG, "нет WiFi 15 минут, перезагрузка");
			esp_restart();
		}
	}
}

/* Сообщение от админа. Замок взят. */
static void on_update(cJSON *m, cJSON *cb)
{
	if (s_scan != nodes_scan_id()) {
		s_sel = -1; /* после поиска с веб-страницы номера уже другие */
	}
	if (cb) {
		on_callback(cb);
		return;
	}
	cJSON *doc = cJSON_GetObjectItem(m, "document");
	const char *t = cJSON_GetStringValue(cJSON_GetObjectItem(m, "text"));

	if (doc) {
		on_document(doc);
	} else if (t) {
		on_text(t);
	}
}

#if CONFIG_ZU_BOARD_STICKS3
/* -1 - заряд неизвестен */
static const char *batt_icon(int pct) { return pct >= 0 && pct <= 30 ? "🪫" : "🔋"; }
#endif

static void bot_task(void *arg)
{
	int64_t offset = 0, last_ok = esp_timer_get_time();
	const int64_t started = last_ok;
	bool greeted = false, offline = true;

	for (;;) {
		if (net_local()) { /* интернета нет, опрашивать некого */
			offline = true;
			tg_set_online(false);
			last_ok = esp_timer_get_time();
			vTaskDelay(pdMS_TO_TICKS(2000));
			continue;
		}
		chat_save();
		cJSON *b = cJSON_CreateObject(), *root;

		cJSON_AddNumberToObject(b, "offset", (double)offset);
		cJSON_AddNumberToObject(b, "limit", 1);
		cJSON_AddNumberToObject(b, "timeout", greeted ? 25 : 0);
		cJSON *res = tg_call("getUpdates", b, 40000, &root);

		if (!res) {
			if (op_active() || net_local()) { /* веб-страница заливает: не мешаем */
				last_ok = esp_timer_get_time();
				vTaskDelay(pdMS_TO_TICKS(2000));
				continue;
			}
			offline = true;
			tg_set_online(false);
			led_set(LED_CONNECTING);
			check_first_try(started);
			/* Свежая версия без Telegram: перезагрузка вернёт прежнюю. Проверенную
			 * не трогаем, пока доступна веб-страница. */
			if (esp_timer_get_time() - last_ok > OFFLINE_US &&
			    (s_pending || !cfg()->web || !net_wait(0)) && op_try(OP_SYS, 0)) {
				ESP_LOGE(TAG, "нет Telegram 15 минут, перезагрузка");
				esp_restart();
			}
			if (net_wait(0)) {
				vTaskDelay(pdMS_TO_TICKS(5000));
			} else {
				net_wait(5000); /* сеть появилась - пробуем сразу */
			}
			continue;
		}
		const bool back = offline;

		if (offline) {
			offline = false;
			tg_set_online(true);
			if (!op_active()) {
				led_set(LED_IDLE);
			}
		}
		if (!greeted) {
			greeted = true;
			cfg_set_verified();
			mark_valid();
			const char *ver = esp_app_get_description()->version;
			char hi[384], web[96];
			int n = snprintf(hi, sizeof(hi), "🟢 Обновлятор на связи, v.%s", ver);

#if CONFIG_ZU_BOARD_STICKS3
			const int pct = display_battery();

			if (pct >= 0) { /* -1 - заряд не прочитался */
				const bool batt = display_on_battery();

				n += snprintf(hi + n, sizeof(hi) - n, "\n\n%s %s, заряд %d%%", batt ? batt_icon(pct) : "🔌",
					      batt ? "От аккумулятора" : "От USB", pct);
			}
#endif
			if (cfg()->web) {
				web_address(web, sizeof(web));
				n += snprintf(hi + n, sizeof(hi) - n, "\n\n🌐 %s", web);
			}
			if (cfg_ai()) {
				snprintf(hi + n, sizeof(hi) - n, "\n\n🧠 ИИ-агент включён, задавайте вопросы о ZephCore");
			}
			tg_send(hi, row(NULL, "🔍 Поиск устройств", 's', 0));
			set_commands();
		}
		send_outbox(back);
		cJSON *u = cJSON_DetachItemFromArray(res, 0);

		cJSON_Delete(root);
		if (u) {
			offset = (int64_t)cJSON_GetObjectItem(u, "update_id")->valuedouble + 1;

			/* Подтверждаем до обработки: иначе перезагрузка повторит команду. */
			cJSON *a = cJSON_CreateObject(), *aroot;

			cJSON_AddNumberToObject(a, "offset", (double)offset);
			cJSON_AddNumberToObject(a, "limit", 1);
			tg_call("getUpdates", a, 15000, &aroot);
			cJSON_Delete(aroot);

			cJSON *m = cJSON_GetObjectItem(u, "message");
			cJSON *cb = cJSON_GetObjectItem(u, "callback_query");

			if (from_admin(m ? m : cb)) {
				if (op_try(OP_BOT, 2000)) {
					on_update(m, cb);
					op_end();
				} else {
					tg_send("⏳ Уже идёт другая работа, дождись её итога", NULL);
				}
			}
			cJSON_Delete(u);
		}
		auto_check();
		auto_release();
		last_ok = esp_timer_get_time();
	}
}

#if CONFIG_ZU_BOARD_STICKS3
#define LOW_PCT 5
#define LOW_S 30 /* столько секунд подряд: под нагрузкой напряжение проседает */

/* У задачи питания стек в PSRAM, ей во flash нельзя. */
static void low_save_task(void *arg)
{
	char text[160], up[32];

	ui_uptime(up, sizeof(up), esp_timer_get_time() / 1000000);
	snprintf(text, sizeof(text), "🪫 Аккумулятор разрядился, обновлятор выключился\n\n⏱ Проработал %s", up);
	outbox_add(text);
	xTaskNotifyGive((TaskHandle_t)arg);
	vTaskDelete(NULL);
}

/* Аккумулятор почти сел: пишем в чат и выключаемся сами, пока питание не пропало посреди записи. */
static void low_check(void)
{
	static int low;
	const int pct = display_battery();
	char text[256], up[32];

	low = display_on_battery() && pct >= 0 && pct <= LOW_PCT ? low + 1 : 0;
	/* Непроверенное обновление после выключения загрузчик счёл бы неудачным. */
	if (low < LOW_S || s_pending) {
		return;
	}
	if (!op_try(OP_SYS, 0)) { /* заливку не обрываем, но следующий узел очереди не начинаем */
		if (batch_running()) {
			batch_stop();
		}
		return;
	}
	ESP_LOGW(TAG, "заряд %d %%, выключаюсь", pct);
	ui_uptime(up, sizeof(up), esp_timer_get_time() / 1000000);
	snprintf(text, sizeof(text), "🪫 Низкий заряд: %d%%, выключаюсь\n\n⏱ Проработал %s\n\nПодключи зарядку и включи кнопкой питания", pct, up);

	const bool sent = cfg()->tg && net_connected() && tg_online() && tg_send(text, NULL);

	chat_flush(20000); /* итог заливки со страницы или экрана мог ещё не уйти */
	if (!display_on_battery()) { /* пока писали, подключили зарядку */
		low = 0;
		op_end();
		if (sent) {
			tg_send("🔌 Зарядку подключили, остаюсь на связи", NULL);
		}
		return;
	}
	if (cfg()->tg && !sent && xTaskCreate(low_save_task, "low", 4096, xTaskGetCurrentTaskHandle(), 4, NULL) == pdPASS) {
		ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5000)); /* придёт, когда включат и будет связь */
	}
	display_bye(BYE_LOW); /* замок не отпускаем: никто ничего не начнёт */
	vTaskSuspend(NULL);
}

/* Пишем в чат, когда пропало питание по USB и когда вернулось. Вместе с питанием часто гаснет и роутер,
 * поэтому сообщение ждёт связи. Успело вернуться - шлём одно, с временем простоя. */
static void power_task(void *arg)
{
	RTC_DATA_ATTR static bool lost;      /* переживают сон: питание могло вернуться, пока спали */
	RTC_DATA_ATTR static time_t lost_at;
	RTC_DATA_ATTR static bool known;
	bool pending = false;
	int same = 0;
	char text[256];

	vTaskDelay(pdMS_TO_TICKS(5000)); /* первое измерение уже есть */
	if (!known) { /* с чем включили, с тем и сравниваем */
		known = true;
		lost = display_on_battery();
		lost_at = time(NULL);
	}
	for (;; vTaskDelay(pdMS_TO_TICKS(1000))) {
		low_check();
		if (!cfg()->tg) {
			continue;
		}
		same = display_on_battery() != lost ? same + 1 : 0;
		if (same >= 10) { /* десять секунд подряд: короткие отключения не считаем */
			same = 0;
			lost = !lost;
			pending = true;
			ESP_LOGI(TAG, "питание %s", lost ? "пропало" : "вернулось");
			if (lost) {
				lost_at = time(NULL);
			}
		}
		if (!pending || op_active() || !net_connected() || !tg_online()) {
			continue;
		}
		const bool now = lost;
		const int pct = display_battery();
		const long min = (long)(time(NULL) - lost_at) / 60;
		int n = snprintf(text, sizeof(text), "%s %s", now ? batt_icon(pct) : "🔌",
				 now ? "Питание пропало, работаю от аккумулятора" : "Питание вернулось");

		if (now && pct >= 0) {
			n += snprintf(text + n, sizeof(text) - n, ": %d%%", pct);
		}
		if (now && cfg()->sleep_min) {
			snprintf(text + n, sizeof(text) - n, "\n😴 Через %d мин без дела усну и отвечать не буду", cfg()->sleep_min);
		} else if (!now && min > 0 && min < 30 * 24 * 60) { /* больше - значит, часы перевели */
			snprintf(text + n, sizeof(text) - n, min < 60 ? ", не было %ld мин" : ", не было %ld ч %ld мин",
				 min < 60 ? min : min / 60, min % 60);
		}
		const int64_t t0 = esp_timer_get_time();

		if (tg_send(text, NULL)) {
			pending = false;
			ESP_LOGI(TAG, "о питании написал за %d мс", (int)((esp_timer_get_time() - t0) / 1000));
		} else {
			vTaskDelay(pdMS_TO_TICKS(10000));
		}
	}
}
#endif

static void *psram_malloc(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM); }

void app_main(void)
{
	esp_err_t err = nvs_flash_init();

	if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
		ESP_ERROR_CHECK(nvs_flash_erase());
		err = nvs_flash_init();
	}
	ESP_ERROR_CHECK(err);
	ESP_ERROR_CHECK(fw_store_init());
	/* Ответ GitHub при разборе занимает сотни КБ: деревья JSON держим в PSRAM. */
	cJSON_InitHooks(&(cJSON_Hooks){ .malloc_fn = psram_malloc, .free_fn = free });
	led_init();
	lib_init();

	char why[160];
	bool ready = cfg_load(), asked = cfg_take_portal_request(why, sizeof(why));
	esp_ota_img_states_t st = ESP_OTA_IMG_VALID;

	esp_ota_get_state_partition(esp_ota_get_running_partition(), &st);
	s_pending = st == ESP_OTA_IMG_PENDING_VERIFY;
	if (!ready || asked) {
		led_set(LED_SETUP);
		display_init();
		/* Пустая плата ждёт сколько угодно. Свежее обновление без настроек через
		 * 10 минут перезагрузится, и загрузчик вернёт прежнюю версию. */
		portal_run(why, ready || s_pending);
	}
	s_solo = cfg_take_solo() || !cfg()->ssid[0];
	gpio_set_direction(BOOT_BUTTON, GPIO_MODE_INPUT);
	gpio_set_pull_mode(BOOT_BUTTON, GPIO_PULLUP_ONLY);
	nodes_init(); /* кнопка смотрит на замок */
	menu_init();
	display_init();
	xTaskCreate(button_task, "button", 4096, NULL, 4, NULL);

	ESP_ERROR_CHECK(net_init());
	/* Время нужно только журналу: не ответит - записи останутся без даты. */
	esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");

	sntp.wait_for_sync = false;
	esp_netif_sntp_init(&sntp);
	ble_init();
	if (cfg()->web) {
		web_start();
		xTaskCreate(local_task, "local", 4096, NULL, 4, NULL);
	}
	if (cfg()->tg) {
		chat_start();
		xTaskCreate(bot_task, "bot", 16384, NULL, 5, NULL);
	} else {
		xTaskCreate(watch_task, "watch", 10240, NULL, 5, NULL);
	}
#if CONFIG_ZU_BOARD_STICKS3
	/* Во flash не пишет, поэтому стек может лежать в PSRAM. */
	if (xTaskCreateWithCaps(power_task, "power", 12288, NULL, 4, NULL, MALLOC_CAP_SPIRAM) != pdPASS) {
		ESP_LOGE(TAG, "за питанием не слежу: нет памяти");
	}
#endif
}
