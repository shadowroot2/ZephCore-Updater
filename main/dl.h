#pragma once
#include <stdint.h>
/* Скачать URL в fw_store, с переадресацией, при обрыве до 3 попыток. NULL при успехе. */
const char *dl_to_store(const char *url, uint32_t size);
/* То же, но через intake: файл может оказаться общим архивом. */
const char *dl_to_intake(const char *url, uint32_t size, const char *name);
