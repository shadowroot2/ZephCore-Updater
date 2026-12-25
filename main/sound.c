#include "sound.h"

#include "sdkconfig.h"

#if CONFIG_ZU_BOARD_STICKS3
#include <math.h>
#include <stdlib.h>

#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "psa/crypto.h"

#define RATE    22050
/* Из 32767. Громче нельзя: на 9000 при батарее 20 % динамик вместе с WiFi просаживал питание, и плата
 * перезагружалась (Brownout). */
#define LEVEL   2500
#define ES8311  0x18
#define PM1_AMP 0x08 /* GPIO3 микросхемы PM1 включает усилитель */

static const char *TAG = "sound";
static i2c_master_dev_handle_t s_codec, s_pm1;
static TaskHandle_t s_task;

static esp_err_t set(i2c_master_dev_handle_t d, uint8_t reg, uint8_t v)
{
	return i2c_master_transmit(d, (uint8_t[]){ reg, v }, 2, 100);
}

static esp_err_t pm1_bits(uint8_t reg, uint8_t clear, uint8_t on)
{
	uint8_t v;

	ESP_RETURN_ON_ERROR(i2c_master_transmit_receive(s_pm1, &reg, 1, &v, 1, 100), TAG, "PM1");
	return set(s_pm1, reg, (uint8_t)((v & ~clear) | on));
}

/* Регистры - из M5Unified: тактовую частоту кодек берёт из BCLK. */
static esp_err_t codec_on(void)
{
	static const uint8_t R[][2] = {
		{ 0x00, 0x80 }, { 0x01, 0xB5 }, { 0x02, 0x18 }, { 0x0D, 0x01 },
		{ 0x12, 0x00 }, { 0x13, 0x10 }, { 0x32, 0xBF }, { 0x37, 0x08 },
	};

	for (size_t i = 0; i < sizeof(R) / sizeof(R[0]); i++) {
		ESP_RETURN_ON_ERROR(set(s_codec, R[i][0], R[i][1]), TAG, "ES8311");
	}
	return pm1_bits(0x11, 0, PM1_AMP);
}

static void tone(i2s_chan_handle_t tx, int hz, int ms)
{
	static int16_t buf[128 * 2];
	const int total = RATE * ms / 1000, edge = total / 4 < RATE / 40 ? total / 4 : RATE / 40;  /* плавные края: без щелчков */
	size_t done;

	for (int at = 0; at < total;) {
		int n = 0;

		for (; n < 128 && at < total; n++, at++) {
			const int e = at < total - at ? at : total - at;
			const float k = e < edge ? (float)e / edge : 1;

			buf[n * 2] = buf[n * 2 + 1] =
				hz ? (int16_t)(LEVEL * k * sinf(6.2831853f * hz * at / RATE)) : 0;
		}
		i2s_channel_write(tx, buf, n * 4, &done, 500);
	}
}

typedef struct { short hz, ms; } note_t;
static const note_t NOTES[][4] = {
	[SND_BOOT] = { { 1175, 90 }, { 1568, 140 } },
	[SND_STEP] = { { 1800, 25 } },
	[SND_SELECT] = { { 1400, 30 }, { 2100, 45 } },
	[SND_BACK] = { { 1200, 35 } },
	[SND_OK] = { { 880, 130 }, { 1175, 130 }, { 1568, 200 } },
	[SND_ERROR] = { { 440, 280 }, { 330, 400 } },
};

/* Кодек и буферы живут, только пока играем: внутренней памяти мало. Но следующего звука немного ждём,
 * иначе щелчки меню запаздывали бы на каждый запуск. */
static esp_err_t play(uint32_t snd)
{
	i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
	const i2s_std_config_t sc = {
		.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
		.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
		.gpio_cfg = { .mclk = 18, .bclk = 17, .ws = 15, .dout = 14, .din = I2S_GPIO_UNUSED },
	};
	i2s_chan_handle_t tx;

	cc.dma_desc_num = 4;
	cc.dma_frame_num = 128;
	cc.auto_clear = true;
	ESP_RETURN_ON_ERROR(i2s_new_channel(&cc, &tx, NULL), TAG, "I2S");
	esp_err_t err = i2s_channel_init_std_mode(tx, &sc);

	if (err == ESP_OK && (err = i2s_channel_enable(tx)) == ESP_OK) {
		err = codec_on(); /* кодеку уже нужен идущий BCLK */
		if (err == ESP_OK) {
			tone(tx, 0, 60);
			do {
				for (int i = 0; i < 4 && NOTES[snd][i].ms; i++) {
					tone(tx, NOTES[snd][i].hz, NOTES[snd][i].ms);
				}
				tone(tx, 0, 30);
			} while (xTaskNotifyWait(0, 0, &snd, pdMS_TO_TICKS(1500)));
		}
		pm1_bits(0x11, PM1_AMP, 0);
		set(s_codec, 0x12, 0x02); /* выключить ЦАП и аналоговую часть */
		set(s_codec, 0x0D, 0xFA);
		i2s_channel_disable(tx);
	}
	i2s_del_channel(tx);
	return err;
}

static void sound_task(void *arg)
{
	uint32_t snd;

	for (;;) {
		xTaskNotifyWait(0, 0, &snd, portMAX_DELAY);
		const esp_err_t err = play(snd);

		if (err != ESP_OK) {
			ESP_LOGW(TAG, "не сыграл: %s", esp_err_to_name(err));
		}
	}
}

/* Аппаратное шифрование берёт канал DMA при первом большом хеше и больше не отдаёт. Если до этого канал
 * побывал у I2S, хеши считаются неверно и ни один сертификат не проходит проверку (ESP-IDF 6.0.1).
 * Поэтому пусть шифрование займёт свой канал раньше звука. */
static bool crypto_first(void)
{
	uint8_t hash[32], *buf = heap_caps_calloc(1, 4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
	size_t n;
	const bool ok = buf && psa_crypto_init() == PSA_SUCCESS &&
			psa_hash_compute(PSA_ALG_SHA_256, buf, 4096, hash, sizeof(hash), &n) == PSA_SUCCESS;

	free(buf);
	return ok;
}

void sound_init(i2c_master_bus_handle_t bus, i2c_master_dev_handle_t pm1)
{
	const i2c_device_config_t dc = { .device_address = ES8311, .scl_speed_hz = 100000 };

	s_pm1 = pm1;
	/* Без звука работать можно, поэтому ошибка не фатальна. */
	if (!crypto_first() || i2c_master_bus_add_device(bus, &dc, &s_codec) != ESP_OK || pm1_bits(0x16, 0xC0, 0) != ESP_OK ||
	    pm1_bits(0x11, PM1_AMP, 0) != ESP_OK || pm1_bits(0x13, PM1_AMP, 0) != ESP_OK ||
	    pm1_bits(0x10, 0, PM1_AMP) != ESP_OK ||
	    xTaskCreateWithCaps(sound_task, "sound", 4096, NULL, 4, &s_task, MALLOC_CAP_SPIRAM) != pdPASS) {
		ESP_LOGE(TAG, "звук не завёлся");
		s_task = NULL;
	}
}

void sound_play(sound_t s)
{
	if (s_task) {
		xTaskNotify(s_task, s, eSetValueWithOverwrite);
	}
}
#else
void sound_play(sound_t s) { (void)s; }
#endif
