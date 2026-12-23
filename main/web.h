#pragma once
#include <stdbool.h>
#include <stddef.h>
#define WEB_HOST "zephcore-updater"
/* Веб-страница в домашней сети, вход по паролю. */
void web_start(void);
/* Сколько секунд назад страницей пользовались; большое число, если никогда. */
int web_idle_s(void);
/* Автопрошивка по кнопке BOOT. false - обновлятор занят. */
bool web_auto_flash(void);
/* "http://zephcore-updater.local (192.168.1.5)" */
void web_address(char *out, size_t len);
