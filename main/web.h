#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define WEB_HOST "zephcore-updater"
/* Веб-страница в домашней сети, вход по паролю. */
void web_start(void);
/* Сколько секунд назад страницей пользовались; большое число, если никогда. */
int web_idle_s(void);
/* Автопрошивка по кнопке BOOT. false - обновлятор занят. */
bool web_auto_flash(void);
/* Задание из меню на экране, такое же, как со страницы. gen - core_gen() того списка, который видел
 * человек. NULL - началось: ждать, пока op_active(), итог в op_get_status(). */
const char *web_menu_job(const char *act, int i, const char *text, uint32_t gen);
/* "http://zephcore-updater.local (192.168.1.5)" */
void web_address(char *out, size_t len);
