#include <string.h>
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"
#include "store.h"

static const char *TAG = "store";
static const char *NS = "yenapin";

void store_init(void)
{
	esp_err_t err = nvs_flash_init();
	if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
		ESP_ERROR_CHECK(nvs_flash_erase());
		err = nvs_flash_init();
	}
	ESP_ERROR_CHECK(err);
}

static bool open_ns(nvs_open_mode_t mode, nvs_handle_t *h)
{
	esp_err_t err = nvs_open(NS, mode, h);
	if (err != ESP_OK && mode == NVS_READWRITE) ESP_LOGE(TAG, "nvs_open: %s", esp_err_to_name(err));
	return err == ESP_OK;
}

bool store_get_str(const char *key, char *buf, size_t len)
{
	nvs_handle_t h;
	if (!open_ns(NVS_READONLY, &h)) return false;
	size_t n = len;
	esp_err_t err = nvs_get_str(h, key, buf, &n);
	nvs_close(h);
	return err == ESP_OK;
}

void store_set_str(const char *key, const char *value)
{
	nvs_handle_t h;
	if (!open_ns(NVS_READWRITE, &h)) return;
	nvs_set_str(h, key, value);
	nvs_commit(h);
	nvs_close(h);
}

bool store_get_blob(const char *key, void *buf, size_t len)
{
	nvs_handle_t h;
	if (!open_ns(NVS_READONLY, &h)) return false;
	size_t n = len;
	esp_err_t err = nvs_get_blob(h, key, buf, &n);
	nvs_close(h);
	return err == ESP_OK && n == len;
}

void store_set_blob(const char *key, const void *buf, size_t len)
{
	nvs_handle_t h;
	if (!open_ns(NVS_READWRITE, &h)) return;
	nvs_set_blob(h, key, buf, len);
	nvs_commit(h);
	nvs_close(h);
}

void store_erase(const char *key)
{
	nvs_handle_t h;
	if (!open_ns(NVS_READWRITE, &h)) return;
	nvs_erase_key(h, key);
	nvs_commit(h);
	nvs_close(h);
}

int32_t store_get_i32(const char *key, int32_t def)
{
	nvs_handle_t h;
	if (!open_ns(NVS_READONLY, &h)) return def;
	int32_t v = def;
	if (nvs_get_i32(h, key, &v) != ESP_OK) v = def;
	nvs_close(h);
	return v;
}

void store_set_i32(const char *key, int32_t value)
{
	nvs_handle_t h;
	if (!open_ns(NVS_READWRITE, &h)) return;
	nvs_set_i32(h, key, value);
	nvs_commit(h);
	nvs_close(h);
}

static int load_nets(store_net_t *nets)
{
	nvs_handle_t h;
	if (!open_ns(NVS_READONLY, &h)) return 0;
	size_t n = sizeof(store_net_t) * STORE_MAX_NETS;
	esp_err_t err = nvs_get_blob(h, "nets", nets, &n);
	nvs_close(h);
	if (err != ESP_OK || n % sizeof(store_net_t) != 0) return 0;
	return (int)(n / sizeof(store_net_t));
}

static void save_nets(const store_net_t *nets, int count)
{
	if (count == 0) {
		store_erase("nets");
		return;
	}
	store_set_blob("nets", nets, sizeof(store_net_t) * count);
}

int store_nets(store_net_t *out, int max)
{
	/* off the stack: the system's event task, which asks at a scan's end, has little of it */
	store_net_t *nets = malloc(sizeof(store_net_t) * STORE_MAX_NETS);
	if (!nets) return 0;
	int count = load_nets(nets);
	if (count > max) count = max;
	memcpy(out, nets, sizeof(store_net_t) * count);
	free(nets);
	return count;
}

void store_net_save(const char *ssid, const char *pass)
{
	store_net_t *nets = calloc(2 * STORE_MAX_NETS, sizeof(store_net_t)), *next = nets + STORE_MAX_NETS;
	if (!nets) return;
	int count = load_nets(nets);
	strlcpy(next[0].ssid, ssid, sizeof(next[0].ssid));
	strlcpy(next[0].pass, pass ? pass : "", sizeof(next[0].pass));
	int n = 1;
	for (int i = 0; i < count && n < STORE_MAX_NETS; i++) {
		if (strcmp(nets[i].ssid, ssid) != 0) next[n++] = nets[i];
	}
	save_nets(next, n);
	free(nets);
}

void store_net_forget(const char *ssid)
{
	store_net_t nets[STORE_MAX_NETS];
	int count = load_nets(nets);
	int n = 0;
	for (int i = 0; i < count; i++) {
		if (strcmp(nets[i].ssid, ssid) != 0) nets[n++] = nets[i];
	}
	save_nets(nets, n);
}
