#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"

/* POST-запрос к Bot API. Забирает владение body. Возвращает "result" вместе с
 * корнем в *root (освободить cJSON_Delete(*root)) или NULL. */
cJSON *tg_call(const char *method, cJSON *body, int timeout_ms, cJSON **root);
/* HTTP-код последнего ответа, 0 - связи не было. */
int tg_last_status(void);
/* Отправить сообщение админу; kb - inline_keyboard или NULL (забирает владение).
 * Возвращает message_id или 0. */
int tg_send(const char *text, cJSON *kb);
void tg_edit(int msg_id, const char *text, cJSON *kb);
/* Скачать файл в fw_store. NULL при успехе. */
const char *tg_download(const char *file_id, uint32_t size);
