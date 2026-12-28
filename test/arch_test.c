/* Общий архив: test/arch_test [архив] [файл…] - нарезает кусками разной длины и сверяет с файлами рядом.
 * cc -Wall -Wextra -I main test/arch_test.c main/arch.c -o test/arch_test && test/arch_test */
#include "arch.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t z[8192], got[8192];
static uint32_t zn, gotn, want_size;
static int opened, closed;
static char names[512];

static bool on_open(const char *name, uint32_t size)
{
	strcat(strcat(names, name), ";");
	want_size = size;
	gotn = 0;
	opened++;
	return strstr(name, ".zip") != NULL;
}
static void on_data(const void *d, uint32_t n) { assert(gotn + n <= sizeof(got)); memcpy(got + gotn, d, n); gotn += n; }
static void on_close(void)
{
	assert(gotn == want_size);
	for (uint32_t i = 0; i < gotn; i++) assert(got[i] == (uint8_t)(i * 7 + gotn));
	closed++;
}
static const arch_cb_t CB = { on_open, on_data, on_close };

static void le(uint32_t v, int n) { while (n--) { z[zn++] = v; v >>= 8; } }
static void file(const char *name, uint32_t size, int method, int flags, int extra)
{
	le(0x04034b50, 4); le(20, 2); le(flags, 2); le(method, 2); le(0, 4); le(0, 4); le(size, 4); le(size, 4);
	le(strlen(name), 2); le(extra, 2);
	memcpy(z + zn, name, strlen(name)); zn += strlen(name);
	for (int i = 0; i < extra; i++) z[zn++] = 0x50;
	for (uint32_t i = 0; i < size; i++) z[zn++] = (uint8_t)(i * 7 + size);
}
static void end(void) { le(0x02014b50, 4); for (int i = 0; i < 60; i++) z[zn++] = i; }

static const char *run(uint32_t step)
{
	arch_t a;
	const char *err = NULL;

	opened = closed = 0; names[0] = 0;
	arch_begin(&a, &CB);
	for (uint32_t i = 0; !err && i < zn; i += step) err = arch_write(&a, z + i, zn - i < step ? zn - i : step);
	return err ? err : arch_done(&a) ? NULL : "нет конца";
}

/* Настоящий архив: каждый файл внутри совпадает с тем, что лежит в той же папке. */
static FILE *side;
static char dir[512];
static int same;
static bool r_open(const char *name, uint32_t size)
{
	char p[800];

	(void)size;
	snprintf(p, sizeof(p), "%s/%s", dir, name);
	side = fopen(p, "rb");
	assert(side);
	return true;
}
static void r_data(const void *d, uint32_t n)
{
	uint8_t *b = malloc(n);

	assert(fread(b, 1, n, side) == n && memcmp(b, d, n) == 0);
	free(b);
}
static void r_close(void) { assert(fgetc(side) == EOF); fclose(side); same++; }

int main(int argc, char **argv)
{
	/* Папки, служебные файлы Finder, пустой файл, лишнее поле, чужой файл, вложенная папка. */
	file("zoo/", 0, 0, 0, 0);
	file("zoo/a-OTA-1.zip", 1000, 0, 0, 28);
	file("__MACOSX/zoo/._a-OTA-1.zip", 40, 0, 0, 0);
	file("readme.txt", 5, 0, 0, 0);
	file("empty.zip", 0, 0, 0, 3);
	file("x/y/b-OTA-2.zip", 3000, 0, 0x800, 0);
	end();
	for (uint32_t step = 1; step < 5000; step += step < 40 ? 1 : 97) {
		assert(!run(step));
		assert(opened == 4 && closed == 3 && !strcmp(names, "a-OTA-1.zip;readme.txt;empty.zip;b-OTA-2.zip;"));
	}
	const uint32_t full = zn;

	zn = full - 70; /* оборван внутри последнего файла */
	assert(run(100) && closed == 2);
	zn = full;
	z[0] = 'x';
	assert(run(100) && arch_probe(z, zn) == 0);

	/* Чего не умеем - говорим. */
	zn = 0; file("a-OTA-1.zip", 10, 8, 0, 0); end(); assert(strstr(run(7), "сжат"));
	zn = 0; file("a-OTA-1.zip", 10, 0, 8, 0); end(); assert(strstr(run(7), "сжат"));
	zn = 0; file("a-OTA-1.zip", 10, 0, 1, 0); end(); assert(strstr(run(7), "парол"));

	/* Отличаем архив от самого OTA-пакета. */
	zn = 0; file("a-OTA-1.zip", 10, 0, 0, 0);
	assert(arch_probe(z, zn) == 1 && arch_probe(z, 3) == -1 && arch_probe(z, 35) == -1 && arch_probe(z, 41) == 1);
	zn = 0; file("app.bin", 10, 0, 0, 0); assert(arch_probe(z, zn) == 0);
	zn = 0; file("app.dat", 10, 0, 0, 0); assert(arch_probe(z, zn) == 0);
	zn = 0; file("manifest.json", 10, 0, 0, 0); assert(arch_probe(z, zn) == 0);
	zn = 0; file("heltec-repeater-update.bin", 10, 0, 0, 0); assert(arch_probe(z, zn) == 1);
	assert(arch_probe((const uint8_t *)"PK\5\6", 4) == 0 && arch_probe((const uint8_t *)"\x3d\xb8\xf3\x96", 4) == 0);

	if (argc > 1) {
		static const arch_cb_t REAL = { r_open, r_data, r_close };
		static uint8_t b[4096];
		FILE *f = fopen(argv[1], "rb");
		arch_t a;
		size_t n;

		assert(f);
		snprintf(dir, sizeof(dir), "%s", argv[1]);
		*strrchr(dir, '/') = 0;
		n = fread(b, 1, sizeof(b), f);
		assert(arch_probe(b, n) == 1);
		arch_begin(&a, &REAL);
		for (; n; n = fread(b, 1, 1 + rand() % sizeof(b), f)) assert(!arch_write(&a, b, n));
		assert(arch_done(&a));
		fclose(f);
		printf("%s: файлов %d, все совпали\n", argv[1], same);
		for (int i = 2; i < argc; i++) { /* отдельные прошивки архивом не считаем */
			f = fopen(argv[i], "rb");
			assert(f);
			n = fread(b, 1, sizeof(b), f);
			assert(arch_probe(b, n) == 0);
			fclose(f);
		}
	}
	puts("общий архив: все проверки прошли");
	return 0;
}
