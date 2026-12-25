#pragma once
/* Чем платы отличаются друг от друга: выводы и слова в подсказках. */
#include "sdkconfig.h"

#if CONFIG_ZU_BOARD_STICKS3
#define BOARD_BTN_GPIO   11
#define BOARD_BTN        "KEY1"
#define BOARD_SETUP_SIGN "на экране появится «НАСТРОЙКА»"
#else
#define BOARD_BTN_GPIO   0
#define BOARD_BTN        "BOOT"
#define BOARD_SETUP_SIGN "светодиод загорится радугой"
#endif
