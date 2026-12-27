#pragma once
/* Чем платы отличаются друг от друга: выводы и слова в подсказках. */
#include "sdkconfig.h"

#if CONFIG_ZU_BOARD_STICKS3
#define BOARD_BTN_GPIO   12 /* автопрошивка и сброс, коротко - назад в меню */
#define BOARD_BTN        "KEY2"
#define BOARD_MENU_GPIO  11 /* KEY1, синяя: меню на экране */
#define BOARD_SETUP_SIGN "на экране появится «НАСТРОЙКА»"
#define BOARD_LED_NOTE   "Это зелёный индикатор на корпусе. Что делает Stick, всегда видно на экране."
#else
#define BOARD_BTN_GPIO   0
#define BOARD_BTN        "BOOT"
#define BOARD_SETUP_SIGN "светодиод загорится радугой"
#define BOARD_LED_NOTE   "Режим настройки и нажатие BOOT он показывает, даже когда выключен."
#endif
