#pragma once
/* Отчёты в Telegram о делах с экрана, страницы и кнопки. Уходят из отдельной задачи: Telegram отвечает секунды,
 * и ждать его не должны ни экран, ни сама работа. */
#include <stdbool.h>
#include <stdint.h>

void chat_start(void);
/* Новое дело - новое сообщение, дальше правим его. */
void chat_begin(void);
/* Ход дела. Не успело уйти - заменится следующим. */
void chat_say(const char *text);
/* Итог. keep: не дойдёт - сохранится и придёт, когда вернётся связь. Звать под op_try(). */
void chat_result(const char *text, bool keep);
/* Подождать, пока всё уйдёт: перед перезагрузкой. */
void chat_flush(uint32_t ms);
/* Записать недошедшие итоги во flash. Зовёт задача бота: стек задачи отчётов в PSRAM, ей во flash нельзя. */
void chat_save(void);
