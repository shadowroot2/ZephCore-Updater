#include "cfg.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "nvs.h"
#include "nvs_flash.h"

#define NS "cfg"
static cfg_t s_cfg;

const cfg_t *cfg(void) { return &s_cfg; }

static bool get_str(nvs_handle_t h, const char *key, char *out, size_t len)
{
	if (nvs_get_str(h, key, out, &len) != ESP_OK) {
		out[0] = 0;
		return false;
	}
	return true;
}

bool cfg_load(void)
{
	nvs_handle_t h;
	uint8_t v = 0;

	memset(&s_cfg, 0, sizeof(s_cfg));
	strcpy(s_cfg.ap_pass, AP_PASS_DEFAULT);
	s_cfg.ble_pin = BLE_PIN_DEFAULT;
	s_cfg.bright = 70;
	s_cfg.sound = true;
	s_cfg.led = true;
	s_cfg.sleep_min = 15;
	cfg_put_zone(&s_cfg, cfg_zone_find(TZ_DEFAULT));
	if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
		return false;
	}
	uint8_t ai = 1; /* в 1.2.0 помощник включался самим ключом */
	uint8_t svc = 1; /* до версии 1.1 был только бот */

	s_cfg.svc_set = nvs_get_u8(h, "svc", &svc) == ESP_OK;
	s_cfg.tg = svc & 1;
	s_cfg.web = svc & 2;
	get_str(h, "ssid", s_cfg.ssid, sizeof(s_cfg.ssid));
	get_str(h, "token", s_cfg.token, sizeof(s_cfg.token));
	get_str(h, "webpass", s_cfg.web_pass, sizeof(s_cfg.web_pass));
	if (!get_str(h, "appass", s_cfg.ap_pass, sizeof(s_cfg.ap_pass)) || !s_cfg.ap_pass[0]) {
		strcpy(s_cfg.ap_pass, AP_PASS_DEFAULT);
	}
	get_str(h, "aikey", s_cfg.ai_key, sizeof(s_cfg.ai_key));
	nvs_get_u8(h, "ai", &ai);
	nvs_get_u8(h, "bright", &s_cfg.bright);
	uint8_t sound = 1, led = 1;

	nvs_get_u8(h, "sound", &sound);
	s_cfg.sound = sound;
	nvs_get_u8(h, "led", &led);
	s_cfg.led = led;
	nvs_get_u8(h, "sleep", &s_cfg.sleep_min);
	if (nvs_get_i16(h, "tz", &s_cfg.tz) == ESP_OK) {
		get_str(h, "zone", s_cfg.zone, sizeof(s_cfg.zone));
	}
	nvs_get_u32(h, "blepin", &s_cfg.ble_pin); /* нет ключа - остаётся прежнее значение */
	s_cfg.ai = ai && s_cfg.ai_key[0];
	nvs_get_i64(h, "admin", &s_cfg.admin);
	get_str(h, "pass", s_cfg.pass, sizeof(s_cfg.pass));
	nvs_get_u8(h, "verified", &v);
	s_cfg.verified = v;
	nvs_close(h);
	/* Без WiFi плата работает через свою сеть, для неё нужна веб-страница. */
	return (s_cfg.ssid[0] || s_cfg.web) && (s_cfg.tg || s_cfg.web) &&
	       (!s_cfg.tg || (s_cfg.token[0] && s_cfg.admin > 0)) &&
	       (!s_cfg.web || s_cfg.web_pass[0]);
}

esp_err_t cfg_save(const cfg_t *c)
{
	nvs_handle_t h;
	esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);

	if (err != ESP_OK) {
		return err;
	}
	if ((err = nvs_set_str(h, "ssid", c->ssid)) == ESP_OK &&
	    (err = nvs_set_str(h, "pass", c->pass)) == ESP_OK &&
	    (err = nvs_set_str(h, "token", c->token)) == ESP_OK &&
	    (err = nvs_set_i64(h, "admin", c->admin)) == ESP_OK &&
	    (err = nvs_set_str(h, "webpass", c->web_pass)) == ESP_OK &&
	    (err = nvs_set_str(h, "appass", c->ap_pass)) == ESP_OK &&
	    (err = nvs_set_str(h, "aikey", c->ai_key)) == ESP_OK &&
	    (err = nvs_set_u8(h, "ai", c->ai)) == ESP_OK &&
	    (err = nvs_set_u32(h, "blepin", c->ble_pin)) == ESP_OK &&
	    (err = nvs_set_i16(h, "tz", c->tz)) == ESP_OK &&
	    (err = nvs_set_str(h, "zone", c->zone)) == ESP_OK &&
	    (err = nvs_set_u8(h, "svc", c->tg | c->web << 1)) == ESP_OK &&
	    (err = nvs_set_u8(h, "verified", c->verified)) == ESP_OK) {
		nvs_erase_key(h, "portal");
		err = nvs_commit(h);
	}
	nvs_close(h);
	return err;
}

void cfg_set_verified(void)
{
	nvs_handle_t h;

	if (s_cfg.verified || nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
		return;
	}
	nvs_set_u8(h, "verified", 1);
	nvs_commit(h);
	nvs_close(h);
	s_cfg.verified = true;
}

bool cfg_ai(void) { return s_cfg.ai && s_cfg.ai_key[0]; }

esp_err_t cfg_set_ai(bool on)
{
	nvs_handle_t h;
	esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);

	if (err != ESP_OK) {
		return err;
	}
	err = nvs_set_u8(h, "ai", on);
	if (err == ESP_OK) {
		err = nvs_commit(h);
	}
	nvs_close(h);
	if (err == ESP_OK) {
		s_cfg.ai = on;
	}
	return err;
}

static esp_err_t set_u8(const char *key, uint8_t v)
{
	nvs_handle_t h;
	esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);

	if (err != ESP_OK) {
		return err;
	}
	err = nvs_set_u8(h, key, v);
	if (err == ESP_OK) {
		err = nvs_commit(h);
	}
	nvs_close(h);
	return err;
}

esp_err_t cfg_set_bright(uint8_t pct)
{
	const esp_err_t err = set_u8("bright", pct);

	s_cfg.bright = err == ESP_OK ? pct : s_cfg.bright;
	return err;
}

esp_err_t cfg_set_sound(bool on)
{
	const esp_err_t err = set_u8("sound", on);

	s_cfg.sound = err == ESP_OK ? on : s_cfg.sound;
	return err;
}

esp_err_t cfg_set_led(bool on)
{
	const esp_err_t err = set_u8("led", on);

	s_cfg.led = err == ESP_OK ? on : s_cfg.led;
	return err;
}

esp_err_t cfg_set_sleep(uint8_t min)
{
	const esp_err_t err = set_u8("sleep", min);

	s_cfg.sleep_min = err == ESP_OK ? min : s_cfg.sleep_min;
	return err;
}

static const struct { const char *name; int16_t min; } ZONES[] = {
	{ "Pacific/Honolulu", -600 },
	{ "America/Anchorage", -540 },
	{ "America/Los_Angeles", -480 },
	{ "America/Denver", -420 },
	{ "America/Chicago", -360 },
	{ "America/New_York", -300 },
	{ "America/Sao_Paulo", -180 },
	{ "Atlantic/Azores", -60 },
	{ "UTC", 0 },
	{ "Europe/London", 0 },
	{ "Europe/Berlin", 60 },
	{ "Europe/Warsaw", 60 },
	{ "Europe/Belgrade", 60 },
	{ "Europe/Kaliningrad", 120 },
	{ "Europe/Kyiv", 120 },
	{ "Europe/Chisinau", 120 },
	{ "Europe/Riga", 120 },
	{ "Europe/Helsinki", 120 },
	{ "Asia/Jerusalem", 120 },
	{ "Europe/Moscow", 180 },
	{ "Europe/Minsk", 180 },
	{ "Europe/Istanbul", 180 },
	{ "Asia/Tehran", 210 },
	{ "Europe/Samara", 240 },
	{ "Asia/Tbilisi", 240 },
	{ "Asia/Yerevan", 240 },
	{ "Asia/Baku", 240 },
	{ "Asia/Dubai", 240 },
	{ "Asia/Kabul", 270 },
	{ "Asia/Almaty", 300 },
	{ "Asia/Astana", 300 },
	{ "Asia/Tashkent", 300 },
	{ "Asia/Yekaterinburg", 300 },
	{ "Asia/Ashgabat", 300 },
	{ "Asia/Dushanbe", 300 },
	{ "Asia/Kolkata", 330 },
	{ "Asia/Kathmandu", 345 },
	{ "Asia/Bishkek", 360 },
	{ "Asia/Omsk", 360 },
	{ "Asia/Novosibirsk", 420 },
	{ "Asia/Krasnoyarsk", 420 },
	{ "Asia/Bangkok", 420 },
	{ "Asia/Irkutsk", 480 },
	{ "Asia/Shanghai", 480 },
	{ "Asia/Yakutsk", 540 },
	{ "Asia/Tokyo", 540 },
	{ "Australia/Adelaide", 570 },
	{ "Asia/Vladivostok", 600 },
	{ "Australia/Sydney", 600 },
	{ "Asia/Magadan", 660 },
	{ "Asia/Kamchatka", 720 },
	{ "Pacific/Auckland", 720 },
};

int cfg_zone_count(void) { return sizeof(ZONES) / sizeof(ZONES[0]); }
const char *cfg_zone_name(int i) { return ZONES[i].name; }

int cfg_zone_find(const char *name)
{
	for (int i = 0; i < cfg_zone_count(); i++) {
		if (strcasecmp(ZONES[i].name, name) == 0) {
			return i;
		}
	}
	return -1;
}

void cfg_zone_label(int i, char *out, uint32_t len)
{
	const int min = i < 0 ? s_cfg.tz : ZONES[i].min, a = min < 0 ? -min : min;
	const char *name = i >= 0 ? ZONES[i].name : s_cfg.zone[0] ? s_cfg.zone : "GMT";
	char m[8] = "";

	if (a % 60) {
		snprintf(m, sizeof(m), ":%02u", (unsigned)(a % 60) % 60);
	}
	snprintf(out, len, "%s %c%d%s", name, min < 0 ? '-' : '+', a / 60, m);
}

int cfg_tz(void) { return s_cfg.tz; }

void cfg_put_zone(cfg_t *c, int i)
{
	c->tz = ZONES[i].min;
	snprintf(c->zone, sizeof(c->zone), "%s", ZONES[i].name);
}

static esp_err_t save_zone(const cfg_t *c)
{
	nvs_handle_t h;
	esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);

	if (err != ESP_OK) {
		return err;
	}
	if ((err = nvs_set_i16(h, "tz", c->tz)) == ESP_OK && (err = nvs_set_str(h, "zone", c->zone)) == ESP_OK) {
		err = nvs_commit(h);
	}
	nvs_close(h);
	if (err == ESP_OK) {
		s_cfg.tz = c->tz;
		strcpy(s_cfg.zone, c->zone);
	}
	return err;
}

esp_err_t cfg_set_zone(int i)
{
	cfg_t c = s_cfg;

	if (i < 0 || i >= cfg_zone_count()) {
		return ESP_ERR_INVALID_ARG;
	}
	cfg_put_zone(&c, i);
	return save_zone(&c);
}

esp_err_t cfg_set_tz(int min)
{
	cfg_t c = s_cfg;

	if (min < TZ_MIN || min > TZ_MAX) {
		return ESP_ERR_INVALID_ARG;
	}
	c.tz = min;
	c.zone[0] = 0;
	return save_zone(&c);
}

esp_err_t cfg_erase(void)
{
	nvs_handle_t h;
	esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);

	if (err != ESP_OK) {
		return err;
	}
	err = nvs_erase_all(h);
	if (err == ESP_OK) {
		err = nvs_commit(h);
	}
	nvs_close(h);
	return err;
}

esp_err_t cfg_wipe_flash(void)
{
	nvs_flash_deinit();
	return nvs_flash_erase();
}

void cfg_request_solo(void)
{
	nvs_handle_t h;

	if (nvs_open(NS, NVS_READWRITE, &h) == ESP_OK) {
		nvs_set_u8(h, "solo", 1);
		nvs_commit(h);
		nvs_close(h);
	}
}

bool cfg_take_solo(void)
{
	nvs_handle_t h;

	if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
		return false;
	}
	bool solo = nvs_erase_key(h, "solo") == ESP_OK; /* не было ключа - не было и запроса */

	nvs_commit(h);
	nvs_close(h);
	return solo;
}

void cfg_request_portal(const char *err)
{
	nvs_handle_t h;

	if (nvs_open(NS, NVS_READWRITE, &h) == ESP_OK) {
		nvs_set_str(h, "portal", err);
		nvs_commit(h);
		nvs_close(h);
	}
}

bool cfg_take_portal_request(char *err, uint32_t err_len)
{
	nvs_handle_t h;

	err[0] = 0;
	if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
		return false;
	}
	bool req = get_str(h, "portal", err, err_len);

	if (req) {
		nvs_erase_key(h, "portal");
		nvs_commit(h);
	}
	nvs_close(h);
	return req;
}
