#pragma once
#include <stdint.h>
/* Скачать URL в fw_store, с переадресацией. NULL при успехе. */
const char *dl_to_store(const char *url, uint32_t size);
