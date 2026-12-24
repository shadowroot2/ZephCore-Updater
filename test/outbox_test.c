/* Недоставленные итоги без платы.
 * cc -Wall -Wextra -DOUTBOX_PATH='"/tmp/zu-outbox"' -I test/stub -I main test/outbox_test.c \
 *    main/outbox.c -o test/outbox_test && test/outbox_test */
#include "outbox.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
	static char big[1700], huge[4000];

	unlink(OUTBOX_PATH);
	outbox_load();
	assert(!outbox_any());
	outbox_add("");
	assert(!outbox_any());

	outbox_add("✅ Первый");
	outbox_add("❌ Второй");
	assert(strcmp(outbox_text(), "✅ Первый\n\n➖➖➖\n\n❌ Второй") == 0);
	outbox_load(); /* перезагрузка */
	assert(strcmp(outbox_text(), "✅ Первый\n\n➖➖➖\n\n❌ Второй") == 0);

	/* Место кончилось: уходят старые, новый итог цел. */
	memset(big, 'a', sizeof(big) - 1);
	outbox_add(big);
	outbox_add(big);
	assert(strstr(outbox_text(), "Первый")); /* пока помещается всё */
	memset(big, 'b', sizeof(big) - 1);
	outbox_add(big);
	assert(strlen(outbox_text()) < 3500 && !strstr(outbox_text(), "Второй"));
	assert(strcmp(outbox_text() + strlen(outbox_text()) - strlen(big), big) == 0);
	for (int i = 0; i < 20; i++) {
		outbox_add(big);
	}
	memset(huge, 'c', sizeof(huge) - 1);
	outbox_add(huge);
	assert(!strchr(outbox_text(), 'c') && strstr(outbox_text(), big));

	outbox_clear();
	assert(!outbox_any() && access(OUTBOX_PATH, F_OK) != 0);
	outbox_load();
	assert(!outbox_any());
	puts("недоставленные итоги: все проверки прошли");
	return 0;
}
