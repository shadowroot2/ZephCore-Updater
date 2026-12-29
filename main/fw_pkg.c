#include "fw_pkg.h"

#include <stdio.h>
#include <string.h>

/* BLE-имена: board.mk загрузчика OTAFIX, TNM8 - zephcore/tools/bootloader_thinknode_m8.
 * dfu == NULL: имя загрузчика этой платы нам неизвестно. */
static const struct { const char *board, *dfu; } NRF_BOARDS[] = {
	{ "xiao_nrf52840", "XIAO_DFU" },    { "ikoka_nano_30dbm", "XIAO_DFU" },
	{ "rak4631", "4631_DFU" },          { "rak3401_1watt", "3401_DFU" },
	{ "rak_wismesh_tag", "RTAG_DFU" },  { "t1000_e", "T1KE_DFU" },
	{ "thinknode_m1", "TNM1_DFU" },     { "thinknode_m3", "TNM3_DFU" },
	{ "thinknode_m6", "TNM6_DFU" },     { "thinknode_m8", "TNM8_DFU" },
	{ "lilygo_techo", "LGTE_DFU" },     { "heltec_t096", "T096_DFU" },
	{ "heltec_t114", "T114_DFU" },      { "heltec_t1", "T1_DFU" },
	{ "wio_tracker_l1", "WTL1_DFU" },   { "wio_tracker_l1_1w", "WTL1_DFU" },
	{ "sensecap_solar", "SCAP_DFU" },   { "promicro_sx1262", "PROM_DFU" },
	{ "promicro_lr2021", "PROM_DFU" },
};

/* CONFIG_ZEPHCORE_BOARD_NAME из zephcore/boards/nrf52840/<плата>/board.conf: так плату называет
 * сама прошивка. Имя файла начинается с имени папки. */
static const struct { const char *board, *name; } NRF_NAMES[] = {
	{ "gat562_30s", "GAT562 30S Mesh Kit" },
	{ "heltec_t096", "Heltec T096" },
	{ "heltec_t1", "Heltec Mesh Node T1" },
	{ "heltec_t114", "Heltec T114" },
	{ "ikoka_nano_30dbm", "Ikoka Nano-E22-30dBm (Xiao_nrf52)" },
	{ "lilygo_techo", "LilyGo T-Echo" },
	{ "lilygo_timpulse_plus", "LilyGo T-Impulse Plus" },
	{ "meshtracker_x1", "MeshTracker X1" },
	{ "muziworks_r1neo", "muzi works R1 Neo" },
	{ "promicro_lr2021", "ProMicro LR2021" },
	{ "promicro_sx1262", "ProMicro SX1262" },
	{ "rak_wismesh_tag", "RAK WisMesh Tag" },
	{ "rak3401_1watt", "RAK 3401" },
	{ "rak4631", "RAK 4631" },
	{ "sensecap_solar", "SenseCAP Solar" },
	{ "t1000_e", "T1000-E" },
	{ "thinknode_m1", "ThinkNode M1" },
	{ "thinknode_m3", "ThinkNode M3" },
	{ "thinknode_m3", FW_MAMA }, /* та же плата, mama.conf */
	{ "thinknode_m6", "ThinkNode M6" },
	{ "thinknode_m8", "ThinkNode M8" },
	{ "wio_tracker_l1_1w", "Wio Tracker L1 Pro 1W" },
	{ "wio_tracker_l1", "Wio Tracker L1" },
	{ "xiao_nrf52840", "XIAO nRF52840" },
};

/* Все DEVICE_NAME из src/boards загрузчика OTAFIX (и TNM8 из ZephCore) */
static const struct { const char *dfu, *model; } DFU_MODELS[] = {
	{ "XIAO_DFU", "XIAO nRF52840" },     { "4631_DFU", "RAK4631" },
	{ "3401_DFU", "RAK3401" },           { "RTAG_DFU", "WisMesh Tag" },
	{ "T1KE_DFU", "T1000-E" },           { "TNM1_DFU", "ThinkNode M1" },
	{ "TNM3_DFU", "ThinkNode M3" },      { "TNM6_DFU", "ThinkNode M6" },
	{ "TNM8_DFU", "ThinkNode M8" },      { "LGTE_DFU", "LilyGo T-Echo" },
	{ "T096_DFU", "Heltec T096" },       { "T114_DFU", "Heltec T114" },
	{ "T1_DFU", "Heltec T1" },           { "WTL1_DFU", "Wio Tracker L1" },
	{ "SCAP_DFU", "SenseCAP Solar P1" }, { "PROM_DFU", "ProMicro nRF52840" },
	{ "MX25_DFU", "MinewSemi MX25LE01" },
};

/* Папки src/boards загрузчика OTAFIX: с них начинаются имена его пакетов. */
static const struct { const char *board, *dfu; } BOOTS[] = {
	{ "heltec_t096", "T096_DFU" },          { "heltec_t1", "T1_DFU" },
	{ "heltec_t114", "T114_DFU" },          { "lilygo_techo", "LGTE_DFU" },
	{ "minewsemi_mx25le01", "MX25_DFU" },   { "promicro_nrf52840", "PROM_DFU" },
	{ "sensecap_solar_p1", "SCAP_DFU" },    { "t1000_e", "T1KE_DFU" },
	{ "thinknode_m1", "TNM1_DFU" },         { "thinknode_m3", "TNM3_DFU" },
	{ "thinknode_m6", "TNM6_DFU" },         { "thinknode_m8", "TNM8_DFU" },
	{ "wio_tracker_l1", "WTL1_DFU" },       { "wiscore_rak3401", "3401_DFU" },
	{ "wiscore_rak4631_board", "4631_DFU" }, { "wismesh_tag", "RTAG_DFU" },
	{ "xiao_nrf52840_ble", "XIAO_DFU" },    { "xiao_nrf52840_ble_sense", "XIAO_DFU" },
};
#define BOOT_MARK "_bootloader-"

/* CONFIG_ZEPHCORE_BOARD_NAME из zephcore/boards/esp32/<плата>/board.conf */
static const struct { const char *board, *name; } ESP_BOARDS[] = {
	{ "meshnology_w12", "Meshnology W12" },
	{ "xiao_esp32c3", "XIAO ESP32-C3" },
	{ "xiao_esp32c6", "XIAO ESP32-C6" },
	{ "xiao_esp32s3", "XIAO ESP32-S3" },
	{ "heltec_wireless_tracker", "Heltec Tracker" },
	{ "heltec_wireless_tracker_v2", "Heltec Tracker V2" },
	{ "heltec_wifi_lora32_v3", "Heltec V3" },
	{ "heltec_wifi_lora32_v4", "Heltec V4" },
	{ "heltec_wifi_lora32_v43", "Heltec V4.3" },
	{ "heltec_wifi_lora32_v4_r8", "Heltec V4-R8" },
	{ "thinknode_m5", "ThinkNode M5" },
	{ "thinknode_m9", "ThinkNode M9" },
	{ "station_g2", "Station G2" },
	{ "lilygo_t3s3", "LilyGo T3S3 (SX1262)" },
	{ "lilygo_tlora_c6", "LilyGo TLoRa C6" },
	{ "diy_esp32s3_n16r8_e22_back2back", "DIY ESP32-S3 E22 Back2Back" },
};

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

#define BL_START 0xF4000 /* место загрузчика nRF52840, до 0xFE000 */
#define BL_MAX   0xA000

static uint16_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | (uint32_t)le16(p + 2) << 16; }

static bool ends_with(const char *s, const char *suffix)
{
	size_t a = strlen(s), b = strlen(suffix);

	return a >= b && strcmp(s + a - b, suffix) == 0;
}

/* CRC16 загрузчика Nordic (crc16_compute, начальное 0xFFFF) */
static uint16_t crc16(uint16_t crc, const uint8_t *p, uint32_t n)
{
	while (n--) {
		crc = (uint8_t)(crc >> 8) | (crc << 8);
		crc ^= *p++;
		crc ^= (uint8_t)(crc & 0xFF) >> 4;
		crc ^= (crc << 8) << 4;
		crc ^= ((crc & 0xFF) << 4) << 1;
	}
	return crc;
}

/* Число после ключа в manifest.json. */
static uint32_t man_num(const char *man, const char *key)
{
	const char *p = strstr(man, key);
	unsigned v = 0;

	return p && sscanf(p + strlen(key), " : %u", &v) == 1 ? v : 0;
}

/* Плату и версию называет сам загрузчик: имени файла не верим. */
static const char *parse_boot(uint32_t off, fw_read_fn rd, void *ctx, fw_info_t *out)
{
	static const char *const BAD = "Странный пакет загрузчика";
	static uint8_t b[1024];
	enum { STEP = sizeof(b) - 128 }; /* куски внахлёст: строка целиком попадёт в один из них */
	const uint32_t bl = off + out->sd_size;

	/* SoftDevice начинается с 0x1000, его описание лежит по 0x3000: метка и номер. */
	if (out->sd_size < 0x2010 || !rd(ctx, off + 0x2004, b, 12) || le32(b) != 0x51B1E5DB) {
		return BAD;
	}
	out->softdevice = le16(b + 8);
	/* Таблица векторов: стек в ОЗУ, старт внутри места загрузчика nRF52840. */
	if (!rd(ctx, bl, b, 8) || le32(b) >> 20 != 0x200 || le32(b + 4) < BL_START ||
	    le32(b + 4) >= BL_START + out->bl_size) {
		return BAD;
	}
	for (uint32_t at = 0; at < out->bl_size; at += STEP) {
		const uint32_t n = out->bl_size - at < sizeof(b) ? out->bl_size - at : sizeof(b);

		if (!rd(ctx, bl + at, b, n)) {
			return BAD;
		}
		for (uint32_t i = 0; i < n; i++) {
			for (size_t k = 0; b[i] == '_' && k < COUNT(DFU_MODELS); k++) {
				const char *d = DFU_MODELS[k].dfu;
				const size_t len = strlen(d), head = len - 4; /* до "_DFU" */

				if (i >= head && i + 5 <= n && len > strlen(out->dfu) &&
				    memcmp(b + i - head, d, len + 1) == 0) {
					snprintf(out->dfu, sizeof(out->dfu), "%s", d);
				}
			}
			if (!out->ver[0] && i + 6 < n && memcmp(b + i, " s140 ", 6) == 0) {
				uint32_t s = i, e = i + 6;

				while (s && b[s - 1] > ' ' && b[s - 1] < 127) {
					s--;
				}
				while (e < n && b[e] > ' ' && b[e] < 127) {
					e++;
				}
				if (s < i && e < n && !b[e] && e - s < sizeof(out->ver)) {
					memcpy(out->ver, b + s, e - s);
				}
			}
		}
	}
	const char *want = fw_boot_dfu(out->name);

	if (!out->dfu[0] || !out->ver[0]) {
		return "Не узнал плату этого загрузчика, прошивать его не буду";
	}
	if (!want) {
		return "Не узнал плату по имени файла. Оно должно быть как у OTAFIX: thinknode_m6_bootloader-….zip";
	}
	return strcmp(want, out->dfu) ? "Имя файла от одной платы, а загрузчик внутри от другой" : NULL;
}

static const char *parse_zip(uint32_t size, fw_read_fn rd, void *ctx, fw_info_t *out)
{
	static const char *const BAD = "ZIP повреждён";
	static uint8_t buf[1024];
	uint32_t bin_off = 0, dat_off = 0, man_off = 0, man_len = 0;
	uint32_t tail = size < sizeof(buf) ? size : sizeof(buf);
	int eocd = -1;

	if (size < 22 || !rd(ctx, size - tail, buf, tail)) {
		return BAD;
	}
	for (int i = (int)tail - 22; i >= 0; i--) {
		if (le32(buf + i) == 0x06054b50) {
			eocd = i;
			break;
		}
	}
	if (eocd < 0) {
		return BAD;
	}

	uint32_t entries = le16(buf + eocd + 10), pos = le32(buf + eocd + 16);

	for (uint32_t e = 0; e < entries; e++) {
		uint8_t h[46], lh[30];
		char fn[64];

		if (pos > size - sizeof(h) || !rd(ctx, pos, h, sizeof(h)) ||
		    le32(h) != 0x02014b50) {
			return BAD;
		}
		uint32_t csize = le32(h + 20), usize = le32(h + 24), nlen = le16(h + 28);
		uint32_t lho = le32(h + 42);

		if (nlen >= sizeof(fn) || !rd(ctx, pos + sizeof(h), fn, nlen)) {
			return BAD;
		}
		fn[nlen] = 0;
		pos += sizeof(h) + nlen + le16(h + 30) + le16(h + 32);

		if (lho > size - sizeof(lh) || !rd(ctx, lho, lh, sizeof(lh)) ||
		    le32(lh) != 0x04034b50) {
			return BAD;
		}
		uint32_t data = lho + sizeof(lh) + le16(lh + 26) + le16(lh + 28);

		if (data > size || csize > size - data) {
			return BAD;
		}
		if (le16(h + 10) != 0 || csize != usize) {
			return "ZIP со сжатием не поддерживаю, нужен пакет из build.sh";
		}
		if (ends_with(fn, ".bin")) {
			if (bin_off) {
				return "В пакете несколько образов";
			}
			bin_off = data;
			out->img_size = usize;
		} else if (ends_with(fn, ".dat")) {
			if (dat_off || usize > sizeof(out->dat)) {
				return "Странный init-пакет";
			}
			dat_off = data;
			out->dat_len = usize;
		} else if (strcmp(fn, "manifest.json") == 0) {
			man_off = data;
			man_len = usize;
		}
	}
	if (!bin_off || !dat_off || !man_off || man_len >= sizeof(buf)) {
		return "Это не OTA-пакет nRF52";
	}

	/* Приложение или SoftDevice вместе с загрузчиком, как их собирает OTAFIX. */
	if (!rd(ctx, man_off, buf, man_len)) {
		return BAD;
	}
	buf[man_len] = 0;
	const bool app = strstr((char *)buf, "\"application\""), boot = strstr((char *)buf, "\"softdevice_bootloader\"");

	if (app == boot || strstr((char *)buf, "\"bootloader\"") || strstr((char *)buf, "\"softdevice\"")) {
		return "Такой пакет не прошиваю: нужна прошивка или загрузчик вместе с SoftDevice";
	}
	if (boot) {
		out->sd_size = man_num((char *)buf, "\"sd_size\"");
		out->bl_size = man_num((char *)buf, "\"bl_size\"");
		if (!out->sd_size || !out->bl_size || out->sd_size % 4 || out->bl_size % 4 || out->bl_size > BL_MAX ||
		    out->sd_size > out->img_size || out->img_size - out->sd_size != out->bl_size) {
			return "Странный пакет загрузчика";
		}
	}

	/* dat: type u16, rev u16, app_ver u32, sd_count u16, sd[] u16, crc16 */
	if (!rd(ctx, dat_off, out->dat, out->dat_len) || out->dat_len < 14 ||
	    le16(out->dat) != 0x52 || le16(out->dat + 8) != 1 || out->dat_len != 14) {
		return "Странный init-пакет";
	}
	if (boot && le16(out->dat + 2) != 52840) {
		return "Этот загрузчик не для nRF52840";
	}
	out->softdevice = le16(out->dat + 10);
	if (out->img_size == 0 || out->img_size % 4) {
		return "Размер образа не кратен 4";
	}

	uint16_t crc = 0xFFFF;

	for (uint32_t off = 0; off < out->img_size;) {
		uint32_t n = out->img_size - off;

		n = n > sizeof(buf) ? sizeof(buf) : n;
		if (!rd(ctx, bin_off + off, buf, n)) {
			return BAD;
		}
		crc = crc16(crc, buf, n);
		off += n;
	}
	if (crc != le16(out->dat + 12)) {
		return "CRC образа не сошёлся, файл повреждён";
	}
	out->img_off = bin_off;
	return boot ? parse_boot(bin_off, rd, ctx, out) : NULL;
}

/* Подписанный образ MCUboot: заголовок, тело, TLV-хвост с хешем. */
static const char *parse_mcuboot(uint32_t size, fw_read_fn rd, void *ctx, fw_info_t *out)
{
	uint8_t h[32], tlv[4];

	if (size < sizeof(h) || !rd(ctx, 0, h, sizeof(h)) || le32(h) != 0x96f3b83d) {
		return "Это не -update.bin (нет заголовка MCUboot)";
	}
	uint64_t end = (uint64_t)le16(h + 8) + le32(h + 12);

	if (end + 4 > size || !rd(ctx, (uint32_t)end, tlv, 4) ||
	    (le16(tlv) != 0x6907 && le16(tlv) != 0x6908)) {
		return "Образ обрезан или повреждён";
	}
	out->img_off = 0;
	out->img_size = size;
	return NULL;
}

const char *fw_pkg_parse(const char *name, uint32_t size, fw_read_fn rd, void *ctx,
			 fw_info_t *out)
{
	const char *err;

	memset(out, 0, sizeof(*out));
	if (strlen(name) >= sizeof(out->name)) { /* обрезанное имя потеряло бы расширение */
		return "Слишком длинное имя файла";
	}
	snprintf(out->name, sizeof(out->name), "%s", name);
	snprintf(out->board, sizeof(out->board), "%.*s", (int)strcspn(name, "-"), name);
	char *tail = strstr(out->board, "_bootloader");

	if (tail) {
		*tail = 0;
	}

	if (strncmp(name, "zephcore-updater", 16) == 0 && ends_with(name, ".bin")) {
		static const char STICK[] = "zephcore-updater-sticks3";
		const size_t n = sizeof(STICK) - 1;

		if ((strncmp(name, STICK, n) == 0) != (strcmp(FW_SELF_NAME, STICK) == 0)) {
			return "Это прошивка обновлятора для другой платы";
		}
		out->kind = FW_SELF; /* сам образ проверит esp_ota_end() */
		out->img_size = size;
		return NULL;
	}
	if (ends_with(name, ".zip")) {
		err = parse_zip(size, rd, ctx, out);
		out->kind = err ? FW_NONE : out->bl_size ? FW_NRF_BOOT : FW_NRF_ZIP;
		return err;
	}
	if (ends_with(name, "-update.bin")) {
		if (strstr(name, "-companion")) {
			return "ESP32-компаньоны обновляются по BLE с привязкой, "
			       "это пока не поддерживается";
		}
		err = parse_mcuboot(size, rd, ctx, out);
		out->kind = err ? FW_NONE : FW_ESP_BIN;
		return err;
	}
	return "Жду файл …-OTA-….zip (nRF52) или …-update.bin (ESP32)";
}

const char *fw_dfu_model(const char *dfu_name)
{
	for (size_t i = 0; i < COUNT(DFU_MODELS); i++) {
		if (strcmp(DFU_MODELS[i].dfu, dfu_name) == 0) {
			return DFU_MODELS[i].model;
		}
	}
	return NULL;
}

bool fw_self_version(const char *name, char *out, size_t len)
{
	unsigned a, b, c;
	int end = 0;

	if (sscanf(name, FW_SELF_NAME "-%3u.%3u.%3u.bin%n", &a, &b, &c, &end) != 3 || !end ||
	    name[end]) {
		return false;
	}
	snprintf(out, len, "%u.%u.%u", a, b, c);
	return true;
}

bool fw_ver_newer(const char *a, const char *b)
{
	unsigned x[3] = { 0 }, y[3] = { 0 };

	sscanf(a, "%u.%u.%u", &x[0], &x[1], &x[2]);
	sscanf(b, "%u.%u.%u", &y[0], &y[1], &y[2]);
	for (int i = 0; i < 3; i++) {
		if (x[i] != y[i]) {
			return x[i] > y[i];
		}
	}
	return false;
}

bool fw_name_supported(const char *name)
{
	return (strstr(name, "-OTA-") && ends_with(name, ".zip")) ||
	       (ends_with(name, "-update.bin") && !strstr(name, "-companion"));
}

const char *fw_boot_dfu(const char *name)
{
	const char *m = strstr(name, BOOT_MARK);

	for (size_t i = 0; m && ends_with(name, ".zip") && i < COUNT(BOOTS); i++) {
		if (strlen(BOOTS[i].board) == (size_t)(m - name) && strncmp(BOOTS[i].board, name, m - name) == 0) {
			return BOOTS[i].dfu;
		}
	}
	return NULL;
}

bool fw_boot_fits(const char *boot, const char *board, const char *dfu_name)
{
	const char *b = board[0] ? fw_nrf_board(board) : NULL;

	for (size_t i = 0; b && i < COUNT(NRF_BOARDS); i++) {
		if (strcmp(NRF_BOARDS[i].board, b) == 0) {
			return strcmp(NRF_BOARDS[i].dfu, boot) == 0;
		}
	}
	return !board[0] && strcmp(dfu_name, boot) == 0;
}

bool fw_sd_ok(const fw_info_t *app, uint16_t sd) { return app->softdevice == 0xFFFE || app->softdevice == sd; }

/* Длина имени без номера сборки: "rak4631-repeater" из "rak4631-repeater-OTA-1.zip". */
static size_t line_len(const char *name)
{
	const char *ota = strstr(name, "-OTA-");

	if (ota) {
		return ota - name;
	}
	if (!ends_with(name, "-update.bin")) {
		return 0;
	}
	size_t n = strlen(name) - strlen("-update.bin");

	while (n && name[n - 1] != '-') {
		n--;
	}
	return n ? n - 1 : 0;
}

bool fw_same_line(const char *a, const char *b)
{
	const size_t n = line_len(a);

	return n && n == line_len(b) && strncmp(a, b, n) == 0 &&
	       ends_with(a, ".zip") == ends_with(b, ".zip");
}

void fw_name_label(const char *name, char *out, size_t len)
{
	static const struct { const char *key, *text; } ROLES[] = {
		{ "-repeater", "репитер" }, { "-companion", "компаньон" },
		{ "-room-server", "сервер комнат" },
	};
	char board[40];
	const char *title = board, *end = strstr(name, "-OTA-");
	const char *boot = fw_boot_dfu(name);

	if (boot) { /* "ThinkNode M6 · загрузчик 0.9.2-OTAFIX2.3-BP1.4" */
		const char *v = strstr(name, BOOT_MARK) + strlen(BOOT_MARK), *e = strstr(v, "_s140");

		snprintf(out, len, "%s · загрузчик %.*s", fw_dfu_model(boot), (int)(e ? e - v : (int)strlen(v) - 4), v);
		return;
	}

	snprintf(board, sizeof(board), "%.*s", (int)strcspn(name, "-"), name);
	for (size_t i = 0; i < COUNT(NRF_BOARDS); i++) {
		/* Имя загрузчика бывает общим у нескольких плат: тогда название берём из файла. */
		int same = 0;

		for (size_t k = 0; k < COUNT(NRF_BOARDS); k++) {
			same += strcmp(NRF_BOARDS[k].dfu, NRF_BOARDS[i].dfu) == 0;
		}
		if (strcmp(NRF_BOARDS[i].board, board) == 0 &&
		    (same == 1 || strcmp(board, "xiao_nrf52840") == 0)) {
			title = fw_dfu_model(NRF_BOARDS[i].dfu);
		}
	}
	for (size_t i = 0; i < COUNT(ESP_BOARDS); i++) {
		if (strcmp(ESP_BOARDS[i].board, board) == 0) {
			title = ESP_BOARDS[i].name;
		}
	}
	for (size_t i = 0; i < COUNT(ROLES); i++) {
		const char *r = strstr(name, ROLES[i].key);

		if (r) {
			/* Вариант сборки между ролью и "-OTA-": 433, voice, mama */
			const char *v = r + strlen(ROLES[i].key);
			int vlen = end && end > v ? (int)(end - v) : 0;

			snprintf(out, len, "%s · %s%s%.*s", title, ROLES[i].text, vlen ? " " : "",
				 vlen ? vlen - 1 : 0, vlen ? v + 1 : "");
			return;
		}
	}
	snprintf(out, len, "%s", title);
}

board_match_t fw_match_dfu(const fw_info_t *fw, const char *dfu_name)
{
	const char *want = NULL;

	for (size_t i = 0; i < COUNT(NRF_BOARDS); i++) {
		if (strcmp(NRF_BOARDS[i].board, fw->board) == 0) {
			want = NRF_BOARDS[i].dfu;
		}
	}
	if (want && strcmp(want, dfu_name) == 0) {
		return BOARD_MATCH;
	}
	/* Загрузчик известной, но другой платы - точно чужая. */
	return fw_dfu_model(dfu_name) ? BOARD_MISMATCH : BOARD_UNKNOWN;
}

bool fw_name_fits_dfu(const char *name, const char *dfu_name)
{
	fw_info_t fw = { 0 };

	snprintf(fw.board, sizeof(fw.board), "%.*s", (int)strcspn(name, "-"), name);
	return fw_name_supported(name) && ends_with(name, ".zip") &&
	       fw_match_dfu(&fw, dfu_name) == BOARD_MATCH;
}

const char *fw_nrf_board(const char *board_name)
{
	for (size_t i = 0; i < COUNT(NRF_NAMES); i++) {
		if (strcmp(NRF_NAMES[i].name, board_name) == 0) {
			return NRF_NAMES[i].board;
		}
	}
	return NULL;
}

bool fw_esp_board(const char *board_name)
{
	for (size_t i = 0; i < COUNT(ESP_BOARDS); i++) {
		if (strcmp(ESP_BOARDS[i].name, board_name) == 0) {
			return true;
		}
	}
	return false;
}

bool fw_name_fits_board(const char *name, const char *board_name)
{
	const char *b = fw_nrf_board(board_name);
	const size_t n = strcspn(name, "-");

	return b && fw_name_supported(name) && ends_with(name, ".zip") && strlen(b) == n &&
	       strncmp(name, b, n) == 0;
}

bool fw_dfu_conflict(const char *board, const char *dfu_name)
{
	for (size_t i = 0; i < COUNT(NRF_BOARDS); i++) {
		if (strcmp(NRF_BOARDS[i].board, board) == 0) {
			return fw_dfu_model(dfu_name) && strcmp(NRF_BOARDS[i].dfu, dfu_name) != 0;
		}
	}
	return false; /* имя загрузчика этой платы нам неизвестно */
}

bool fw_name_is_esp(const char *name)
{
	return fw_name_supported(name) && ends_with(name, "-update.bin");
}

board_match_t fw_match_identity(const fw_info_t *fw, const char *board_name)
{
	for (size_t i = 0; i < COUNT(ESP_BOARDS); i++) {
		if (strcmp(ESP_BOARDS[i].board, fw->board) == 0) {
			return strcmp(ESP_BOARDS[i].name, board_name) ? BOARD_MISMATCH
								      : BOARD_MATCH;
		}
	}
	return BOARD_UNKNOWN;
}
