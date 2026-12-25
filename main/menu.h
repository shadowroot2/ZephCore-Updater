#pragma once
/* Меню на экране StickS3: синяя кнопка листает (раз - вниз, два - вверх) и выбирает (удержание), вторая - назад.
 * На платах без экрана ничего не делает. */
#include <stdbool.h>
#include <stddef.h>

#include "ui.h"

void menu_init(void);
/* Взять то, что показывать; до menu_unlock() содержимое не меняется. NULL - меню закрыто. */
const ui_menu_t *menu_lock(unsigned tick);
void menu_unlock(void);
/* Меню держит на экране итог своего дела, пока не нажмут кнопку. */
bool menu_result(bool *ok, char *out, size_t len);
/* Яркость экрана, %: сохранённая или та, на которой сейчас стоят в меню. */
int menu_bright(void);
/* Сколько узлов из журнала отстали от последнего релиза. */
int menu_outdated(void);
/* Очередь остановится после текущего узла. */
bool menu_stopping(void);
