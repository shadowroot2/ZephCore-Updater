/* cc -Wall -Wextra -I main test/fw_pkg_test.c main/fw_pkg.c -o test/fw_pkg_test
 * test/fw_pkg_test <файлы прошивок...> */
#include "fw_pkg.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint8_t *d; uint32_t n; } mem_t;

static bool rd(void *c, uint32_t off, void *buf, uint32_t len)
{
	mem_t *m = c;

	if (off > m->n || len > m->n - off) return false;
	memcpy(buf, m->d + off, len);
	return true;
}

int main(int argc, char **argv)
{
	/* Плату назвал сам компаньон. */
	assert(fw_name_fits_board("t1000_e-companion-OTA-1.zip", "T1000-E"));
	assert(!fw_name_fits_board("t1000_e-companion-OTA-1.zip", "RAK 4631"));
	assert(fw_name_fits_board("wio_tracker_l1_1w-companion-OTA-1.zip", "Wio Tracker L1 Pro 1W"));
	assert(!fw_name_fits_board("wio_tracker_l1_1w-companion-OTA-1.zip", "Wio Tracker L1"));
	assert(!fw_name_fits_board("wio_tracker_l1-companion-OTA-1.zip", "Wio Tracker L1 Pro 1W"));
	assert(!fw_name_fits_board("xiao_nrf52840-companion-OTA-1.zip", "XIAO nRF54L15"));
	assert(!fw_name_fits_board("t1000_e-companion-1.zip", "T1000-E") && !fw_nrf_board("") && !fw_nrf_board("Heltec V3"));
	assert(fw_name_fits_board("thinknode_m3-companion-mama-OTA-1.zip", "M3-MAMA"));
	assert(fw_name_fits_board("thinknode_m3-companion-OTA-1.zip", "M3-MAMA"));
	assert(!fw_name_fits_board("thinknode_m1-companion-OTA-1.zip", "M3-MAMA"));
	assert(fw_esp_board("Heltec V3") && !fw_esp_board("T1000-E"));
	assert(fw_dfu_conflict("rak4631", "XIAO_DFU") && !fw_dfu_conflict("rak4631", "4631_DFU"));
	assert(!fw_dfu_conflict("rak4631", "AdaDFU") && !fw_dfu_conflict("gat562_30s", "4631_DFU"));

	/* Загрузчики OTAFIX */
	const char *M6 = "thinknode_m6_bootloader-0.9.2-OTAFIX2.3-BP1.4-ota10m_s140_6.1.1.zip";

	assert(!strcmp(fw_boot_dfu(M6), "TNM6_DFU") && !fw_name_supported(M6) && !fw_same_line(M6, M6));
	assert(!fw_boot_dfu("new_board_bootloader-1.zip") && !fw_boot_dfu("thinknode_m6-repeater-OTA-1.zip"));
	assert(!fw_boot_dfu("update-thinknode_m6_bootloader-0.9.2_nosd.uf2"));
	assert(fw_boot_fits("TNM6_DFU", "ThinkNode M6", "") && fw_boot_fits("TNM6_DFU", "", "TNM6_DFU"));
	assert(!fw_boot_fits("TNM6_DFU", "ThinkNode M8", "TNM6_DFU") && !fw_boot_fits("TNM6_DFU", "", "AdaDFU"));
	assert(!fw_boot_fits("TNM6_DFU", "Heltec V3", "TNM6_DFU") && fw_boot_fits("TNM3_DFU", "M3-MAMA", ""));
	/* имя загрузчика этой платы нам неизвестно */
	assert(!fw_boot_fits("4631_DFU", "GAT562 30S Mesh Kit", "4631_DFU"));
	assert(!fw_name_fits_dfu(M6, "TNM6_DFU") && !fw_name_fits_board(M6, "ThinkNode M6"));

	fw_info_t fw;

	for (int i = 1; i < argc; i++) {
		FILE *f = fopen(argv[i], "rb");
		mem_t m;

		assert(f);
		fseek(f, 0, SEEK_END);
		m.n = ftell(f);
		rewind(f);
		m.d = malloc(m.n);
		assert(fread(m.d, 1, m.n, f) == m.n);
		fclose(f);

		const char *base = strrchr(argv[i], '/') ? strrchr(argv[i], '/') + 1 : argv[i];
		const char *err = fw_pkg_parse(base, m.n, rd, &m, &fw);

		printf("%-58s %s board=%s size=%u sd=%04x\n", base, err ? err : "OK", fw.board,
		       (unsigned)fw.img_size, fw.softdevice);
		if (strstr(base, ".zip")) {
			assert(!err && fw.kind == (fw_boot_dfu(base) ? FW_NRF_BOOT : FW_NRF_ZIP));
			if (fw.kind == FW_NRF_BOOT) {
				printf("    %s, %s, %u + %u\n", fw.dfu, fw.ver, (unsigned)fw.sd_size, (unsigned)fw.bl_size);
				assert(!strcmp(fw.dfu, fw_boot_dfu(base)) && (fw.softdevice == 0xB6 || fw.softdevice == 0x123));
				/* чужое и незнакомое имя */
				const char *other = strcmp(fw.dfu, "TNM6_DFU") ? "thinknode_m6_bootloader-1.zip" : "t1000_e_bootloader-1.zip";
				fw_info_t x;
				assert(fw_pkg_parse(other, m.n, rd, &m, &x) && x.kind == FW_NONE);
				assert(fw_pkg_parse("boot.zip", m.n, rd, &m, &x) && x.kind == FW_NONE);
			}
			/* испорченный байт образа и обрезанный файл обязаны отвергаться */
			m.d[fw.img_off + fw.img_size / 2] ^= 1;
			assert(fw_pkg_parse(base, m.n, rd, &m, &fw));
			m.d[fw.img_off + fw.img_size / 2] ^= 1;
			for (uint32_t cut = 1; cut < 400; cut++) {
				mem_t t = { m.d, m.n - cut };
				assert(fw_pkg_parse(base, t.n, rd, &t, &fw));
			}
		} else if (strstr(base, "-update.bin")) {
			/* тот же образ под именем репитера: проверяем разбор MCUboot */
			assert(err);
			assert(!fw_pkg_parse("thinknode_m5-x-repeater-1-update.bin", m.n, rd, &m, &fw));
			mem_t t = { m.d, m.n / 2 };
			assert(fw_pkg_parse("thinknode_m5-x-repeater-1-update.bin", t.n, rd, &t, &fw));
		} else {
			assert(err);
		}
		free(m.d);
	}

	char l[96];

#define LABEL(n, want) (fw_name_label(n, l, sizeof(l)), assert(!strcmp(l, want)))
	LABEL("xiao_nrf52840-repeater-OTA-cb056ec58.zip", "XIAO nRF52840 · репитер");
	LABEL("lilygo_techo-companion-433-OTA-cb056ec58.zip", "LilyGo T-Echo · компаньон 433");
	LABEL("thinknode_m3-companion-mama-voice-OTA-1.zip", "ThinkNode M3 · компаньон mama-voice");
	LABEL("wio_tracker_l1_1w-repeater-OTA-1.zip", "wio_tracker_l1_1w · репитер");
	LABEL(M6, "ThinkNode M6 · загрузчик 0.9.2-OTAFIX2.3-BP1.4-ota10m");
	LABEL("heltec_wifi_lora32_v4-esp32s3-procpu-repeater-1-update.bin", "Heltec V4 · репитер");
	assert(fw_name_supported("rak4631-repeater-OTA-cb056ec58.zip"));
	assert(!fw_name_supported("t1000_e_bootloader-0.9.2-OTAFIX2.3-BP1.4_s140_7.3.0.zip"));
	assert(!fw_name_supported("thinknode_m5-esp32s3-procpu-companion-cb056ec58-update.bin"));
	assert(!fw_name_supported("rak4631-repeater-cb056ec58.uf2"));
	assert(fw_self_version("zephcore-updater-1.12.0.bin", l, sizeof(l)) && !strcmp(l, "1.12.0"));
	/* Сборка для StickS3: обычной плате не предлагаем и не ставим */
	assert(!fw_self_version("zephcore-updater-sticks3-1.12.0.bin", l, sizeof(l)));
	assert(!fw_self_version("zephcore-updater.bin", l, sizeof(l)));
	assert(!fw_self_version("zephcore-updater-1.2.0.bin.sig", l, sizeof(l)));
	assert(!fw_self_version("rak4631-repeater-OTA-1.zip", l, sizeof(l)));
	assert(fw_ver_newer("1.10.0", "1.9.9") && fw_ver_newer("2.0.0", "1.9.9"));
	assert(!fw_ver_newer("1.1.0", "1.1.0") && !fw_ver_newer("1.0.9", "1.1.0"));
	assert(fw_name_fits_dfu("xiao_nrf52840-repeater-OTA-1.zip", "XIAO_DFU"));
	assert(fw_name_fits_dfu("lilygo_techo-companion-433-OTA-1.zip", "LGTE_DFU"));
	assert(!fw_name_fits_dfu("rak4631-repeater-OTA-1.zip", "XIAO_DFU"));
	assert(!fw_name_fits_dfu("rak4631-repeater-OTA-1.zip", "NEW_DFU"));
	assert(!fw_name_fits_dfu("xiao_nrf52840_ble_bootloader-0.9.2_s140_7.3.0.zip", "XIAO_DFU"));
	assert(!fw_name_fits_dfu("heltec_wifi_lora32_v4-esp32s3-procpu-repeater-1-update.bin", "XIAO_DFU"));
	assert(fw_name_is_esp("heltec_wifi_lora32_v4-esp32s3-procpu-repeater-1-update.bin"));
	assert(!fw_name_is_esp("rak4631-repeater-OTA-1.zip"));

	/* Рабочая сборка видит следующий релиз и не принимает свой за новый. */
	assert(fw_ver_newer("1.3.1", "1.3.0-dev") && !fw_ver_newer("1.3.0", "1.3.0-dev"));
	assert(fw_same_line("rak4631-repeater-OTA-1.zip", "rak4631-repeater-OTA-cb05.zip"));
	assert(!fw_same_line("rak4631-repeater-OTA-1.zip", "rak4631-companion-OTA-1.zip"));
	assert(!fw_same_line("lilygo_techo-companion-OTA-1.zip", "lilygo_techo-companion-433-OTA-1.zip"));
	assert(fw_same_line("heltec_wifi_lora32_v4-repeater-1-update.bin", "heltec_wifi_lora32_v4-repeater-2-update.bin"));
	assert(!fw_same_line("a.zip", "a.zip") && !fw_same_line("", ""));

	strcpy(fw.board, "xiao_nrf52840");
	assert(fw_match_dfu(&fw, "XIAO_DFU") == BOARD_MATCH);
	assert(fw_match_dfu(&fw, "TNM6_DFU") == BOARD_MISMATCH);
	assert(fw_match_dfu(&fw, "AdaDFU") == BOARD_UNKNOWN);
	assert(fw_match_dfu(&fw, "MX25_DFU") == BOARD_MISMATCH);
	assert(!strcmp(fw_dfu_model("4631_DFU"), "RAK4631") && !fw_dfu_model("AdaDFU"));
	strcpy(fw.board, "gat562_30s");
	assert(fw_match_dfu(&fw, "XIAO_DFU") == BOARD_MISMATCH);
	strcpy(fw.board, "heltec_wifi_lora32_v4");
	assert(fw_match_identity(&fw, "Heltec V4") == BOARD_MATCH);
	assert(fw_match_identity(&fw, "Heltec V4.3") == BOARD_MISMATCH);
	char big[120];

	memset(big, 'a', sizeof(big));
	strcpy(big + 95 - 4, ".zip"); /* 95 байт помещается, дальше отказ до чтения файла */
	assert(strcmp(fw_pkg_parse(big, 0, NULL, NULL, &fw), "Слишком длинное имя файла"));
	strcpy(big + 95 - 4, "a.zip");
	assert(!strcmp(fw_pkg_parse(big, 0, NULL, NULL, &fw), "Слишком длинное имя файла"));
	assert(fw.kind == FW_NONE);
	puts("все проверки прошли");
	return 0;
}
