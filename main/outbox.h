#pragma once
/* Итоги заливки, которые не дошли до Telegram. Лежат в памяти прошивок и переживают
 * перезагрузку. Звать под op_try(), кроме outbox_any(). */
#include <stdbool.h>

void outbox_load(void);
/* Не поместится - вытеснит самые старые: они есть в журнале. */
void outbox_add(const char *text);
bool outbox_any(void);
const char *outbox_text(void); /* все итоги одним текстом, старые первыми */
void outbox_clear(void);
