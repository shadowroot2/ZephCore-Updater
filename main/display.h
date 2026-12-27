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
typedef enum { BYE_NONE, BYE_OFF, BYE_LOW /* сел аккумулятор */, BYE_REBOOT } bye_t;
/* Попрощаться и выключить питание или перезагрузиться. Звать под op_try() и замок не отпускать.
 * Возвращается сразу. */
void display_bye(bye_t why);
/* Попрощаться и погасить экран перед сном. Возвращается, когда экран выключен. */
void display_off(void);
