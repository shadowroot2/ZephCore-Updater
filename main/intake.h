#pragma once
/* Приём присланного файла. Обычная прошивка ложится в fw_store, а общий архив с прошивками разбирается на лету, и
 * файлы из него сразу сохраняются в память. Что пришло, видно по содержимому. Звать под op_try(). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define INTAKE_MAX (20 * 1024 * 1024) /* больше бот Telegram скачать не может */

/* again - та же загрузка после обрыва связи: что уже сохранили, помним. */
const char *intake_begin(const char *name, uint32_t size, bool again);
/* Ошибка окончательная: повторять загрузку незачем. */
const char *intake_write(const void *data, uint32_t len);
bool intake_complete(void);
/* Пришёл общий архив: вместо core_file_done() звать intake_done(). */
bool intake_archive(void);
/* Итог для человека, err - чем кончилась загрузка. false - сохранилось не всё или ничего. */
bool intake_done(const char *err, char *out, size_t len);
/* Что из последнего архива залить узлу: номер в памяти. BATCH_ASK - файл выбирает человек, BATCH_NONE - предложить
 * нечего или этот файл в узле уже стоит. Плату своего компаньона, если её ещё не спрашивали, берём из журнала. */
int intake_plan(int node);
/* Скольким из найденных узлов есть что залить. */
int intake_plans(void);
/* Поставить их все в очередь для batch_run(). NULL при успехе. */
const char *intake_queue(void);
/* Номер итога (op_status_t.res_id) последнего архива, 0 - архива не было. */
uint32_t intake_res_id(void);
