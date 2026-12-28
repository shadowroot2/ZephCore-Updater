#pragma once
/* Прошивки из последнего релиза ZephCore на GitHub. */
#include <stdbool.h>
#include <stdint.h>

typedef struct {
	char name[96];
	char url[224];
	uint32_t size;
	uint32_t time; /* когда файл выложили, UTC; 0 - неизвестно */
} rel_file_t;

/* Загрузить список. NULL при успехе. */
const char *release_fetch(void);
/* Тихо проверить, не вышел ли новый релиз. *fresh - вышел после прошлой проверки, и о нём ещё не
 * говорили. Прежний список при ошибке остаётся. */
const char *release_watch(bool *fresh);
/* Запомнить, что о текущем релизе уже сказали. */
void release_told(void);
int release_count(void);
const rel_file_t *release_file(int i);
const char *release_title(void);

/* Новая версия самого обновлятора. */
const char *self_check(void); /* спросить GitHub; NULL при успехе */
bool self_checked(void);      /* уже удавалось спросить */
const char *self_new(void);   /* "1.2.0" или "", если новее нет */
const rel_file_t *self_file(void);
