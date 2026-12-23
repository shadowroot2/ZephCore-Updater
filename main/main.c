/* ZephCore Updater: принимает прошивку в Telegram и заливает её в выбранный узел. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ai.h"
#include "ble.h"
#include "cfg.h"
#include "fw_store.h"
#include "led.h"
#include "lib.h"
#include "net.h"
#include "portal.h"
#include "release.h"
#include "nodes.h"
#include "tg.h"
#include "web.h"

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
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
#define BOOT_BUTTON  GPIO_NUM_0
#define FIRST_TRY_US (75 * 1000000LL) /* столько ждём первую связь с новыми настройками */
#define OFFLINE_US   (15 * 60 * 1000000LL) /* без Telegram столько - перезагрузка */

static int s_sel = -1; /* узел, для которого сейчас выбирают прошивку */
static uint32_t s_scan; /* поиск, который видел пользователь бота */
static int s_progress_msg;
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

/* ---------- Поиск ---------- */

static void do_scan(void)
{
	static char text[3072];
	int msg = tg_send("🔍 Ищу, около 10 секунд…", NULL);
	int ready = nodes_scan();
	cJSON *kb = NULL;

	s_scan = nodes_scan_id();
	s_sel = -1;

	int n = snprintf(text, sizeof(text), "📡 Узлы рядом\n");

	for (int i = 0; i < nodes_count() && n < (int)sizeof(text) - 400; i++) {
		const target_t *t = node_get(i);
		char name[64], info[128], btn[96];

		node_describe(t, name, sizeof(name), info, sizeof(info));
		if (i == 0 && ready) {
			n += snprintf(text + n, sizeof(text) - n, "\n🚀 Ждут прошивку\n");
		} else if (i == ready) {
			n += snprintf(text + n, sizeof(text) - n, "\n💤 В обычном режиме\n");
		}
		if (i < ready) {
			snprintf(btn, sizeof(btn), "%d. %s", i + 1, name);
			kb = row(kb, btn, 'p', i);
		}
		n += snprintf(text + n, sizeof(text) - n, "%d. %s %s%s%s\n", i + 1, node_dot(t),
			      name, info[0] ? "\n     " : "", info);
	}
	snprintf(text + n, sizeof(text) - n, "\n%s",
		 !nodes_count() ? "🤷 Никого не нашёл. Отправь узлу start ota и ищи снова."
		 : !ready ? "Чтобы прошить узел, отправь ему start ota и ищи снова."
			  : "Какой узел обновить?");
	kb = row(kb, "🔄 Искать снова", 's', 0);
	show(msg, text, kb);
}

/* Узел и скачанный файл известны: спросить подтверждение. */
static void ask_flash(int msg)
{
	const target_t *t = node_get(s_sel);
	const fw_info_t *fw = fw_store_get();
	board_match_t m = node_match(t);
	char name[64], info[128], text[640];
	cJSON *kb = NULL;

	node_describe(t, name, sizeof(name), info, sizeof(info));
	if (fw && m != BOARD_MISMATCH) {
		snprintf(text, sizeof(text), "✅ Файл проверен. Залить?\n\n📦 %s\n%s %s\n     %s%s",
			 fw->name, node_dot(t), name, info,
			 m == BOARD_UNKNOWN ? "\n\n⚠️ Имя загрузчика незнакомое, плату проверить "
					      "не могу. Чужая прошивка не запустится."
			 : t->wifi ? "\n\nПлату проверю после подключения, перед заливкой."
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
	const fw_info_t *fw = fw_store_get();
	char name[64], info[128], text[384], label[128];
	cJSON *kb = NULL;

	s_sel = i;
	core_touch();
	node_describe(t, name, sizeof(name), info, sizeof(info));
	snprintf(text, sizeof(text), "%s %s\n     %s\n\nОткуда взять прошивку?", node_dot(t), name, info);
	if (fw && fw->kind != FW_SELF && node_match(t) != BOARD_MISMATCH) {
		snprintf(label, sizeof(label), "📦 Уже скачан: %s", fw->name);
		kb = row(kb, label, 'c', i);
	}
	for (int k = 0; k < lib_count(); k++) {
		if (node_fits_name(t, lib_get(k)->name)) {
			kb = row(kb, "💾 Из памяти", 'm', i);
			break;
		}
	}
	kb = row(kb, "📥 Из последнего релиза", 'r', i);
	row(kb, "📎 Прислать файл", 'f', i);
	if (!t->wifi) {
		row(kb, "↩️ Вернуть без прошивки", 'b', i);
	}
	row(kb, "Отмена", 'n', 0);
	tg_send(text, kb);
}

/* Сохранённые прошивки, подходящие узлу. */
static void do_from_lib(int i)
{
	const target_t *t = node_get(i);
	char name[64], info[128], text[256];
	cJSON *kb = NULL;

	s_sel = i;
	core_touch();
	node_describe(t, name, sizeof(name), info, sizeof(info));
	for (int k = 0; k < lib_count(); k++) {
		if (node_fits_name(t, lib_get(k)->name)) {
			kb = row(kb, lib_get(k)->name, 'l', k);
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
		 t->wifi ? "…-update.bin" : "…-OTA-….zip");
	tg_send(text, row(row(NULL, "⬅️ Назад", 'p', i), "Отмена", 'n', 0));
}

/* Прошивки последнего релиза, подходящие узлу. */
static void do_release(int i)
{
	const target_t *t = node_get(i);
	char name[64], info[128], text[512], label[128];
	cJSON *kb = NULL;
	int found = 0;

	s_sel = i;
	core_touch();
	int msg = tg_send("🔍 Смотрю последний релиз…", NULL);
	const char *err = release_fetch();

	node_describe(t, name, sizeof(name), info, sizeof(info));
	for (int k = 0; !err && k < release_count(); k++) {
		const char *f = release_file(k)->name;
		char l[96];

		if (node_fits_name(t, f)) {
			fw_name_label(f, l, sizeof(l));
			snprintf(label, sizeof(label), "📥 %s", l);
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
	char text[64];

	if (!s_progress_msg) {
		return;
	}
	if (pct == NODE_CHECK) {
		tg_edit(s_progress_msg, "⏳ Готово, проверяю, запустился ли узел…", NULL);
		return;
	}
	/* Правка сообщения останавливает заливку на секунду: не чаще раза в 10 с. */
	if (esp_timer_get_time() - s_progress_at < 10 * 1000000LL) {
		return;
	}
	snprintf(text, sizeof(text), "⏳ Заливаю… %d %%", pct);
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
}

static void do_flash(int i)
{
	char text[768];

	if (node_match(node_get(i)) == BOARD_MISMATCH) {
		tg_send("Файл не подходит этому узлу", NULL);
		return;
	}
	core_touch(); /* второе нажатие той же кнопки не сработает */
	s_sel = -1;
	s_progress_at = esp_timer_get_time();
	s_progress_msg = tg_send(node_get(i)->wifi
		? "⏳ Ухожу на точку узла. Минуту-другую меня не будет на связи."
		: "⏳ Подключаюсь по BLE…", NULL);
	node_flash(i, on_progress, text, sizeof(text));
	send_result(text);
}

static void do_leave(int i)
{
	char text[384];

	core_touch();
	s_sel = -1;
	s_progress_msg = tg_send("↩️ Подключаюсь к узлу…", NULL);
	node_leave(i, on_progress, text, sizeof(text));
	send_result(text);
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
		 "✅ Файл проверен: %s\nПлата: %s, %u КБ\n\nТеперь выбери узел: отправь ему start ota и нажми «Поиск устройств».",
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
	    size->valuedouble > fw_store_capacity()) {
		tg_send("Не могу принять этот файл (предел 2 МБ)", NULL);
		return;
	}
	core_touch();
	int msg = tg_send("⬇️ Скачиваю…", NULL);
	op_status(-1, "⬇️ Скачиваю %s…", name);

	led_set(LED_DOWNLOAD);
	file_ready(msg, name, tg_download(id, (uint32_t)size->valuedouble));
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
	int msg = tg_send(text, NULL);

	file_checked(msg, lib_fetch_release(i));
}

/* ---------- Память прошивок ---------- */

static void do_files(void)
{
	static char text[3600];
	char sum[96];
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
		n += snprintf(text + n, sizeof(text) - n, "%d. %s%s, %u КБ\n", i + 1, f->star ? "⭐ " : "", f->name,
			      (unsigned)(f->size / 1024));
	}
	snprintf(text + n, sizeof(text) - n, "\nСвой файл: пришли его сюда и нажми «Сохранить в память».\n"
		 "⭐ этот файл зальёт кнопка BOOT на плате, один на каждую модель.");
	kb = row(kb, "📥 Сохранить весь релиз", 'A', 0);
	row(kb, "📥 Выбрать из релиза", 'R', 0);
	if (lib_count()) {
		row(kb, "⭐ Для кнопки BOOT…", 'Z', 0);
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
	char text[384];

	core_touch();
	s_lib_msg = tg_send("🔍 Смотрю последний релиз…", NULL);
	lib_save_all(on_lib, text, sizeof(text));
	show(s_lib_msg, text, files_kb());
}

/* Файлы релиза для сохранения, без привязки к узлу. */
static void do_release_lib(void)
{
	int msg = tg_send("🔍 Смотрю последний релиз…", NULL);
	const char *err = release_fetch();
	char text[256], label[128], l[96];
	cJSON *kb = NULL;

	core_touch();
	for (int k = 0; !err && k < release_count(); k++) {
		const rel_file_t *f = release_file(k);

		fw_name_label(f->name, l, sizeof(l));
		snprintf(label, sizeof(label), "%s %s", lib_has(f->name, f->size) ? "✅" : "💾", l);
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
	char text[256];

	core_touch();
	if (lib_has(f->name, f->size)) {
		tg_send("✅ Эта прошивка уже в памяти", files_kb());
		return;
	}
	snprintf(text, sizeof(text), "⬇️ Сохраняю в память %s…", f->name);
	int msg = tg_send(text, NULL);
	const char *err = lib_save_release(k);

	snprintf(text, sizeof(text), "%s %s%s%s", err ? "❌" : "💾 Сохранено:", f->name, err ? ": " : "",
		 err ? err : "");
	show(msg, text, files_kb());
}

static void do_delete_list(void)
{
	cJSON *kb = NULL;

	core_touch();
	for (int i = 0; i < lib_count(); i++) {
		char label[112];

		snprintf(label, sizeof(label), "🗑 %s", lib_get(i)->name);
		kb = row(kb, label, 'X', i);
	}
	tg_send("Какую прошивку удалить из памяти?", row(kb, "Отмена", 'n', 0));
}

static void do_star_list(void)
{
	cJSON *kb = NULL;

	core_touch();
	for (int i = 0; i < lib_count(); i++) {
		char label[112];

		snprintf(label, sizeof(label), "%s %s", lib_get(i)->star ? "⭐" : "☆", lib_get(i)->name);
		kb = row(kb, label, 'z', i);
	}
	tg_send("Какой файл заливать по кнопке BOOT?\nОтмеченный ⭐ - один на каждую модель платы.",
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
	case 'l':
		if (s_sel >= 0 && i >= 0 && i < lib_count()) {
			core_touch();
			int msg = tg_send("💾 Достаю из памяти…", NULL);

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
	int msg = tg_send("🔍 Проверяю обновления…", NULL);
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
	int msg = tg_send(text, NULL);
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
	row(kb, "Отмена", 'n', 0);
	tg_send("🔧 Настройка\n\n"
		"Сначала прочитай, потом жми кнопку: после неё я отключусь от Telegram.\n\n"
		"Как подключиться:\n"
		"1️⃣ Будь рядом с платой, скопируй токен бота, если меняешь его\n"
		"2️⃣ Нажми кнопку ниже и подожди, пока светодиод загорится радугой\n"
		"3️⃣ В настройках WiFi телефона выбери сеть " PORTAL_SSID ", она без пароля\n"
		"4️⃣ Страница откроется сама. Если нет, набери в браузере http://192.168.4.1\n"
		"5️⃣ Найди свою сеть, впиши данные и нажми «Сохранить и подключиться»\n"
		"6️⃣ Верни телефон в обычный WiFi и жди «🟢 Обновлятор на связи»\n\n"
		"⚙️ Открыть настройку: прежние данные останутся. Без изменений вернусь сам "
		"через 10 минут.\n\n"
		"🗑 Стереть и открыть: удалю WiFi, токен, Telegram ID, пароль страницы и ключ Gemini. Без новой настройки "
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
	tg_send(erase ? "🗑 Стёр, отключаюсь. Подключайся к сети " PORTAL_SSID ", шаги выше."
		      : "⚙️ Отключаюсь. Подключайся к сети " PORTAL_SSID ", шаги выше.", NULL);
	esp_restart();
}

/* Вопрос по документации. Кнопки прежних сообщений остаются рабочими. */
static void do_ask(const char *question)
{
	static char answer[9000];
	char text[256];
	int msg = tg_send("🧠 Читаю документацию…", NULL);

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

	cJSON *kb = row(NULL, on ? "Выключить" : "Включить", 'i', !on);

	if (on) {
		row(kb, "🔄 Обновить документацию", 'j', 0);
	}
	show(msg, on ? "🧠 ИИ-помощник включён\n\nНапиши вопрос о ZephCore обычным сообщением."
		     : "🧠 ИИ-помощник выключен\n\nКлюч сохранён, вопросы в Google не отправляются.",
	     kb);
}

static void on_text(const char *t)
{
	char text[2048];

	if (strcmp(t, "/scan") == 0) {
		do_scan();
	} else if (strcmp(t, "/files") == 0) {
		do_files();
	} else if (strcmp(t, "/update") == 0) {
		do_check();
	} else if (strcmp(t, "/setup") == 0) {
		ask_setup();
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
			 "📡 Обновлятор ZephCore\nby Shadow\n\n"
			 "Обновляю узлы ZephCore по воздуху\n\n"
			 "Как обновить узел:\n"
			 "1️⃣ Отправь узлу start ota\n"
			 "2️⃣ Нажми «Поиск устройств» и выбери узел\n"
			 "3️⃣ Возьми прошивку из памяти, из релиза или пришли файл:\n"
			 "      • nRF52: …-OTA-….zip\n"
			 "      • ESP32-репитер: …-update.bin\n\n"
			 "🏷 Подписать узел из списка:\n"
			 "      /name 2 Репитер балкон\n\n"
			 "🔧 Сменить WiFi, бота или пароль: /setup\n"
			 "💾 Прошивки в памяти: /files\n"
			 "⬆️ Обновить сам обновлятор: /update\n\n"
			 "🧠 %s\n\n"
			 "⚠️ Узлам на nRF52 нужен загрузчик OTAFIX. Со штатным обновление "
			 "по воздуху может не сработать. Поставь его заранее по USB, "
			 "строго для своей платы.\n\n"
			 "🌐 Веб-страница: %s\n"
			 "📦 Файл: %s\n"
			 "⚙️ Версия: %s",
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
	unsigned long nonce = 0;
	char act = 0;
	int i = -1;

	bool ok = data && sscanf(data, "%c:%lx:%d", &act, &nonce, &i) == 3 &&
		  (act == 's' || act == 'g' || nonce == core_gen());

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
	if (act == 's') {
		do_scan();
	} else if (act == 'd') {
		do_release_file(i);
	} else if (on_lib_button(act, i)) {
		return;
	} else if (act == 'g') {
		do_self_release();
	} else if (act == 'w') {
		ask_setup();
	} else if (act == 'j') {
		core_touch();
		ai_refresh();
		tg_send("🔄 Перечитаю документацию с GitHub при следующем вопросе", NULL);
	} else if (act == 'i') {
		if (cfg_set_ai(i == 1) != ESP_OK) {
			tg_send("❌ Не сохранилось", NULL);
		}
		show_ai(0);
	} else if (act == 'u') {
		do_self_update();
	} else if (act == 'o' || act == 'e') {
		do_setup(act == 'e');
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
		case 'y': do_flash(i); break;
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
		{ "scan", "🔍 Поиск устройств и обновление" },
		{ "name", "🏷 Подписать узел: /name 2 Репитер балкон" },
		{ "files", "💾 Прошивки в памяти" },
		{ "ai", "🧠 ИИ-помощник: включить или выключить" },
		{ "update", "⬆️ Обновить сам обновлятор" },
		{ "setup", "🔧 Сменить WiFi, бота или пароль" },
		{ "start", "📡 Справка" },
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
			vTaskDelay(pdMS_TO_TICKS(5000));
			continue;
		}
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
			int n = snprintf(hi, sizeof(hi), "🟢 Обновлятор на связи, версия %s", ver);

			if (cfg()->web) {
				web_address(web, sizeof(web));
				n += snprintf(hi + n, sizeof(hi) - n, "\n🌐 %s", web);
			}
			if (cfg_ai()) {
				snprintf(hi + n, sizeof(hi) - n, "\n\n🧠 ИИ-агент включён, задавайте вопросы о ZephCore");
			}
			tg_send(hi, row(NULL, "🔍 Поиск устройств", 's', 0));
			set_commands();
		}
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
		last_ok = esp_timer_get_time();
	}
}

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
		/* Пустая плата ждёт сколько угодно. Свежее обновление без настроек через
		 * 10 минут перезагрузится, и загрузчик вернёт прежнюю версию. */
		portal_run(why, ready || s_pending);
	}
	s_solo = cfg_take_solo() || !cfg()->ssid[0];
	gpio_set_direction(BOOT_BUTTON, GPIO_MODE_INPUT);
	gpio_set_pull_mode(BOOT_BUTTON, GPIO_PULLUP_ONLY);
	nodes_init(); /* кнопка смотрит на замок */
	xTaskCreate(button_task, "button", 4096, NULL, 4, NULL);

	ESP_ERROR_CHECK(net_init());
	ble_init();
	if (cfg()->web) {
		web_start();
		xTaskCreate(local_task, "local", 4096, NULL, 4, NULL);
	}
	if (cfg()->tg) {
		xTaskCreate(bot_task, "bot", 16384, NULL, 5, NULL);
	} else {
		xTaskCreate(watch_task, "watch", 10240, NULL, 5, NULL);
	}
}
