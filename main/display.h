#pragma once
#include <stdbool.h>
/* Экран M5Stack StickS3. На платах без экрана ничего не делает. */
void display_init(void);
/* Работаем от аккумулятора, а не от USB. */
bool display_on_battery(void);
/* Заряд аккумулятора в процентах, -1 - неизвестен. */
int display_battery(void);
/* Аккумулятор сейчас заряжается. */
bool display_charging(void);
/* Аккумулятор сел: попрощаться и выключить питание. Звать под op_try(). Возвращается сразу. */
void display_power_off(void);
/* Попрощаться и погасить экран перед сном. Возвращается, когда экран выключен. */
void display_off(void);
