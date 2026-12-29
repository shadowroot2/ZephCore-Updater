#pragma once
/* Прошивки, сохранённые в памяти платы (LittleFS, раздел "lib"). Звать под op_try(). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
	char name[96];
	uint32_t size;
	bool star; /* выбран для автопрошивки, один на плату */
	bool rel;  /* скачан из релиза: новая сборка его заменит */
	uint32_t time; /* когда сохранён, а у файла релиза - когда выложен; 0 - часы не шли */
} lib_file_t;

typedef void (*lib_progress_fn)(const char *text);

void lib_init(void);
bool lib_ok(void); /* раздел есть и открылся */
int lib_count(void);
const lib_file_t *lib_get(int i);
bool lib_has(const char *name, uint32_t size);
int lib_find(const char *name); /* -1 - нет */
/* "Прошивок: 8, свободно 4,6 МБ" */
void lib_summary(char *out, size_t len);

/* Сохранить проверенный файл из fw_store. NULL при успехе. */
const char *lib_save_current(void);
/* То же без отчёта, для файлов из архива. *had - точно такой файл уже лежал. */
const char *lib_save_quiet(bool *had);
/* Достать файл в fw_store и проверить. NULL при успехе. */
const char *lib_load(int i);
const char *lib_delete(int i);
/* Удалить все прошивки вместе с отметками ⭐. Журнал остаётся. */
const char *lib_delete_all(void);
/* Физически стереть прошивки, отметки и журнал. До перезагрузки память недоступна. */
const char *lib_wipe(void);
/* Поставить или снять отметку «для автопрошивки». */
const char *lib_star(int i);
/* Автопрошивка: найти единственный ждущий узел и залить однозначно подходящий файл.
 * При любом сомнении ничего не делает и объясняет почему. */
bool lib_auto(void (*pct)(int), lib_progress_fn say, char *out, size_t len);
/* Скачать файл релиза k для заливки и оставить копию в памяти. NULL, если файл годится. */
const char *lib_fetch_release(int k);
/* Скачать и сохранить файл релиза k. */
const char *lib_save_release(int k);
/* Что последнее скачивание из релиза сделало с прежними сборками. Начинается с пустой строки, "" - ничего. */
const char *lib_note(void);
/* Поместится ли загруженный список релиза целиком. need - сколько ещё качать, room - сколько места будет
 * вместе с прежними сборками, которые он заменит. Байты. */
bool lib_release_fits(uint32_t *need, uint32_t *room);
/* Скачать весь последний релиз. out - итог для человека. */
bool lib_save_all(lib_progress_fn cb, char *out, size_t len);
