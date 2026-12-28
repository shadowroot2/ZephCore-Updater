#pragma once
/* Очередь: прошить несколько узлов по одному, каждому свой файл. Звать под op_try(). */
#include <stdbool.h>
#include <stddef.h>

#include "lib.h"
#include "nodes.h"

/* Откуда файл: номер в памяти, а с BATCH_REL - номер в релизе. */
#define BATCH_REL  100
#define BATCH_NONE (-1) /* подходящих файлов нет */
#define BATCH_ASK  (-2) /* подходит несколько, выбирает человек */
#define BATCH_LEARN (-3) /* компаньон: сначала nodes_learn(), плата неизвестна */

const char *batch_src_name(int src);
/* Когда файл сохранён в память, а для файла релиза - когда выложен. 0 - неизвестно. */
uint32_t batch_src_time(int src);
/* "28.12.26 10:00 · " перед именем файла или " · 28.12.26 10:00" после него, "" - время неизвестно. */
const char *batch_src_date(int src, char out[24], bool after);
/* Подходит ли файл узлу и доступен ли сейчас. Копия из релиза, которая уже есть в памяти, не нужна. */
bool batch_src_ok(int node, int src);
/* Что предложить узлу: ту же прошивку, что стояла; отмеченную; единственную подходящую. Из сборок одной
 * прошивки - самую свежую: своя, загруженная позже релиза, важнее релиза. */
int batch_default(int node);
/* Свежая сборка name лежит в f: забрать ⭐ у прежней сборки той же платы, роли и варианта.
 * false - забирать не у кого или отмеченная свежее. */
bool batch_star_move(lib_file_t *f, int n, const char *name);
/* Прежняя сборка файла name, которую можно удалить: тоже из релиза, без ⭐ и не ждёт в очереди. -1 - нет. */
int batch_stale(const lib_file_t *f, int n, const char *name);
/* По журналу на узле уже стоит этот файл. */
bool batch_has(int node, int src);

void batch_clear(void);
int batch_count(void);
/* NULL при успехе. */
const char *batch_add(int node, int src);
/* То же для компаньона, чья плата ещё неизвестна: файл из памяти, а плату проверит node_flash(). */
const char *batch_add_blind(int node, int src);
/* "0:3,2:101": узел и файл. NULL при успехе. */
const char *batch_parse(const char *s);

/* Прошить всё по порядку. При первой неудаче останавливается. */
bool batch_run(node_progress_fn cb, void (*say)(const char *text), char *out, size_t len);
/* Попросить остановиться после текущего узла. Можно звать без замка. */
void batch_stop(void);
bool batch_running(void);
