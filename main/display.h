#pragma once
#include <stdbool.h>
/* Экран M5Stack StickS3. На платах без экрана ничего не делает. */
void display_init(void);
/* Работаем от аккумулятора, а не от USB. */
bool display_on_battery(void);
/* Попрощаться и погасить экран перед сном. Возвращается, когда экран выключен. */
void display_off(void);
