/* BLE-клиент Nordic Legacy DFU для загрузчика Adafruit/OTAFIX.
 * Протокол сверен с lib/sdk11/.../dfu_transport_ble.c и dfu_single_bank.c OTAFIX. */
#include "ble.h"
#include "fw_store.h"
#include "nodes.h"

#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"

static const char *TAG = "ble";

/* 0000xxxx-1212-efde-1523-785feabcd123, младший байт первый */
#define DFU_UUID(x)                                                                          \
	BLE_UUID128_INIT(0x23, 0xd1, 0xbc, 0xea, 0x5f, 0x78, 0x23, 0x15, 0xde, 0xef, 0x12,   \
			 0x12, (x) & 0xff, (x) >> 8, 0x00, 0x00)
static const ble_uuid128_t UUID_SVC = DFU_UUID(0x1530);
static const ble_uuid128_t UUID_CTRL = DFU_UUID(0x1531);
static const ble_uuid128_t UUID_PKT = DFU_UUID(0x1532);
static const ble_uuid128_t UUID_REV = DFU_UUID(0x1534);
/* Nordic UART: по нему узнаём компаньонов MeshCore/ZephCore и говорим с ними */
#define NUS_UUID(x)                                                                          \
	BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3,   \
			 0xb5, (x), 0x00, 0x40, 0x6e)
static const ble_uuid128_t UUID_NUS = NUS_UUID(1);
static const ble_uuid128_t UUID_NUS_RX = NUS_UUID(2); /* мы пишем узлу */
static const ble_uuid128_t UUID_NUS_TX = NUS_UUID(3); /* узел отвечает уведомлениями */

enum { OP_START = 1, OP_INIT, OP_RECV, OP_VALIDATE, OP_ACTIVATE, OP_RESET, OP_PRN = 8,
       OP_RESP = 16, OP_RCPT = 17 };
enum { RESP_OK = 1, RESP_BAD_STATE = 2, RESP_LINK_LOST = -1, RESP_TIMEOUT = -2 };

#define PRN_WINDOW 8   /* пакетов между подтверждениями: очередь загрузчика невелика */
#define MAX_PKT    244 /* MTU 247 - 3 */

typedef struct { uint8_t len, d[20]; } note_t; /* len == 0: связь потеряна */
typedef struct { uint8_t len, d[180]; } frame_t; /* кадр компаньона, MAX_FRAME_SIZE 176 */

/* app/CompanionProtocol.h */
enum { CMD_DEVICE_QUERY = 0x16, CMD_RUN_CLI = 0x42, PKT_ERROR = 0x01, PKT_DEVICE_INFO = 0x0D,
       PKT_CLI_REPLY = 0x1D, PROTO_CLI = 14,
       CMD_GET_BATT = 0x14, PKT_BATTERY = 0x0C,
       CMD_SET_TIME = 0x06, CMD_ADVERT = 0x07, PKT_OK = 0x00 };
#define NO_ADDR 0xFF /* addr_type: узла в эфире не видели */

static SemaphoreHandle_t s_sync, s_op, s_upd, s_enc;
static QueueHandle_t s_notes, s_frames;
#define SEC_WAIT (-1) /* сопряжение ещё не закончилось */
static volatile int s_sec_rc, s_reason; /* чем кончилось сопряжение и почему оборвалась связь */
static uint32_t s_pin;
static uint16_t s_nus_rx, s_nus_tx;
static volatile int s_op_rc;
static volatile bool s_connected;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_svc_start, s_svc_end, s_ctrl, s_pkt, s_rev, s_cccd, s_sc;
static uint8_t s_own_addr;
static uint16_t s_revision;
static char s_boot_ver[48];

static ble_dev_t *s_found;
static int s_found_n, s_found_max;

/* ---------- Инициализация ---------- */

void ble_store_config_init(void); /* в заголовках NimBLE его нет */

static void on_sync(void)
{
	ble_hs_util_ensure_addr(0);
	ble_hs_id_infer_auto(0, &s_own_addr);
	xSemaphoreGive(s_sync);
}

static void host_task(void *arg)
{
	nimble_port_run();
	nimble_port_freertos_deinit();
}

void ble_init(void)
{
	s_sync = xSemaphoreCreateBinary();
	s_op = xSemaphoreCreateBinary();
	s_upd = xSemaphoreCreateBinary();
	s_enc = xSemaphoreCreateBinary();
	s_notes = xQueueCreate(16, sizeof(note_t));
	s_frames = xQueueCreate(6, sizeof(frame_t));
	esp_log_level_set("NimBLE", ESP_LOG_WARN); /* иначе в логе каждый пакет */
	ESP_ERROR_CHECK(nimble_port_init());
	ble_hs_cfg.sync_cb = on_sync;
	/* Компаньон требует сопряжения с PIN и запоминания: PIN «вводим» мы, как телефон. */
	ble_hs_cfg.sm_io_cap = BLE_HS_IO_KEYBOARD_ONLY;
	ble_hs_cfg.sm_bonding = 1;
	ble_hs_cfg.sm_mitm = 1;
	ble_hs_cfg.sm_sc = 1;
	ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC;
	ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC;
	ble_hs_cfg.store_status_cb = ble_store_util_status_rr; /* нет места - забыть самого старого */
	ble_store_config_init();
	ble_att_set_preferred_mtu(247);
	nimble_port_freertos_init(host_task);
	xSemaphoreTake(s_sync, portMAX_DELAY);
}

/* Операции NimBLE асинхронные: колбэк отдаёт семафор, вызвавший его ждёт. */
static void op_done(int rc)
{
	s_op_rc = rc;
	xSemaphoreGive(s_op);
}

static int op_wait(int start_rc, uint32_t ms)
{
	if (start_rc != 0) {
		return start_rc;
	}
	return xSemaphoreTake(s_op, pdMS_TO_TICKS(ms)) ? s_op_rc : BLE_HS_ETIMEOUT;
}

#define OP(call, ms) (xSemaphoreTake(s_op, 0), op_wait((call), (ms)))

/* ---------- Поиск ---------- */

static int scan_event(struct ble_gap_event *ev, void *arg)
{
	struct ble_hs_adv_fields f;

	if (ev->type == BLE_GAP_EVENT_DISC_COMPLETE) {
		op_done(0);
		return 0;
	}
	if (ev->type != BLE_GAP_EVENT_DISC ||
	    ble_hs_adv_parse_fields(&f, ev->disc.data, ev->disc.length_data) != 0) {
		return 0;
	}

	bool dfu = false, nus = false;

	for (int i = 0; i < f.num_uuids128; i++) {
		dfu |= ble_uuid_cmp(&f.uuids128[i].u, &UUID_SVC.u) == 0;
		nus |= ble_uuid_cmp(&f.uuids128[i].u, &UUID_NUS.u) == 0;
	}

	/* Загрузчик узнаём и по имени: так найдётся и сборка без UUID в рекламе. */
	if (f.name_len > 4 && memcmp(f.name + f.name_len - 4, "_DFU", 4) == 0) {
		dfu = true;
	}

	ble_dev_t *d = NULL;

	for (int i = 0; i < s_found_n; i++) {
		if (memcmp(s_found[i].addr, ev->disc.addr.val, 6) == 0) {
			d = &s_found[i];
		}
	}
	if (!d) {
		/* Имя компаньона приходит отдельно, в scan response: запись уже есть. */
		if (!dfu && !nus) {
			return 0;
		}
		if (s_found_n < s_found_max) {
			d = &s_found[s_found_n++];
		}
		/* Список полон: узел в OTA важнее обычного, иначе в людном месте его не увидим. */
		for (int i = 0; !d && dfu && i < s_found_n; i++) {
			d = s_found[i].dfu ? NULL : &s_found[i];
		}
		if (!d) {
			return 0;
		}
		memset(d, 0, sizeof(*d));
		memcpy(d->addr, ev->disc.addr.val, 6);
		d->addr_type = ev->disc.addr.type;
	}
	d->rssi = ev->disc.rssi;
	d->dfu |= dfu;
	d->companion |= nus;
	if (f.name_len) {
		int n = f.name_len < sizeof(d->name) ? f.name_len : sizeof(d->name) - 1;

		memcpy(d->name, f.name, n);
		d->name[n] = 0;
	}
	return 0;
}

static volatile bool s_scanning;

int ble_scan_found(void) { return s_scanning ? s_found_n : -1; }

int ble_scan(ble_dev_t *out, int max, uint32_t ms)
{
	struct ble_gap_disc_params p = { .itvl = 160, .window = 80, .passive = 0 };

	s_found = out;
	s_found_n = 0;
	s_found_max = max;
	s_scanning = true;
	int rc = OP(ble_gap_disc(s_own_addr, ms, &p, scan_event, NULL), ms + 3000);

	if (rc != 0) {
		ESP_LOGE(TAG, "поиск: %d", rc);
		ble_gap_disc_cancel();
	}
	s_scanning = false;
	for (int i = 1; i < s_found_n; i++) {
		for (int j = i; j > 0 && out[j].rssi > out[j - 1].rssi; j--) {
			ble_dev_t t = out[j];

			out[j] = out[j - 1];
			out[j - 1] = t;
		}
	}
	return s_found_n;
}

/* ---------- Соединение и GATT ---------- */

static int conn_event(struct ble_gap_event *ev, void *arg)
{
	static frame_t f; /* колбэк зовёт одна задача NimBLE */
	note_t n = { 0 };

	switch (ev->type) {
	case BLE_GAP_EVENT_CONNECT:
		if (ev->connect.status == 0) {
			s_conn = ev->connect.conn_handle;
			s_connected = true;
		}
		op_done(ev->connect.status);
		break;
	case BLE_GAP_EVENT_DISCONNECT:
		ESP_LOGI(TAG, "отключение, причина 0x%x", ev->disconnect.reason);
		s_reason = ev->disconnect.reason;
		s_connected = false;
		s_conn = BLE_HS_CONN_HANDLE_NONE;
		xQueueSend(s_notes, &n, 0);
		f.len = 0;
		if (!xQueueSend(s_frames, &f, 0)) { /* полна: обрыв важнее старых кадров */
			xQueueReset(s_frames);
			xQueueSend(s_frames, &f, 0);
		}
		op_done(BLE_HS_ENOTCONN);
		xSemaphoreGive(s_enc);
		break;
	case BLE_GAP_EVENT_CONN_UPDATE:
		/* Свой семафор: узел может менять параметры и сам, в любой момент. */
		if (ev->conn_update.status == 0) {
			xSemaphoreGive(s_upd);
		}
		break;
	case BLE_GAP_EVENT_PASSKEY_ACTION:
		if (ev->passkey.params.action == BLE_SM_IOACT_INPUT) {
			struct ble_sm_io io = { .action = BLE_SM_IOACT_INPUT, .passkey = s_pin };

			ble_sm_inject_io(ev->passkey.conn_handle, &io);
		}
		break;
	case BLE_GAP_EVENT_ENC_CHANGE:
		/* Свой семафор: защиту может начать и сам узел, посреди другой операции. */
		s_sec_rc = ev->enc_change.status;
		xSemaphoreGive(s_enc);
		break;
	case BLE_GAP_EVENT_NOTIFY_RX:
		if (s_nus_tx && ev->notify_rx.attr_handle == s_nus_tx) {
			uint16_t len = 0;

			ble_hs_mbuf_to_flat(ev->notify_rx.om, f.d, sizeof(f.d), &len);
			f.len = len;
			if (len) {
				xQueueSend(s_frames, &f, 0);
			}
		} else if (ev->notify_rx.attr_handle == s_ctrl) {
			uint16_t len = 0;

			ble_hs_mbuf_to_flat(ev->notify_rx.om, n.d, sizeof(n.d), &len);
			n.len = len;
			if (len) {
				xQueueSend(s_notes, &n, 0);
			}
		}
		break;
	}
	return 0;
}

static int mtu_cb(uint16_t c, const struct ble_gatt_error *e, uint16_t mtu, void *arg)
{
	op_done(e->status);
	return 0;
}

static int svc_cb(uint16_t c, const struct ble_gatt_error *e, const struct ble_gatt_svc *s,
		  void *arg)
{
	if (e->status == 0) {
		s_svc_start = s->start_handle;
		s_svc_end = s->end_handle;
	} else {
		op_done(e->status == BLE_HS_EDONE ? 0 : e->status);
	}
	return 0;
}

static int chr_cb(uint16_t c, const struct ble_gatt_error *e, const struct ble_gatt_chr *ch,
		  void *arg)
{
	if (e->status != 0) {
		op_done(e->status == BLE_HS_EDONE ? 0 : e->status);
	} else if (ble_uuid_cmp(&ch->uuid.u, &UUID_CTRL.u) == 0) {
		s_ctrl = ch->val_handle;
	} else if (ble_uuid_cmp(&ch->uuid.u, &UUID_PKT.u) == 0) {
		s_pkt = ch->val_handle;
	} else if (ble_uuid_cmp(&ch->uuid.u, &UUID_REV.u) == 0) {
		s_rev = ch->val_handle;
	} else if (ble_uuid_cmp(&ch->uuid.u, &UUID_NUS_RX.u) == 0) {
		s_nus_rx = ch->val_handle;
	} else if (ble_uuid_cmp(&ch->uuid.u, &UUID_NUS_TX.u) == 0) {
		s_nus_tx = ch->val_handle;
	}
	return 0;
}

static int dsc_cb(uint16_t c, const struct ble_gatt_error *e, uint16_t chr,
		  const struct ble_gatt_dsc *d, void *arg)
{
	if (e->status != 0) {
		op_done(e->status == BLE_HS_EDONE ? 0 : e->status);
	} else if (!s_cccd && ble_uuid_u16(&d->uuid.u) == BLE_GATT_DSC_CLT_CFG_UUID16) {
		s_cccd = d->handle; /* первый после характеристики - её собственный */
	}
	return 0;
}

static int write_cb(uint16_t c, const struct ble_gatt_error *e, struct ble_gatt_attr *a,
		    void *arg)
{
	op_done(e->status);
	return 0;
}

static int read_cb(uint16_t c, const struct ble_gatt_error *e, struct ble_gatt_attr *a,
		   void *arg)
{
	uint8_t v[2] = { 0 };

	if (e->status == 0) {
		ble_hs_mbuf_to_flat(a->om, v, sizeof(v), NULL);
		s_revision = v[0] | v[1] << 8;
	}
	op_done(e->status);
	return 0;
}

static int sc_cb(uint16_t c, const struct ble_gatt_error *e, const struct ble_gatt_chr *ch,
		 void *arg)
{
	if (e->status == 0) {
		s_sc = ch->val_handle;
	} else {
		op_done(e->status == BLE_HS_EDONE ? 0 : e->status);
	}
	return 0;
}

static int ver_cb(uint16_t c, const struct ble_gatt_error *e, struct ble_gatt_attr *a, void *arg)
{
	if (e->status == 0) {
		uint16_t len = 0;

		ble_hs_mbuf_to_flat(a->om, s_boot_ver, sizeof(s_boot_ver) - 1, &len);
		s_boot_ver[len] = 0;
	} else {
		op_done(e->status == BLE_HS_EDONE ? 0 : e->status);
	}
	return 0;
}

static int write_rsp(uint16_t handle, const void *d, uint16_t len)
{
	return OP(ble_gattc_write_flat(s_conn, handle, d, len, write_cb, NULL), 10000);
}

/* Запись без ответа: когда кончились буферы NimBLE, ждём и повторяем. */
static int write_pkt(const void *d, uint16_t len)
{
	for (int i = 0; i < 1000 && s_connected; i++) {
		int rc = ble_gattc_write_no_rsp_flat(s_conn, s_pkt, d, len);

		if (rc != BLE_HS_ENOMEM && rc != BLE_HS_EBUSY) {
			return rc;
		}
		vTaskDelay(1);
	}
	return BLE_HS_ENOTCONN;
}

static void link_close(void)
{
	if (s_connected) {
		ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
	}
	for (int i = 0; i < 50 && s_connected; i++) {
		vTaskDelay(pdMS_TO_TICKS(100));
	}
}

/* Обход бага OTAFIX (issue #64). После ACTIVATE загрузчик рвёт связь и параллельно пишет во
 * flash отметку "приложение рабочее". Обработчик разрыва читает системные атрибуты, и если
 * клиент их не писал, загрузчик сбрасывается посреди записи: образ цел, а отметки нет.
 * 1) Пишем Service Changed CCCD, как это делает iOS. */
static void write_sys_attr(void)
{
	const ble_uuid16_t sc = BLE_UUID16_INIT(0x2A05);
	const uint8_t indicate[2] = { 2, 0 };
	int rc;

	s_sc = 0;
	rc = OP(ble_gattc_disc_chrs_by_uuid(s_conn, 1, 0xffff, &sc.u, sc_cb, NULL), 15000);
	if (rc == 0 && s_sc) {
		/* У SoftDevice CCCD идёт сразу за значением характеристики. */
		rc = write_rsp(s_sc + 1, indicate, sizeof(indicate));
	}
	ESP_LOGI(TAG, "Service Changed: атрибут %u, результат %d", s_sc, rc);
}

/* 2) Интервал около секунды: разрыв завершится не раньше следующего сеанса связи, а стирание
 * и запись страницы занимают около 100 мс. */
static void slow_link(void)
{
	struct ble_gap_upd_params p = {
		.itvl_min = 800, .itvl_max = 800, .latency = 0, .supervision_timeout = 1000,
	};
	struct ble_gap_conn_desc d = { 0 };

	xSemaphoreTake(s_upd, 0);
	int rc = ble_gap_update_params(s_conn, &p);

	if (rc == 0) {
		xSemaphoreTake(s_upd, pdMS_TO_TICKS(5000));
	}
	ble_gap_conn_find(s_conn, &d);
	ESP_LOGI(TAG, "интервал связи %u мс, результат %d", d.conn_itvl * 5 / 4, rc);
}

/* Загрузчик рвёт связь сам. Встречный разрыв мог бы помешать ему сохранить настройки. */
static void link_wait_close(void)
{
	for (int i = 0; i < 120 && s_connected; i++) {
		vTaskDelay(pdMS_TO_TICKS(100));
	}
	link_close();
}

static const char *link_connect(const ble_dev_t *dev)
{
	ble_addr_t a = { .type = dev->addr_type };
	struct ble_gap_conn_params cp = {
		.scan_itvl = 16, .scan_window = 16, .itvl_min = 12, .itvl_max = 24,
		.supervision_timeout = 400,
	};

	memcpy(a.val, dev->addr, 6);
	s_svc_start = s_svc_end = s_ctrl = s_pkt = s_rev = s_cccd = s_revision = 0;
	s_nus_rx = s_nus_tx = 0;
	xQueueReset(s_frames);

	/* Связь нередко рвётся сразу после соединения (0x3e). NimBLE умеет переподключаться сам, но
	 * молча, и мы остались бы со старым номером соединения: это выключено, повторяем здесь. */
	for (int i = 0; i < 4; i++) {
		s_reason = 0;
		s_sec_rc = SEC_WAIT;
		xSemaphoreTake(s_enc, 0);
		int rc = OP(ble_gap_connect(s_own_addr, &a, 15000, &cp, conn_event, NULL), 18000);

		if (rc != 0) {
			ESP_LOGW(TAG, "соединение: %d", rc);
			ble_gap_conn_cancel();
			break;
		}
		xQueueReset(s_notes);
		/* Отказ от большого MTU не ошибка: пойдём пакетами по 20 байт. */
		if (OP(ble_gattc_exchange_mtu(s_conn, mtu_cb, NULL), 10000) != 0) {
			vTaskDelay(pdMS_TO_TICKS(200)); /* событие об обрыве приходит чуть позже */
		}
		if (s_connected) {
			xQueueReset(s_frames);
			return NULL;
		}
		ESP_LOGW(TAG, "связь сорвалась в начале, причина 0x%x", s_reason);
		vTaskDelay(pdMS_TO_TICKS(500));
	}
	return "Не смог подключиться по BLE";
}

static const char *link_open(const ble_dev_t *dev)
{
	const uint8_t on[2] = { 1, 0 };
	const ble_uuid16_t ver = BLE_UUID16_INIT(0x2A26); /* Firmware Revision */
	const char *err = link_connect(dev);

	if (err) {
		return err;
	}
	if (OP(ble_gattc_disc_svc_by_uuid(s_conn, &UUID_SVC.u, svc_cb, NULL), 15000) != 0 ||
	    !s_svc_start ||
	    OP(ble_gattc_disc_all_chrs(s_conn, s_svc_start, s_svc_end, chr_cb, NULL), 15000) != 0 ||
	    !s_ctrl || !s_pkt ||
	    OP(ble_gattc_disc_all_dscs(s_conn, s_ctrl, s_svc_end, dsc_cb, NULL), 15000) != 0 ||
	    !s_cccd) {
		link_close();
		return "На устройстве нет сервиса DFU";
	}
	/* 0x0001 отвечает приложение, а не загрузчик: прошивать его нельзя. */
	if (s_rev && OP(ble_gattc_read(s_conn, s_rev, read_cb, NULL), 10000) == 0 &&
	    s_revision == 1) {
		link_close();
		return "Узел ещё не в режиме OTA, отправь start ota";
	}
	/* Только для диагностики: без версии тоже работаем. */
	s_boot_ver[0] = 0;
	(void)OP(ble_gattc_read_by_uuid(s_conn, 1, 0xffff, &ver.u, ver_cb, NULL), 10000);
	ESP_LOGI(TAG, "загрузчик: %s, ревизия DFU 0x%04x", s_boot_ver, s_revision);

	if (write_rsp(s_cccd, on, sizeof(on)) != 0) {
		link_close();
		return "Не включились уведомления DFU";
	}
	write_sys_attr();
	return NULL;
}

/* ---------- Протокол DFU ---------- */

static int wait_resp(uint8_t op, uint32_t ms)
{
	note_t n;
	TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(ms);

	for (;;) {
		int32_t left = (int32_t)(end - xTaskGetTickCount());

		if (left <= 0 || !xQueueReceive(s_notes, &n, left)) {
			return RESP_TIMEOUT;
		}
		if (n.len == 0) {
			return RESP_LINK_LOST;
		}
		if (n.len >= 3 && n.d[0] == OP_RESP && n.d[1] == op) {
			return n.d[2];
		}
	}
}

static bool ctrl(const uint8_t *d, uint16_t len) { return write_rsp(s_ctrl, d, len) == 0; }
#define CTRL(...) ctrl((const uint8_t[]){ __VA_ARGS__ }, sizeof((const uint8_t[]){ __VA_ARGS__ }))

static const char *send_image(const fw_info_t *fw, ble_progress_fn progress)
{
	uint8_t buf[MAX_PKT];
	int mtu = ble_att_mtu(s_conn);
	/* Загрузчик пишет словами: длина пакета кратна 4. */
	uint32_t pkt = mtu > 23 ? (uint32_t)(mtu - 3) & ~3u : 20;
	uint32_t acked = 0, in_window = 0;
	note_t n;

	pkt = pkt > MAX_PKT ? MAX_PKT : pkt;
	ESP_LOGI(TAG, "MTU %d, пакет %u", mtu, (unsigned)pkt);

	for (uint32_t off = 0; off < fw->img_size;) {
		uint32_t len = fw->img_size - off;

		len = len > pkt ? pkt : len;
		if (fw_store_read(off, buf, len) != ESP_OK) {
			return "Ошибка чтения своей flash";
		}
		if (write_pkt(buf, len) != 0) {
			return "Связь оборвалась во время заливки";
		}
		off += len;
		if (++in_window < PRN_WINDOW || off == fw->img_size) {
			continue;
		}
		in_window = 0;
		if (!xQueueReceive(s_notes, &n, pdMS_TO_TICKS(15000))) {
			return "Загрузчик перестал подтверждать пакеты";
		}
		if (n.len == 0) {
			return "Связь оборвалась во время заливки";
		}
		if (n.len < 5 || n.d[0] != OP_RCPT) {
			return "Загрузчик сообщил об ошибке записи";
		}
		acked = n.d[1] | n.d[2] << 8 | n.d[3] << 16 | (uint32_t)n.d[4] << 24;
		if (acked != off) {
			return "Потерялись пакеты";
		}
		if (progress) {
			progress((int)((uint64_t)off * 100 / fw->img_size));
		}
	}
	return NULL;
}

static bool s_erased;

bool ble_dfu_erased(void) { return s_erased; }

/* Другой SoftDevice сдвигает начало прошивки: прежние сборки с ним не запустятся. Нынешний узел называет в версии
 * загрузчика: "… s140 6.1.1". Не назвал - верим плате. */
static bool same_sd(const char *ver)
{
	const char *was = strstr(s_boot_ver, " s140 "), *now = strstr(ver, " s140 ");

	return !was || !now || strcmp(was, now) == 0;
}

/* *again: есть смысл повторить. */
static const char *flash_once(const ble_dev_t *dev, ble_progress_fn progress, bool *again)
{
	const fw_info_t *fw = fw_store_get();
	const bool boot = fw->kind == FW_NRF_BOOT;
	const uint32_t part[3] = { fw->sd_size, fw->bl_size, boot ? 0 : fw->img_size }; /* ESP32 тоже little-endian */
	uint8_t sizes[12];
	const char *err = link_open(dev);
	int r;

	*again = true;
	if (err) {
		return err;
	}

	memcpy(sizes, part, sizeof(sizes));
	if (boot && !same_sd(fw->ver)) {
		*again = false;
		err = "В узле другой SoftDevice, с этим загрузчиком прошивка не запустится. Шить не стал";
		goto out;
	}
	/* Что шлём: 4 - приложение, 1 + 2 - SoftDevice и загрузчик. */
	if (!CTRL(OP_START, boot ? 3 : 4) || write_pkt(sizes, sizeof(sizes)) != 0) {
		err = "Загрузчик не принял команду старта";
		goto out;
	}
	r = wait_resp(OP_START, 30000);
	if (r == RESP_BAD_STATE) {
		/* Осталась прерванная заливка: сброс, OTAFIX вернётся в BLE сам. */
		CTRL(OP_RESET);
		err = "Загрузчик был занят прошлой заливкой";
		goto out;
	}
	if (r != RESP_OK) {
		err = "Загрузчик отклонил размер образа";
		goto out;
	}
	s_erased = true;

	if (!CTRL(OP_INIT, 0) || write_pkt(fw->dat, fw->dat_len) != 0 || !CTRL(OP_INIT, 1)) {
		err = "Не передался init-пакет";
		goto out;
	}
	r = wait_resp(OP_INIT, 10000);
	if (r != RESP_OK) {
		err = boot ? "Узел не принял этот загрузчик" : "Загрузчик отклонил пакет: другая версия SoftDevice. "
		      "Узел ждёт в DFU подходящую прошивку";
		*again = r < 0;
		goto out;
	}

	if (!CTRL(OP_PRN, PRN_WINDOW, 0) || !CTRL(OP_RECV)) {
		err = "Загрузчик не начал приём";
		goto out;
	}
	err = send_image(fw, progress);
	if (err) {
		goto out;
	}
	if (wait_resp(OP_RECV, 30000) != RESP_OK) {
		err = "Загрузчик не подтвердил приём образа";
		goto out;
	}
	if (!CTRL(OP_VALIDATE) || wait_resp(OP_VALIDATE, 30000) != RESP_OK) {
		err = "CRC в узле не сошёлся";
		goto out;
	}
	slow_link();
	/* Загрузчик рвёт связь сам, ответа на запись может не быть. */
	(void)CTRL(OP_ACTIVATE);
	ESP_LOGI(TAG, "образ принят, CRC верный, отправлен запуск");
	link_wait_close();
	*again = false;
out:
	if (err && s_connected) {
		CTRL(OP_RESET);
	}
	link_close();
	return err;
}

const char *ble_dfu_flash(const ble_dev_t *dev, ble_progress_fn progress)
{
	s_erased = false;
	s_boot_ver[0] = 0;
	const char *err = NULL;
	bool again = true;

	for (int i = 0; i < 4 && again; i++) {
		if (i) {
			ESP_LOGW(TAG, "повтор %d: %s", i, err);
			vTaskDelay(pdMS_TO_TICKS(5000));
		}
		err = flash_once(dev, progress, &again);
		if (!err) {
			return NULL;
		}
	}
	return err;
}

const char *ble_dfu_leave(const ble_dev_t *dev)
{
	const char *err = link_open(dev);

	if (err) {
		return err;
	}
	(void)CTRL(OP_RESET);
	link_wait_close();
	return NULL;
}

/* Загрузчик прибавляет к младшему байту MAC единицу (dfu_transport_ble.c: addr.addr[0] += 1). */
static bool same_node(const ble_dev_t *app, const ble_dev_t *dfu)
{
	return memcmp(app->addr + 1, dfu->addr + 1, 5) == 0 &&
	       (dfu->addr[0] == (uint8_t)(app->addr[0] + 1) || dfu->addr[0] == app->addr[0]);
}

bool ble_dfu_came_back(const ble_dev_t *dev, ble_dev_t *app)
{
	static ble_dev_t found[12];

	if (app) {
		app->addr_type = NO_ADDR;
	}
	vTaskDelay(pdMS_TO_TICKS(10000));
	int n = ble_scan(found, 12, 6000);

	for (int i = 0; i < n; i++) {
		if (app && found[i].companion && !found[i].dfu && same_node(&found[i], dev)) {
			*app = found[i];
		}
		if (found[i].dfu && memcmp(found[i].addr, dev->addr, 6) == 0) {
			ESP_LOGW(TAG, "узел снова в загрузчике");
			return true;
		}
	}
	return false;
}

const char *ble_dfu_wait_boot(const ble_dev_t *dev, ble_dev_t *back)
{
	static ble_dev_t found[12];
	const char *err = "Узел не вернулся в OTA";

	s_boot_ver[0] = 0;
	vTaskDelay(pdMS_TO_TICKS(8000)); /* копирует SoftDevice и загрузчик, дважды перезагружается */
	for (int k = 0; k < 15; k++) {
		const int n = ble_scan(found, 12, 5000);

		for (int i = 0; i < n; i++) {
			/* Не всякий загрузчик прибавляет к MAC единицу: у нового адрес может отличаться на неё. */
			if (!found[i].dfu || !(same_node(dev, &found[i]) || same_node(&found[i], dev))) {
				continue;
			}
			*back = found[i];
			err = link_open(back);
			link_close();
			if (!err) {
				return NULL;
			}
		}
	}
	return err;
}

const char *ble_dfu_bootloader(void) { return s_boot_ver; }

/* ---------- Компаньон: тот же протокол, что у приложения ---------- */

static void forget(const ble_dev_t *dev)
{
	ble_addr_t a = { .type = dev->addr_type };

	memcpy(a.val, dev->addr, 6);
	ble_store_util_delete_peer(&a);
}

static bool known(const ble_dev_t *dev)
{
	struct ble_store_key_sec k = { .peer_addr = { .type = dev->addr_type } };
	struct ble_store_value_sec v;

	memcpy(k.peer_addr.val, dev->addr, 6);
	return ble_store_read_peer_sec(&k, &v) == 0 && v.ltk_present;
}

bool ble_comp_known(const ble_dev_t *dev) { return known(dev); }

/* *again: PIN ни при чём, есть смысл повторить. */
static const char *pair_error(int rc, bool *again)
{
	static char text[160];
	const int sm = rc >= BLE_HS_ERR_SM_US_BASE && rc < BLE_HS_ERR_SM_PEER_BASE + 0x100 ? rc & 0xFF : 0;

	*again = false;
	if (sm == BLE_SM_ERR_PASSKEY || sm == BLE_SM_ERR_CONFIRM_MISMATCH || sm == BLE_SM_ERR_DHKEY ||
	    (!s_connected && (s_reason & 0xFF) == BLE_ERR_AUTH_FAIL)) {
		return "PIN не подошёл. Проверь его в узле (get pin) и в настройках обновлятора";
	}
	*again = true;
	snprintf(text, sizeof(text), "Узел не дал подключиться с PIN, попробуй ещё раз (код %x/%x)", rc, s_reason);
	return text;
}

/* Дождаться защищённой связи. Знакомый узел (Zephyr, BT_GATT_AUTO_SEC_REQ) просит о ней сам сразу
 * после соединения, и NimBLE начинает без нас: тогда только ждём. */
static int secure(void)
{
	/* Вход по ключу занимает доли секунды. Второй запрос поверх начатого NimBLE не просто отклонит,
	 * а удалит начатый (ble_sm_enc_initiate), поэтому сначала даём узлу начать самому. */
	if (s_sec_rc == SEC_WAIT) {
		xSemaphoreTake(s_enc, pdMS_TO_TICKS(1500));
	}
	if (s_sec_rc == SEC_WAIT) {
		int rc = s_connected ? ble_gap_security_initiate(s_conn) : BLE_HS_ENOTCONN;

		if (rc != 0 && rc != BLE_HS_EALREADY) {
			return rc;
		}
	}
	TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(30000);

	while (s_sec_rc == SEC_WAIT) {
		int32_t left = (int32_t)(end - xTaskGetTickCount());

		if (!s_connected) {
			return BLE_HS_ENOTCONN;
		}
		if (left <= 0) {
			return BLE_HS_ETIMEOUT;
		}
		xSemaphoreTake(s_enc, left);
	}
	return s_sec_rc;
}

static bool s_reached; /* до узла дозвонились: ошибка уже в сопряжении */

static const char *comp_try(const ble_dev_t *dev, uint32_t pin, bool *again)
{
	const uint8_t on[2] = { 1, 0 };
	const bool key = known(dev); /* уже знакомы: как телефон, входим по ключу, без PIN */
	struct ble_gap_conn_desc d = { 0 };

	*again = true;
	s_pin = pin; /* до соединения: узел может начать сопряжение раньше нас */
	const char *err = link_connect(dev);

	s_reached = !err;
	if (err) {
		return "Не смог подключиться к узлу. Отключи его от телефона и подойди ближе";
	}
	int rc = secure();

	if (rc != 0) {
		vTaskDelay(pdMS_TO_TICKS(300)); /* следом за отказом узел рвёт связь: дождёмся причины */
		link_close();
		ESP_LOGW(TAG, "%s: 0x%x, причина обрыва 0x%x", key ? "вход по ключу" : "сопряжение", rc, s_reason);
		err = pair_error(rc, again);
		*again |= key; /* узел мог забыть ключ: дальше пойдём с PIN */
		return err;
	}
	if (ble_gap_conn_find(s_conn, &d) != 0 || !d.sec_state.authenticated) {
		link_close();
		return "Узел подключился без проверки PIN, команды ему не отправляю";
	}
	if (OP(ble_gattc_disc_svc_by_uuid(s_conn, &UUID_NUS.u, svc_cb, NULL), 15000) != 0 ||
	    !s_svc_start ||
	    OP(ble_gattc_disc_all_chrs(s_conn, s_svc_start, s_svc_end, chr_cb, NULL), 15000) != 0 ||
	    !s_nus_rx || !s_nus_tx ||
	    OP(ble_gattc_disc_all_dscs(s_conn, s_nus_tx, s_svc_end, dsc_cb, NULL), 15000) != 0 ||
	    !s_cccd || write_rsp(s_cccd, on, sizeof(on)) != 0) {
		link_close();
		return "Узел не ответил как компаньон";
	}
	return NULL;
}

/* Подключиться, войти с PIN и подписаться на ответы. */
static const char *comp_open(const ble_dev_t *dev, uint32_t pin)
{
	const char *err = NULL;
	bool again = true;

	for (int i = 0; i < 4 && again; i++) {
		if (i) {
			ESP_LOGW(TAG, "повтор %d: %s", i, err);
			if (s_reached) { /* не дозвонились - ключ ни при чём, он ещё пригодится */
				forget(dev);
			}
			vTaskDelay(pdMS_TO_TICKS(2000)); /* узел снова начнёт отзываться */
		}
		err = comp_try(dev, pin, &again);
		if (!err) {
			return NULL;
		}
	}
	if (s_reached) {
		forget(dev);
	}
	return err;
}

/* Отправить кадр и дождаться ответа want или ошибки. Остальное (новые сообщения) пропускаем.
 * Возвращает тип ответа, 0 - ответа нет, -1 - кадр не ушёл. */
static int ask(const uint8_t *d, uint16_t len, uint8_t want, frame_t *f, uint32_t ms)
{
	if (write_rsp(s_nus_rx, d, len) != 0) {
		return -1;
	}
	TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(ms);

	for (;;) {
		int32_t left = (int32_t)(end - xTaskGetTickCount());

		if (left <= 0 || !xQueueReceive(s_frames, f, left) || f->len == 0) {
			return 0;
		}
		if (f->d[0] == want || f->d[0] == PKT_ERROR) {
			return f->d[0];
		}
	}
}

/* Команда, на которую узел отвечает только «ок» или ошибкой. У «ок» тип 0, как у молчания ask(). */
static bool tell(const uint8_t *d, uint16_t len)
{
	static frame_t f;

	xQueueReset(s_frames);
	f.len = 0;
	return ask(d, len, PKT_OK, &f, 10000) == PKT_OK && f.len > 0 && f.d[0] == PKT_OK;
}

/* Ответ: тип, версия протокола, 2 лимита, PIN (4), дата (12), плата (40), версия (20). */
static const char *query(ble_comp_t *out)
{
	static frame_t f;
	const uint8_t q[] = { CMD_DEVICE_QUERY, PROTO_CLI };

	if (ask(q, sizeof(q), PKT_DEVICE_INFO, &f, 10000) != PKT_DEVICE_INFO || f.len < 80) {
		return "Узел не сообщил модель платы";
	}
	memset(out, 0, sizeof(*out));
	memcpy(out->board, f.d + 20, 40);
	memcpy(out->ver, f.d + 60, 20);
	ESP_LOGI(TAG, "компаньон: %s, версия %s, протокол %u", out->board, out->ver, f.d[1]);
	if (f.d[1] < PROTO_CLI) {
		return "Прошивка узла не принимает команды по BLE: нужна ZephCore поновее. "
		       "Переведи его в OTA сам, командой start ota";
	}
	return NULL;
}

/* Проценты считает сам узел: кривая разряда у плат разная. Команда bat есть только в ZephCore, в MeshCore
 * протокол отдаёт одно напряжение: тогда берём его. */
static void battery(ble_comp_t *out)
{
	static const char CMD[] = "\x42" "bat"; /* CMD_RUN_CLI и строка */
	static frame_t f;
	const uint8_t q[] = { CMD_GET_BATT };
	unsigned v, cv, pct;

	out->mv = 0;
	out->pct = -1;
	out->chg = false;
	/* "battery: 3.95 V (78%)", на зарядке "battery: 4.10 V (92%, charging)" */
	if (ask((const uint8_t *)CMD, sizeof(CMD) - 1, PKT_CLI_REPLY, &f, 5000) == PKT_CLI_REPLY) {
		char s[64];

		snprintf(s, sizeof(s), "%.*s", f.len - 1, (char *)f.d + 1);
		if (sscanf(s, "battery: %u.%u V (%u%%)", &v, &cv, &pct) == 3 && v < 60 && cv < 100 && pct <= 100) {
			out->mv = v * 1000 + cv * 10;
			out->pct = pct;
			out->chg = strstr(s, "%, charging)") != NULL;
		}
	}
	if (!out->mv && ask(q, sizeof(q), PKT_BATTERY, &f, 5000) == PKT_BATTERY && f.len >= 3) {
		out->mv = f.d[1] | f.d[2] << 8;
	}
	ESP_LOGI(TAG, "аккумулятор: %u мВ, %d%%%s", out->mv, out->pct, out->chg ? ", на зарядке" : "");
}

const char *ble_comp_info(const ble_dev_t *dev, uint32_t pin, ble_comp_t *out)
{
	memset(out, 0, sizeof(*out));
	const char *err = comp_open(dev, pin);

	if (!err) {
		err = query(out);
		battery(out); /* его сообщит и прошивка, которая не принимает start ota */
	}
	link_close();
	return err;
}

static const char *wait_dfu(const ble_dev_t *dev, ble_dev_t *dfu)
{
	static ble_dev_t found[12];
	int back = 0;

	for (int k = 0; k < 12; k++) {
		int n = ble_scan(found, 12, 5000);

		for (int i = 0; i < n; i++) {
			if (found[i].dfu && same_node(dev, &found[i])) {
				*dfu = found[i];
				ESP_LOGI(TAG, "узел в загрузчике: %s", dfu->name);
				return NULL;
			}
			/* Первый поиск может застать узел ещё до перезагрузки. */
			if (!found[i].dfu && k && memcmp(found[i].addr, dev->addr, 6) == 0 && ++back == 2) {
				return "Узел перезагрузился, но не вошёл в OTA. Нужен загрузчик OTAFIX";
			}
		}
	}
	return "Узел ушёл в OTA, но я его не вижу. Подойди ближе, нажми «Поиск устройств» и выбери его "
	       "среди ждущих прошивку";
}

/* Плату узла узнали только сейчас: годится ли ей скачанный файл. */
static const char *check_board(const char *board)
{
	static char err[160];
	const char *file = fw_store_get()->name;

	if (fw_name_fits_board(file, board) && (strcmp(board, FW_MAMA) == 0) == (strstr(file, "-mama") != NULL)) {
		return NULL;
	}
	snprintf(err, sizeof(err), "Плата узла %.40s, этот файл ей не подходит", board[0] ? board : "неизвестна");
	utf8_clean(err);
	return err;
}

const char *ble_comp_start_ota(const ble_dev_t *dev, uint32_t pin, char board[41], ble_dev_t *dfu,
			       bool *sent)
{
	static const char CMD[] = "\x42start ota"; /* CMD_RUN_CLI и строка */
	static frame_t f;
	ble_comp_t info;

	*sent = false;
	const char *err = comp_open(dev, pin);

	if (!err) {
		err = query(&info);
	}
	if (!err && !board[0]) {
		err = check_board(info.board);
		if (fw_nrf_board(info.board)) {
			memcpy(board, info.board, sizeof(info.board));
		}
	} else if (!err && strcmp(info.board, board) != 0) {
		err = "Узел сообщил другую модель платы, найди его заново";
	}
	if (!err) {
		int r = ask((const uint8_t *)CMD, sizeof(CMD) - 1, PKT_CLI_REPLY, &f, 10000);

		if (r < 0) {
			err = "Связь с узлом оборвалась, попробуй ещё раз";
		} else if (r == PKT_ERROR) {
			err = "Узел не принял start ota";
		} else if (r == PKT_CLI_REPLY && (f.len < 3 || memcmp(f.d + 1, "OK", 2) != 0)) {
			ESP_LOGW(TAG, "start ota: %.*s", f.len - 1, (char *)f.d + 1);
			err = "Узел отказался перейти в OTA";
		} else {
			/* Нет ответа - команда всё равно могла дойти: ищем загрузчик. */
			*sent = true;
		}
	}
	/* Узел перезагрузится сам примерно через 2 секунды. */
	for (int i = 0; *sent && i < 100 && s_connected; i++) {
		vTaskDelay(pdMS_TO_TICKS(100));
	}
	link_close();
	return err ? err : wait_dfu(dev, dfu);
}

const char *ble_comp_hello(const ble_dev_t *dfu, ble_dev_t *app, uint32_t pin, ble_comp_t *out)
{
	static ble_dev_t found[12];

	memset(out, 0, sizeof(*out));
	/* Первый запуск новой сборки бывает долгим: поищем ещё. */
	for (int k = 0; k < 4 && app->addr_type == NO_ADDR; k++) {
		int n = ble_scan(found, 12, 5000);

		for (int i = 0; i < n; i++) {
			if (found[i].companion && !found[i].dfu && same_node(&found[i], dfu)) {
				*app = found[i];
			}
		}
	}
	if (app->addr_type == NO_ADDR) {
		return "не вижу узел в эфире";
	}
	const char *err = comp_open(app, pin);

	if (err) {
		return err;
	}
	(void)query(out); /* для сообщения и списка узлов, на часы и advert не влияет */
	battery(out);

	const time_t now = time(NULL);
	const uint32_t t = now > 1700000000 ? (uint32_t)now : 0; /* без интернета своих часов нет */
	const uint8_t set[] = { CMD_SET_TIME, t, t >> 8, t >> 16, t >> 24 };
	const uint8_t advert[] = { CMD_ADVERT, 1 }; /* 1 - на всю сеть, а не только соседям */
	const bool time_ok = t && tell(set, sizeof(set));
	/* Сначала часы: время уходит в сеть внутри advert. */
	const bool sent = tell(advert, sizeof(advert));

	link_close();
	ESP_LOGI(TAG, "после прошивки: часы %s, advert %s", time_ok ? "ок" : "нет", sent ? "ок" : "нет");
	return time_ok && sent ? NULL
	       : !t ? (sent ? "advert отправил, а часы не выставил: сам не знаю время"
			    : "не знаю время, и advert узел не принял")
	       : sent ? "advert отправил, но часы узел не принял"
	       : time_ok ? "часы выставил, но advert узел не принял" : "узел не принял ни часы, ни advert";
}
