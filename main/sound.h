#pragma once
/* Динамик StickS3: включение, сеть, кнопки меню и конец заливки. */
#include <stdbool.h>

#include "driver/i2c_master.h"

/* bus и pm1 - внутренняя шина I2C и микросхема питания, их открывает display.c. */
void sound_init(i2c_master_bus_handle_t bus, i2c_master_dev_handle_t pm1);
typedef enum { SND_BOOT, SND_OFF, SND_NET, SND_STEP, SND_SELECT, SND_BACK, SND_OK, SND_ERROR } sound_t;
/* Сыграть и сразу вернуться. Включён ли звук в настройках, проверяет тот, кто зовёт. */
void sound_play(sound_t s);
/* Мелодия перед сном: ждёт, пока доиграет и выключится усилитель. */
void sound_off(void);
