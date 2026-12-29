#pragma once
/* Журнал прошивок: какой узел, какой файл, когда и чем кончилось. Лежит в памяти прошивок.
 * Звать под op_try(). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nodes.h"

#define JRN_MAX 50

typedef struct {
	uint32_t when;  /* время Unix, 0 - плата не знала времени */
	uint8_t mac[6]; /* узел, как в node_mac() */
	uint8_t ok;
	uint8_t who;    /* op_who_t */
	char node[48];  /* модель и хвост MAC: "RAK4631 · 4F:2A" */
	char file[96];
	char err[96];   /* причина, если не вышло */
} jrn_t;

void jrn_load(void);
void jrn_add(const uint8_t mac[6], uint8_t who, const char *node, const char *file, const char *err);
int jrn_count(void);
const jrn_t *jrn_get(int i); /* 0 - самая новая запись */
uint32_t jrn_rev(void);      /* меняется с каждой записью */
/* Последняя запись о прошивке узла или NULL. Загрузчики не считаем: по записи подбираем прошивку. */
const jrn_t *jrn_last(const uint8_t mac[6]);
/* После последней прошивки узлу меняли загрузчик, а прошивку ещё не вернули: её в узле нет. */
bool jrn_erased(const target_t *t);
/* То же для узла рядом. Загрузчик обычно прибавляет к MAC единицу, но не всякий: ищем по обоим адресам. */
const jrn_t *jrn_node(const target_t *t);
/* Эта запись - последняя для своего узла. */
bool jrn_is_last(int i);
/* В релизе та же прошивка, но другой сборки: имя файла, иначе NULL. */
const char *jrn_other_build(const jrn_t *j);
/* Подпись узла, а если её нет - модель и хвост MAC. */
void jrn_name(const jrn_t *j, char *out, size_t len);
/* "3 ч назад"; "без даты", если время неизвестно. */
void jrn_age(uint32_t when, char *out, size_t len);
