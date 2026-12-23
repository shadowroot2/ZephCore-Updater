#pragma once
/* Ответы на вопросы по документации ZephCore через Gemini API. Только отвечает: ни прошивать,
 * ни менять настройки не умеет. */
#include <stddef.h>

/* Спросить. NULL при успехе (ответ в out), иначе текст ошибки. Звать под op_try(). */
/* Перечитать документацию с GitHub при следующем вопросе. */
void ai_refresh(void);
const char *ai_ask(const char *question, char *out, size_t len);
