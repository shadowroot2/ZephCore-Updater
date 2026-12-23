#pragma once
#include <stddef.h>
#include <stdint.h>
/* Залить -update.bin в ESP32-репитер через его точку. NULL при успехе.
 * node - имя узла из /identity. Домашняя сеть восстанавливается всегда. */
const char *wifi_ota_flash(const uint8_t bssid[6], char *node, size_t node_len);
