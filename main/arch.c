#include "arch.h"

#include <string.h>

static uint16_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | (uint32_t)le16(p + 2) << 16; }

#define SIG_FILE 0x04034b50 /* заголовок файла */
#define SIG_DIR  0x02014b50 /* оглавление в конце: файлов больше нет */

static bool ends(const char *s, size_t n, const char *suffix)
{
	const size_t k = strlen(suffix);

	return n >= k && memcmp(s + n - k, suffix, k) == 0;
}

int arch_probe(const uint8_t *p, uint32_t len)
{
	if (len < 30) {
		return len >= 4 && le32(p) != SIG_FILE ? 0 : -1;
	}
	if (le32(p) != SIG_FILE) {
		return 0;
	}
	const uint32_t n = le16(p + 26);
	const char *name = (const char *)p + 30;

	if (30 + n > ARCH_HEAD) {
		return 1; /* в OTA-пакете имена короткие */
	}
	if (len < 30 + n) {
		return -1;
	}
	/* Сам OTA-пакет: manifest.json, .dat и .bin */
	return !(ends(name, n, "manifest.json") || ends(name, n, ".dat") ||
		 (ends(name, n, ".bin") && !ends(name, n, "-update.bin")));
}

void arch_begin(arch_t *a, const arch_cb_t *cb)
{
	memset(a, 0, sizeof(*a));
	a->cb = cb;
}

bool arch_done(const arch_t *a) { return a->st == ARCH_END; }

static void next_file(arch_t *a)
{
	if (a->want) {
		a->cb->close();
	}
	a->want = false;
	a->st = ARCH_HDR;
	a->n = 0;
}

/* Имя прочитано: решаем, нужен ли файл. */
static const char *enter(arch_t *a)
{
	const uint16_t flags = le16(a->hdr + 6);
	const char *base = strrchr(a->name, '/');

	base = base ? base + 1 : a->name;
	if (flags & 1) {
		return "Архив с паролем, нужен обычный";
	}
	/* Размер неизвестен заранее или файл сжат. Папка размера не имеет. */
	if (base[0] && (le16(a->hdr + 8) != 0 || (flags & 8) || le32(a->hdr + 18) != le32(a->hdr + 22))) {
		return "Архив со сжатием не поддерживаю. Собери без сжатия: zip -0 zoo.zip *.zip";
	}
	a->size = a->left = le32(a->hdr + 18);
	if (a->size == UINT32_MAX) {
		return "Архив слишком большой";
	}
	/* Finder кладёт рядом служебные "__MACOSX/._имя" */
	a->want = base[0] && base[0] != '.' && a->cb->open(base, a->size);
	a->st = ARCH_EXTRA;
	a->n = 0;
	return NULL;
}

const char *arch_write(arch_t *a, const void *data, uint32_t len)
{
	const uint8_t *p = data;

	for (;;) {
		/* Пустые части проходим и без новых байт. */
		if (a->st == ARCH_NAME && a->n == a->nlen) {
			const char *err = enter(a);

			if (err) {
				return err;
			}
		}
		if (a->st == ARCH_EXTRA && a->n == a->elen) {
			a->st = ARCH_DATA;
		}
		if (a->st == ARCH_DATA && a->left == 0) {
			next_file(a);
		}
		if (!len || a->st == ARCH_END) {
			return NULL;
		}
		uint32_t k = 1;

		switch (a->st) {
		case ARCH_HDR:
			a->hdr[a->n++] = *p;
			if (a->n == 4 && le32(a->hdr) != SIG_FILE) {
				if (le32(a->hdr) != SIG_DIR) {
					return "Архив повреждён";
				}
				a->st = ARCH_END;
			} else if (a->n == sizeof(a->hdr)) {
				a->nlen = le16(a->hdr + 26);
				a->elen = le16(a->hdr + 28);
				if (a->nlen >= sizeof(a->name)) {
					return "Слишком длинное имя файла в архиве";
				}
				memset(a->name, 0, sizeof(a->name));
				a->st = ARCH_NAME;
				a->n = 0;
			}
			break;
		case ARCH_NAME:
			a->name[a->n++] = (char)*p;
			break;
		case ARCH_EXTRA:
			a->n++;
			break;
		case ARCH_DATA:
			k = len < a->left ? len : a->left;
			if (a->want) {
				a->cb->data(p, k);
			}
			a->left -= k;
			break;
		case ARCH_END:
			break;
		}
		p += k;
		len -= k;
	}
}
