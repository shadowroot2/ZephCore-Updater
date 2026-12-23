#include "cfg.h"

#include <string.h>

#include "nvs.h"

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
	if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
		return false;
	}
	bool ok = get_str(h, "ssid", s_cfg.ssid, sizeof(s_cfg.ssid)) &&
		  get_str(h, "token", s_cfg.token, sizeof(s_cfg.token)) &&
		  nvs_get_i64(h, "admin", &s_cfg.admin) == ESP_OK;

	get_str(h, "pass", s_cfg.pass, sizeof(s_cfg.pass));
	nvs_get_u8(h, "verified", &v);
	s_cfg.verified = v;
	nvs_close(h);
	return ok && s_cfg.ssid[0] && s_cfg.token[0] && s_cfg.admin > 0;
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
	    (err = nvs_set_u8(h, "verified", 0)) == ESP_OK) {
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
