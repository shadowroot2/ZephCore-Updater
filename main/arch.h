#pragma once
/* Общий архив с прошивками: ZIP без сжатия, внутри …-OTA-….zip и …-update.bin. Разбираем на лету, кусками любой
 * длины: целиком он не помещается ни в память, ни в раздел "fw". Без зависимостей от ESP-IDF: тестируется на Маке. */
#include <stdbool.h>
#include <stdint.h>

#define ARCH_HEAD 320 /* столько первых байт точно хватит arch_probe() */

typedef struct {
	/* Начался файл, имя без папок. true - содержимое нужно. */
	bool (*open)(const char *name, uint32_t size);
	void (*data)(const void *data, uint32_t len);
	void (*close)(void); /* нужный файл получен целиком */
} arch_cb_t;

typedef struct {
	const arch_cb_t *cb;
	enum { ARCH_HDR, ARCH_NAME, ARCH_EXTRA, ARCH_DATA, ARCH_END } st;
	uint8_t hdr[30];
	char name[256];
	uint32_t n, left, nlen, elen, size;
	bool want;
} arch_t;

/* По началу файла: 1 - общий архив, 0 - что-то другое, -1 - мало данных. */
int arch_probe(const uint8_t *p, uint32_t len);
void arch_begin(arch_t *a, const arch_cb_t *cb);
/* NULL при успехе, иначе текст ошибки для человека. */
const char *arch_write(arch_t *a, const void *data, uint32_t len);
/* Все файлы архива уже прошли. */
bool arch_done(const arch_t *a);
