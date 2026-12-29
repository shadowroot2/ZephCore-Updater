#pragma once
/* Узлы рядом и работа с ними. Общая часть для бота и веб-страницы. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ble.h"
#include "fw_pkg.h"
#include "net.h"

#define MAX_DEV 12

typedef struct {
	bool wifi;
	ble_dev_t ble;
	net_ap_t ap;
	bool comp;       /* компаньон: видели его в обычном режиме */
	char board[41];  /* плату назвала сама прошивка; пусто - ещё не спрашивали */
	char ver[21];
	uint16_t mv;     /* аккумулятор компаньона, 0 - не знаем */
	int8_t pct;      /* заряд, -1 - известно только напряжение */
	bool chg;        /* подключён к зарядке */
	int64_t asked;   /* когда узнали версию и заряд, 0 - не спрашивали */
	char air[32];    /* имя компаньона из эфира: у загрузчика его уже нет */
} target_t;

void nodes_init(void);

/* Замок: поиском, файлом и заливкой одновременно занят кто-то один. */
typedef enum { OP_SYS, OP_BOT, OP_WEB, OP_BTN } op_who_t;
bool op_try(op_who_t who, uint32_t wait_ms);
/* Замок уже есть. На экране настройки его нет: nodes_init() там не зовут. */
bool op_ready(void);
void op_end(void);
/* Когда последний раз работали по просьбе человека, а не сами (OP_SYS). */
int64_t op_used_us(void);
bool op_active(void);
/* Коротко заглянуть в данные, не считаясь работой. */
bool op_peek(void);
void op_unpeek(void);

/* Что сейчас делается и чем кончилось прошлое дело: одно на всех, кто бы его ни начал. */
typedef struct {
	op_who_t who;
	char text[256];   /* пусто - ничего заметного не происходит */
	int pct;          /* -1 - без процентов */
	op_who_t res_who;
	bool res_ok;
	uint32_t res_id;  /* растёт с каждым итогом */
	char res[1536];
} op_status_t;
void op_status(int pct, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/* Доля текущего дела, 0..100: текст остаётся прежним. */
void op_pct(int pct);
/* Дело состоит из частей: 0..100 от op_pct() ложатся в этот отрезок. Сбрасывает op_try(). */
void op_pct_range(int from, int to);
void op_result(bool ok, const char *text);
void op_get_status(op_status_t *out);

/* Номер состояния. Кнопки действуют, только пока он тот же: после нового поиска,
 * файла или перезагрузки старая кнопка ничего не прошьёт. */
uint32_t core_gen(void);
void core_touch(void);

/* Поиск около 10 секунд. Возвращает, сколько узлов ждут прошивку: они первые в списке. */
int nodes_scan(void);
uint32_t nodes_scan_id(void);
int nodes_count(void);
const target_t *node_get(int i);
bool node_ready(const target_t *t); /* уже ждёт прошивку */
/* Можно прошивать: ждёт прошивку или это компаньон, чью плату уже узнали. */
bool node_usable(const target_t *t);
/* Подключиться к компаньонам из маски и узнать их платы: без этого файл не подобрать.
 * NULL, если узнали все. */
const char *nodes_learn(uint32_t mask);
/* Свои компаньоны рядом: их уже подключали, прошивали или подписывали. Чужие сами не трогаем. */
bool node_own(int i);
int nodes_own(void);
/* Спросить у своих компаньонов версию и заряд. NULL, если ответили все. */
const char *nodes_ask(void);
const char *node_dot(const target_t *t);
/* name - подпись или имя из эфира, info - подробности, может быть пустой */
void node_describe(const target_t *t, char *name, size_t nlen, char *info, size_t ilen);
/* Аккумулятор: "🔋 78% (3.95v)", при 30% и ниже 🪫. Пусто, если не знаем. */
void node_batt(const target_t *t, char *out, size_t len);
bool node_set_alias(int i, const char *alias);
/* MAC узла: по нему хранятся подписи и журнал. */
void node_mac(const target_t *t, uint8_t out[6]);
bool node_alias(const uint8_t mac[6], char *out, size_t len);
/* Подходит ли узлу скачанный файл. */
board_match_t node_match(const target_t *t);
/* Подходит ли файл релиза с таким именем. */
bool node_fits_name(const target_t *t, const char *file);

/* pct 0..100 - заливка, NODE_CHECK - записано, проверяем запуск, NODE_OTA - переводим в OTA,
 * NODE_HELLO - настраиваем компаньона после прошивки, NODE_BOOT - узел меняет себе загрузчик */
#define NODE_CHECK (-1)
#define NODE_OTA   (-2)
#define NODE_HELLO (-3)
#define NODE_BOOT  (-4)
const char *node_stage(int pct); /* текст для отрицательных pct */
typedef void (*node_progress_fn)(int pct);
/* Строка перед ходом работы, когда узлов несколько. Пустая - убрать. */
void node_set_prefix(const char *s);
const char *node_prefix(void);
/* Загрузчик зальёт в два шага: его самого, а следом прошивку из памяти, потому что прежняя сотрётся.
 * Залить скачанный файл (компаньона сначала сам переведёт в OTA, а незнакомую плату проверит перед этим) / вывести из OTA. out - итог для человека. */
bool node_flash(int i, node_progress_fn cb, char *out, size_t len);
/* Загрузчик сотрёт прошивку узла: чем её заменим после него. Одна-две фразы для вопроса «точно?». */
void node_boot_note(int i, char *out, size_t len);
/* Что не вышло после последней удачной заливки (часы, advert) или "". */
const char *node_note(void);
bool node_leave(int i, node_progress_fn cb, char *out, size_t len);

/* Файл записан в fw_store (или нет, тогда err): проверить. NULL, если годится. */
const char *core_file_done(const char *name, const char *err);
/* Поставить себе скачанную версию. NULL при успехе, потом нужна перезагрузка. */
const char *core_self_update(void);

/* Скачать новую версию из релиза и поставить. NULL при успехе, потом нужна перезагрузка. */
const char *core_self_release(void);

/* Битый UTF-8 из эфира заменить на "?". */
void utf8_clean(char *s);
void utf8_clean_text(char *s); /* то же, но переводы строк остаются */
