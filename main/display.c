#include "display.h"

#include "board.h"

#if !CONFIG_ZU_BOARD_STICKS3
void display_init(void) {}
#else

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "ble.h"
#include "led.h"
#include "menu.h"
#include "sound.h"
#include "net.h"
#include "nodes.h"
#include "portal.h"
#include "release.h"
#include "tg.h"
#include "ui.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_rom_crc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

/* Выводы: https://docs.m5stack.com/en/core/StickS3 */
#define PIN_MOSI 39
#define PIN_SCK  40
#define PIN_DC   45
#define PIN_CS   41
#define PIN_RST  21
#define PIN_BL   38
#define PIN_SDA  47
#define PIN_SCL  48
#define PIN_KEY1 BOARD_MENU_GPIO
#define PIN_KEY2 BOARD_BTN_GPIO
#define PM1_ADDR 0x6E /* M5PM1: питание экрана, аккумулятор */

/* Задача экрана и прерывание SPI обязаны быть на одном ядре. На разных задача просит шину, пока прерывание
 * ещё выходит, оно просьбу не замечает (spi_bus_lock в ESP-IDF 6.0.1), и экран замирает навсегда. */
#define LCD_CORE  1
#define STRIP_H   5   /* столько строк за одну передачу */
#define BL_MAX    1023
#define BL_DIM    20 /* 2 % */
#define BRIGHT_US (60 * 1000000LL) /* аккумулятор маленький, 250 мА·ч: потом приглушаем */

static const char *TAG = "display";
#define NET_LOST_US (15 * 1000000LL) /* обрыв короче - не повод для мелодии */
static i2c_master_dev_handle_t s_pm1;
static esp_lcd_panel_handle_t s_panel;
static SemaphoreHandle_t s_sent;
static uint16_t *s_frame, *s_strip;
static volatile bool s_battery, s_charging, s_off;
static volatile bye_t s_bye;
static volatile int s_pct = -1;
static SemaphoreHandle_t s_dark; /* экран погашен, можно спать */

static esp_err_t pm1_read(uint8_t reg, uint8_t *v, size_t n)
{
	return i2c_master_transmit_receive(s_pm1, &reg, 1, v, n, 100);
}

static esp_err_t pm1_write(uint8_t reg, uint8_t v)
{
	return i2c_master_transmit(s_pm1, (uint8_t[]){ reg, v }, 2, 100);
}

static esp_err_t pm1_bits(uint8_t reg, uint8_t clear, uint8_t set)
{
	uint8_t v;

	ESP_RETURN_ON_ERROR(pm1_read(reg, &v, 1), TAG, "PM1, регистр %02x", reg);
	return pm1_write(reg, (uint8_t)((v & ~clear) | set));
}

/* Питание экрана включает GPIO2 микросхемы PM1. Порядок команд - из драйвера M5GFX. */
static esp_err_t power_on(void)
{
	i2c_master_bus_config_t bc = {
		.i2c_port = -1, .sda_io_num = PIN_SDA, .scl_io_num = PIN_SCL,
		.clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
		.flags.enable_internal_pullup = true,
	};
	i2c_device_config_t dc = { .device_address = PM1_ADDR, .scl_speed_hz = 100000 };
	i2c_master_bus_handle_t bus;
	esp_err_t err = ESP_FAIL;

	ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bc, &bus), TAG, "I2C");
	ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &dc, &s_pm1), TAG, "I2C");
	/* PM1 мог уснуть: первое обращение его только будит. Заодно запрещаем сон. */
	for (int i = 0; i < 10 && err != ESP_OK; i++) {
		if (i) {
			vTaskDelay(pdMS_TO_TICKS(20));
		}
		err = pm1_write(0x09, 0x00);
	}
	ESP_RETURN_ON_ERROR(err, TAG, "PM1 не отвечает");
	ESP_RETURN_ON_ERROR(pm1_bits(0x16, 0x30, 0), TAG, "PM1");    /* GPIO2 - обычный вывод */
	ESP_RETURN_ON_ERROR(pm1_bits(0x10, 0, 0x04), TAG, "PM1");    /* на выход */
	ESP_RETURN_ON_ERROR(pm1_bits(0x13, 0x04, 0), TAG, "PM1");    /* push-pull */
	ESP_RETURN_ON_ERROR(pm1_bits(0x16, 0x03, 0), TAG, "PM1");    /* GPIO0 - вход: идёт ли зарядка */
	ESP_RETURN_ON_ERROR(pm1_bits(0x10, 0x01, 0), TAG, "PM1");
	sound_init(bus, s_pm1);
	ESP_RETURN_ON_ERROR(pm1_bits(0x11, 0, 0x04), TAG, "PM1");    /* включить */
	/* Звук - только после этого: усилитель включается в том же регистре из другой задачи, и одна запись
	 * стирала бы другую. */
	/* Батарея села так, что плата сбросилась: звук просадил бы её снова, и так по кругу. */
	if (cfg()->sound && esp_reset_reason() != ESP_RST_BROWNOUT) {
		sound_play(SND_BOOT);
	}
	return ESP_OK;
}

static void backlight(int duty)
{
	ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
	ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

/* Вызывается из прерывания: полоса ушла на экран, буфер свободен. */
static bool IRAM_ATTR on_sent(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx)
{
	BaseType_t woken = pdFALSE;

	xSemaphoreGiveFromISR(s_sent, &woken);
	/* Ответ этой функции драйвер не читает, и без переключения задача спала бы до тика: 100 мс на картинку. */
	portYIELD_FROM_ISR(woken);
	return woken == pdTRUE;
}

static esp_err_t panel_init(void)
{
	ledc_timer_config_t lt = {
		.speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
		.timer_num = LEDC_TIMER_0, .freq_hz = 5000, .clk_cfg = LEDC_AUTO_CLK,
	};
	ledc_channel_config_t lc = {
		.gpio_num = PIN_BL, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_0,
		.timer_sel = LEDC_TIMER_0, .duty = 0,
	};
	spi_bus_config_t sb = {
		.mosi_io_num = PIN_MOSI, .miso_io_num = -1, .sclk_io_num = PIN_SCK,
		.quadwp_io_num = -1, .quadhd_io_num = -1,
		.max_transfer_sz = UI_W * STRIP_H * 2,
		.isr_cpu_id = LCD_CORE ? ESP_INTR_CPU_AFFINITY_1 : ESP_INTR_CPU_AFFINITY_0,
	};
	esp_lcd_panel_io_spi_config_t io = {
		.cs_gpio_num = PIN_CS, .dc_gpio_num = PIN_DC, .spi_mode = 0,
		.pclk_hz = 40 * 1000 * 1000, .trans_queue_depth = 2,
		.on_color_trans_done = on_sent, .lcd_cmd_bits = 8, .lcd_param_bits = 8,
	};
	esp_lcd_panel_dev_config_t pc = {
		.reset_gpio_num = PIN_RST, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
		.bits_per_pixel = 16,
	};
	esp_lcd_panel_io_handle_t h;

	s_sent = xSemaphoreCreateBinary();
	s_frame = heap_caps_malloc(UI_W * UI_H * 2, MALLOC_CAP_SPIRAM);
	s_strip = heap_caps_malloc(UI_W * STRIP_H * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
	if (!s_sent || !s_frame || !s_strip) {
		return ESP_ERR_NO_MEM;
	}
	ESP_RETURN_ON_ERROR(ledc_timer_config(&lt), TAG, "подсветка");
	ESP_RETURN_ON_ERROR(ledc_channel_config(&lc), TAG, "подсветка");
	ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &sb, SPI_DMA_CH_AUTO), TAG, "SPI");
	ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi(SPI2_HOST, &io, &h), TAG, "SPI");
	ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(h, &pc, &s_panel), TAG, "ST7789");
	ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "ST7789");
	ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "ST7789");
	ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(s_panel, true), TAG, "ST7789");
	/* Экран 135x240 лежит в середине памяти 240x320 (52, 40), а мы повёрнуты набок. */
	ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(s_panel, true), TAG, "ST7789");
	ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(s_panel, true, false), TAG, "ST7789");
	return esp_lcd_panel_set_gap(s_panel, 40, 53);
}

static void push(void)
{
	for (int y = 0; y < UI_H; y += STRIP_H) {
		memcpy(s_strip, s_frame + y * UI_W, UI_W * STRIP_H * 2);
		if (esp_lcd_panel_draw_bitmap(s_panel, 0, y, UI_W, y + STRIP_H, s_strip) != ESP_OK ||
		    !xSemaphoreTake(s_sent, pdMS_TO_TICKS(200))) {
			ESP_LOGW(TAG, "экран не принял картинку");
			return;
		}
	}
}

/* Напряжение литиевого аккумулятора в проценты, грубо. */
static int percent(int mv)
{
	static const struct { int mv, pct; } T[] = {
		{ 3300, 0 }, { 3600, 10 }, { 3700, 25 }, { 3800, 45 }, { 3900, 62 }, { 4000, 78 }, { 4150, 100 },
	};

	if (mv <= T[0].mv) {
		return 0;
	}
	for (size_t i = 1; i < sizeof(T) / sizeof(T[0]); i++) {
		if (mv < T[i].mv) {
			return T[i - 1].pct + (mv - T[i - 1].mv) * (T[i].pct - T[i - 1].pct) /
						      (T[i].mv - T[i - 1].mv);
		}
	}
	return 100;
}

/* Раз в две секунды. Под нагрузкой WiFi напряжение прыгает, поэтому показываем сглаженное. */
static void read_power(ui_t *u)
{
	static int avg; /* мВ * 16 */
	static int64_t logged;
	static uint16_t hist[180]; /* напряжение без USB, раз в минуту: по нему сверяем таблицу */
	static int hist_n;
	uint8_t v[4], in = 1; /* аккумулятор и вход USB, мВ, младший байт первый */

	if (pm1_read(0x22, v, sizeof(v)) != ESP_OK) {
		return; /* разовый сбой: остаётся прежнее значение */
	}
	const int mv = v[0] | v[1] << 8, vin = v[2] | v[3] << 8;
	const bool usb = vin > 4000;

	if (!avg || usb != u->usb) { /* зарядка сдвигает напряжение: начинаем заново */
		avg = mv * 16;
		u->batt = -1;
		hist_n = usb ? hist_n : 0;
	}
	avg += mv - avg / 16;
	u->usb = usb;
	s_battery = !usb;
	pm1_read(0x12, &in, 1); /* GPIO0 внизу - идёт зарядка */
	u->charging = usb && !(in & 1);
	s_charging = u->charging;

	const int pct = percent(avg / 16);

	if (u->batt < 0 || abs(pct - u->batt) >= 2 || pct == 0 || pct == 100) {
		u->batt = pct;
	}
	s_pct = u->batt;
	if (!logged || esp_timer_get_time() - logged > 60 * 1000000LL) {
		logged = esp_timer_get_time();
		ESP_LOGI(TAG, "аккумулятор %d мВ (сейчас %d), %d %%, USB %d мВ%s", avg / 16, mv,
			 u->batt, vin, u->charging ? ", заряжается" : "");
		/* Заданиям нужен цельный кусок под стек, см. job_start() */
		ESP_LOGI(TAG, "внутренняя память: свободно %u, цельный кусок %u, минимум был %u",
			 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
			 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
			 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
		if (!usb && hist_n < (int)(sizeof(hist) / sizeof(hist[0]))) {
			hist[hist_n++] = (uint16_t)(avg / 16);
		}
		for (int k = 0; usb && k < hist_n; k++) {
			printf("%s%u%s", k ? " " : "без USB, мВ по минутам: ", hist[k], k == hist_n - 1 ? "\n" : "");
		}
	}
}

static void read_state(ui_t *u)
{
	static op_status_t st; /* почти 2 КБ, для стека много */
	static uint32_t seen;
	const led_mode_t led = led_get();
	const bool def = strcmp(cfg()->ap_pass, AP_PASS_DEFAULT) == 0;

	op_get_status(&st);
	/* Фоновые проверки идут сами по себе: меню из-за них не прячем. */
	const bool busy = op_active() && st.who != OP_SYS;

	/* Короткое нажатие - «назад» в меню, подсказку про удержание показываем не сразу. */
	static int64_t held;

	u->hold = (ui_hold_t)led_get_hold();
	held = u->hold == UI_HOLD_NONE ? 0 : held ? held : esp_timer_get_time();
	if (u->hold == UI_HOLD_PRESSED && esp_timer_get_time() - held < 400000) {
		u->hold = UI_HOLD_NONE;
	}
	u->busy = busy;
	u->clients = 0;
	u->pass[0] = u->text[0] = 0;
	u->pct = -1;
	u->found = ble_scan_found();
	u->stopping = menu_stopping();
	u->job = led == LED_SCAN ? UI_SCAN : led == LED_DOWNLOAD ? UI_DOWNLOAD : led == LED_FLASH ? UI_FLASH : UI_WORK;
	if (u->job == UI_SCAN && u->found < 0) { /* ищем только пока есть что считать */
		u->job = UI_WORK;
	}
	u->outdated = menu_outdated();
	strlcpy(u->fresh, self_new(), sizeof(u->fresh));
	u->qr[0] = 0;
	u->result = busy ? UI_NONE : led == LED_OK ? UI_OK : led == LED_ERROR ? UI_ERROR : UI_NONE;
	if (busy) {
		ui_short(u->text, sizeof(u->text), st.text, false);
		u->pct = st.pct;
	} else if (u->result == UI_NONE) {
		seen = st.res_id;
	} else if (seen != st.res_id) { /* итог именно этого дела, а не прошлого */
		ui_short(u->text, sizeof(u->text), st.res, true);
		utf8_clean_text(u->text); /* могли разрезать букву пополам */
	}

	bool ok;

	static char res[512];

	if (!busy && menu_result(&ok, res, sizeof(res))) {
		ui_short(u->text, sizeof(u->text), res, true);
		utf8_clean_text(u->text);
		u->result = ok ? UI_OK : UI_ERROR;
	} else if (u->menu) { /* в меню итог уже видели */
		u->result = UI_NONE;
	}
	if (led == LED_SETUP) {
		u->mode = UI_SETUP;
		u->busy = false;
		strlcpy(u->ssid, PORTAL_SSID, sizeof(u->ssid));
		static bool qr, was; /* меню здесь нет: KEY1 меняет текст на QR-код и обратно */
		const bool key = gpio_get_level(PIN_KEY1) == 0;

		qr ^= key && !was;
		was = key;
		if (qr) {
			ui_wifi_qr(u->qr, sizeof(u->qr), PORTAL_SSID, cfg()->ap_pass);
		}
	} else if (net_on_node()) {
		u->mode = UI_NODE;
		strlcpy(u->ssid, OTA_SSID, sizeof(u->ssid));
	} else if (net_local()) {
		u->mode = UI_LOCAL;
		u->clients = net_local_clients();
		strlcpy(u->ssid, LOCAL_SSID, sizeof(u->ssid));
	} else {
		u->mode = net_connected() ? UI_ROUTER : UI_CONNECTING;
		strlcpy(u->ssid, cfg()->ssid, sizeof(u->ssid));
	}
	if (u->mode == UI_SETUP || u->mode == UI_LOCAL) {
		strlcpy(u->addr, "http://192.168.4.1", sizeof(u->addr));
		strlcpy(u->pass, def ? AP_PASS_DEFAULT : "", sizeof(u->pass));
	} else {
		esp_netif_ip_info_t ip = { 0 };
		esp_netif_t *n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");

		if (n) {
			esp_netif_get_ip_info(n, &ip);
		}
		snprintf(u->addr, sizeof(u->addr), "http://" IPSTR, IP2STR(&ip.ip));
	}
	u->tg = !cfg()->tg ? UI_TG_OFF : tg_online() ? UI_TG_UP : UI_TG_DOWN;
}

bool display_on_battery(void) { return s_battery; }
int display_battery(void) { return s_pct; }
bool display_charging(void) { return s_charging; }
void display_bye(bye_t why) { s_bye = why; }

void display_off(void)
{
	if (s_dark && s_panel) {
		s_off = true;
		xSemaphoreTake(s_dark, pdMS_TO_TICKS(5000));
	}
}

/* Заливка могла закончиться проверкой и настройкой узла: ждём конца всего дела. */
static void signal_end(void)
{
	static bool flashed;
	const led_mode_t led = led_get();

	if (op_active()) {
		flashed |= led == LED_FLASH;
	} else if (flashed) {
		flashed = false;
		if (cfg()->sound && (led == LED_OK || led == LED_ERROR)) {
			sound_play(led == LED_OK ? SND_OK : SND_ERROR);
		}
	}
}

/* Роутер дал адрес. Молчим после короткого обрыва и после точки узла: там своя мелодия - итог заливки. */
static void signal_net(ui_mode_t mode)
{
	static bool up, node;
	static int64_t seen = -NET_LOST_US;
	const int64_t t = esp_timer_get_time();

	if (mode != UI_ROUTER) {
		up = false;
		node = mode == UI_NODE || (node && mode == UI_CONNECTING);
		return;
	}
	if (!up && !node && t - seen > NET_LOST_US && cfg()->sound) {
		ESP_LOGI(TAG, "сеть есть, играю");
		sound_play(SND_NET);
	}
	up = true;
	node = false;
	seen = t;
}

/* Прощаемся и выключаемся или перезагружаемся. Не возвращается. */
static void leave(ui_t *u, bye_t why)
{
	ESP_LOGI(TAG, "%s", why == BYE_REBOOT ? "перезагружаюсь" : why == BYE_LOW ? "выключаюсь: аккумулятор сел" : "выключаюсь");
	u->leaving = true;
	u->low = why == BYE_LOW;
	u->uptime = esp_timer_get_time() / 1000000;
	u->reboot = why == BYE_REBOOT;
	ui_render(u, s_frame);
	push();
	backlight(BL_MAX * menu_bright() / 100);
	if (cfg()->sound) {
		sound_off();
	}
	if (u->low || !cfg()->sound) {
		vTaskDelay(pdMS_TO_TICKS(u->low ? 3000 : 1000)); /* успеть прочитать */
	}
	backlight(0);
	if (why == BYE_REBOOT) {
		esp_restart();
	}
	pm1_bits(0x4A, 0x01, 0);
	pm1_write(0x3C, 0x00); /* таймер PM1 не должен включить нас обратно */
	vTaskDelay(pdMS_TO_TICKS(120)); /* пауза перед командой - из драйвера M5PM1 */
	pm1_write(0x0C, 0xA1);
	vTaskDelay(pdMS_TO_TICKS(3000));
	ESP_LOGE(TAG, "PM1 не выключил питание"); /* дальше двойное нажатие он выполнит сам */
	esp_restart();
}

/* Два нажатия кнопки питания: прощаемся и выключаемся, но дело не обрываем. Одно нажатие - сброс,
 * его PM1 по-прежнему делает сам: поможет, если прошивка зависла. */
static void power_key(ui_t *u)
{
	static int64_t denied, pressed;
	const int64_t t = esp_timer_get_time();
	uint8_t key;

	u->denied = denied && t - denied < 3 * 1000000LL;
	/* Бит 7 - кнопку нажимали с прошлого чтения. О двойном нажатии PM1 должен сообщать в регистре 0x42,
	 * но на деле молчит, поэтому считаем нажатия сами. Первые секунды замка дел ещё нет. */
	if (pm1_read(0x48, &key, 1) != ESP_OK || !(key & 0x80) || t < 5 * 1000000LL) {
		return;
	}
	if (!pressed || t - pressed > 700 * 1000) {
		pressed = t;
		return;
	}
	pressed = 0;
	/* Замок не отпускаем: выключаемся. Ждём чуть-чуть: его могли взять на миг, чтобы прочитать списки. */
	if (op_ready() && (op_active() || !op_try(OP_SYS, 500))) {
		ESP_LOGW(TAG, "идёт дело, не выключаюсь");
		denied = t;
		u->denied = true;
		return;
	}
	leave(u, BYE_OFF);
}

/* Зелёный индикатор на корпусе: его держит PM1, бит LED_EN. */
static void green_led(void)
{
	static int now = -1;
	const int want = cfg()->led;

	if (want != now && pm1_bits(0x06, want ? 0 : 0x10, want ? 0x10 : 0) == ESP_OK) {
		now = want;
	}
}

static void display_task(void *arg)
{
	static ui_t now, last;
	uint32_t crc = 0;
	int64_t bright = esp_timer_get_time(), power = 0;
	int duty = 0;
	bool first = true;

	/* Двойное нажатие кнопки питания выполняем мы, а не PM1, см. power_key(). Не здесь - значит, экран не
	 * завёлся, и пусть выключает PM1. */
	if (pm1_bits(0x4A, 0, 0x01) != ESP_OK) {
		ESP_LOGW(TAG, "кнопка питания выключит без мелодии");
	}
	now.batt = -1;
	strlcpy(now.ver, esp_app_get_description()->version, sizeof(now.ver));
	for (;; vTaskDelay(pdMS_TO_TICKS(50))) {
		int64_t t = esp_timer_get_time();

		if (first || t - power > 2 * 1000000LL) {
			read_power(&now);
			green_led();
			power = t;
		}
		if (s_off) {
			now.sleeping = true;
			ui_render(&now, s_frame);
			push();
			backlight(BL_MAX * menu_bright() / 100);
			vTaskDelay(pdMS_TO_TICKS(1500));
			backlight(0);
			esp_lcd_panel_disp_on_off(s_panel, false);
			pm1_bits(0x11, 0x0C, 0); /* питание экрана и усилителя */
			pm1_bits(0x4A, 0x01, 0); /* пока спим, выключает сам PM1 */
			xSemaphoreGive(s_dark);
			vTaskSuspend(NULL);
		}
		if (s_bye != BYE_NONE) {
			leave(&now, s_bye);
		}
		signal_end();
		now.tick++;
		now.menu = menu_lock(now.tick);
		menu_unlock();
		read_state(&now);
		signal_net(now.mode);
		power_key(&now);
		/* Заряд меняется сам по себе, экран из-за него не будим. */
		last.batt = now.batt;
		last.usb = now.usb;
		last.charging = now.charging;
		last.tick = now.tick;
		if (first || memcmp(&now, &last, sizeof(now)) != 0 || now.busy ||
		    gpio_get_level(PIN_KEY1) == 0 || gpio_get_level(PIN_KEY2) == 0) {
			bright = t;
		}
		last = now;

		now.menu = menu_lock(now.tick); /* пока рисуем, меню не меняется */
		ui_render(&now, s_frame);
		menu_unlock();
		uint32_t c = esp_rom_crc32_le(0, (const uint8_t *)s_frame, UI_W * UI_H * 2);

		if (first || c != crc) {
			push();
			crc = c;
		}
		int want = t - bright < BRIGHT_US ? BL_MAX * menu_bright() / 100 : BL_DIM;

		if (want != duty) {
			backlight(want);
			duty = want;
		}
		if (first) {
			esp_lcd_panel_disp_on_off(s_panel, true);
			first = false;
		}
	}
}

void display_init(void)
{
	const gpio_config_t keys = {
		.pin_bit_mask = 1ULL << PIN_KEY1 | 1ULL << PIN_KEY2,
		.mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE,
	};
	esp_err_t err = gpio_config(&keys);

	/* Без экрана работать можно, поэтому ошибка не фатальна. */
	if (err == ESP_OK) {
		err = power_on();
	}
	if (err == ESP_OK) {
		vTaskDelay(pdMS_TO_TICKS(20));
		err = panel_init();
	}
	if (err != ESP_OK) {
		ESP_LOGE(TAG, "экран не завёлся: %s", esp_err_to_name(err));
		return;
	}
	s_dark = xSemaphoreCreateBinary();
	/* Внутренней памяти мало, а во flash эта задача не ходит: её стек может лежать в PSRAM. */
	if (xTaskCreatePinnedToCoreWithCaps(display_task, "display", 6144, NULL, 7, NULL, LCD_CORE, MALLOC_CAP_SPIRAM) != pdPASS) {
		ESP_LOGE(TAG, "не хватило памяти");
	}
}
#endif
