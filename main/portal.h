#pragma once
#include <stdbool.h>
#define PORTAL_SSID "ZephCore-Updater"
/* Точка доступа со страницей настройки. Не возвращается: заканчивает перезагрузкой.
 * timed - закрыться через 10 минут, если никто не настроил. */
void portal_run(const char *err, bool timed) __attribute__((noreturn));
