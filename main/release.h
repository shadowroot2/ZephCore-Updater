#pragma once
/* Прошивки из последнего релиза ZephCore на GitHub. */
#include <stdint.h>

typedef struct {
	char name[96];
	char url[224];
	uint32_t size;
} rel_file_t;

/* Загрузить список. NULL при успехе. */
const char *release_fetch(void);
int release_count(void);
const rel_file_t *release_file(int i);
const char *release_title(void);
