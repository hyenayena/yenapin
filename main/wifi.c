#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "app.h"
#include "store.h"
#include "wifi.h"

static const char *TAG = "wifi";

typedef enum { MODE_IDLE, MODE_SCAN_ONLY, MODE_AUTO_SCAN, MODE_JOIN } mode_t_;

static mode_t_ mode = MODE_IDLE;
static bool up = false, ever_up = false, save_pending = false, user_join = false;
static char cur_ssid[33], cur_pass[65];
static int retry_delay_ms = 1000;
static esp_timer_handle_t retry_timer;

static void start_join(const char *ssid, const char *pass)
{
	wifi_config_t cfg = {0};
	strlcpy((char *)cfg.sta.ssid, ssid, sizeof(cfg.sta.ssid));
	strlcpy((char *)cfg.sta.password, pass ? pass : "", sizeof(cfg.sta.password));
	cfg.sta.threshold.authmode = (pass && pass[0]) ? WIFI_AUTH_WEP : WIFI_AUTH_OPEN;
	cfg.sta.pmf_cfg.capable = true;
	strlcpy(cur_ssid, ssid, sizeof(cur_ssid));
	strlcpy(cur_pass, pass ? pass : "", sizeof(cur_pass));
	mode = MODE_JOIN;
	esp_wifi_disconnect();
	esp_wifi_set_config(WIFI_IF_STA, &cfg);
	esp_wifi_connect();
	ESP_LOGI(TAG, "joining");
}

static void schedule_retry(void)
{
	esp_timer_stop(retry_timer);
	esp_timer_start_once(retry_timer, (uint64_t)retry_delay_ms * 1000);
	if (retry_delay_ms < 30000) retry_delay_ms *= 2;
}

static void retry_cb(void *arg)
{
	if (up) return;
	if (ever_up && cur_ssid[0]) {
		start_join(cur_ssid, cur_pass);
		return;
	}
	wifi_auto();
}

static void start_scan(mode_t_ m)
{
	mode = m;
	esp_wifi_disconnect();
	wifi_scan_config_t sc = {.show_hidden = false};
	esp_err_t err = esp_wifi_scan_start(&sc, false);
	if (err != ESP_OK) {
		ESP_LOGW(TAG, "scan start: %s", esp_err_to_name(err));
		if (m == MODE_AUTO_SCAN) schedule_retry();
	}
}

static int cmp_rssi(const void *a, const void *b)
{
	return ((const wifi_ap_t *)b)->rssi - ((const wifi_ap_t *)a)->rssi;
}

static void on_scan_done(void)
{
	uint16_t n = WIFI_SCAN_MAX;
	wifi_ap_record_t *recs = calloc(WIFI_SCAN_MAX, sizeof(wifi_ap_record_t));
	wifi_scan_t *res = calloc(1, sizeof(wifi_scan_t));
	if (!recs || !res) {
		free(recs);
		free(res);
		return;
	}
	esp_wifi_scan_get_ap_records(&n, recs);
	/* this runs on the system's event task: its stack is too small for these (it overflowed, and the pin restarted) */
	store_net_t *saved = malloc(sizeof(store_net_t) * STORE_MAX_NETS);
	if (!saved) {
		free(recs);
		free(res);
		return;
	}
	int saved_n = store_nets(saved, STORE_MAX_NETS);
	for (int i = 0; i < n; i++) {
		if (!recs[i].ssid[0]) continue;
		bool dup = false;
		for (int j = 0; j < res->count; j++) {
			if (strcmp(res->aps[j].ssid, (char *)recs[i].ssid) == 0) dup = true;
		}
		if (dup) continue;
		wifi_ap_t *ap = &res->aps[res->count++];
		strlcpy(ap->ssid, (char *)recs[i].ssid, sizeof(ap->ssid));
		ap->rssi = recs[i].rssi;
		ap->secure = recs[i].authmode != WIFI_AUTH_OPEN;
		for (int k = 0; k < saved_n; k++) {
			if (strcmp(saved[k].ssid, ap->ssid) == 0) ap->saved = true;
		}
	}
	free(recs);
	qsort(res->aps, res->count, sizeof(wifi_ap_t), cmp_rssi);

	if (mode == MODE_AUTO_SCAN) {
		for (int i = 0; i < res->count; i++) {
			if (!res->aps[i].saved) continue;
			for (int k = 0; k < saved_n; k++) {
				if (strcmp(saved[k].ssid, res->aps[i].ssid) == 0) {
					save_pending = false;
					user_join = false;
					start_join(saved[k].ssid, saved[k].pass);
					free(res);
					free(saved);
					return;
				}
			}
		}
		mode = MODE_IDLE;
		schedule_retry();
	} else if (mode == MODE_SCAN_ONLY) {
		mode = MODE_IDLE;
	}
	free(saved);
	app_post(EV_WIFI_SCAN, 0, res);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
	if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
		on_scan_done();
	} else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
		wifi_event_sta_disconnected_t *d = data;
		bool was_up = up;
		up = false;
		if (mode != MODE_JOIN) return;
		ESP_LOGW(TAG, "disconnected, reason %d, %d dBm", d->reason, d->rssi);
		if (was_up) {
			app_post(EV_WIFI_DOWN, d->reason, NULL);
			retry_delay_ms = 1000;
			schedule_retry();
		} else if (user_join) {
			user_join = false;
			mode = MODE_IDLE;
			app_post(EV_WIFI_FAIL, d->reason, NULL);
		} else {
			app_post(EV_WIFI_DOWN, d->reason, NULL);
			schedule_retry();
		}
	} else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
		up = true;
		ever_up = true;
		user_join = false;
		retry_delay_ms = 1000;
		if (save_pending) {
			store_net_save(cur_ssid, cur_pass);
			save_pending = false;
		}
		ESP_LOGI(TAG, "got ip");
		app_post(EV_WIFI_UP, 0, NULL);
	}
}

void wifi_init(void)
{
	ESP_ERROR_CHECK(esp_netif_init());
	esp_netif_create_default_wifi_sta();
	wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
	ESP_ERROR_CHECK(esp_wifi_init(&cfg));
	ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
	ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));
	ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
	ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
	ESP_ERROR_CHECK(esp_wifi_start());
	esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
	const esp_timer_create_args_t t = {.callback = retry_cb, .name = "wifi_retry"};
	esp_timer_create(&t, &retry_timer);
}

void wifi_scan(void)
{
	if (mode == MODE_JOIN && up) {
		wifi_scan_config_t sc = {.show_hidden = false};
		esp_wifi_scan_start(&sc, false);
		return;
	}
	esp_timer_stop(retry_timer);
	start_scan(MODE_SCAN_ONLY);
}

void wifi_connect(const char *ssid, const char *pass, bool save)
{
	esp_timer_stop(retry_timer);
	up = false;
	ever_up = false;
	save_pending = save;
	user_join = true;
	retry_delay_ms = 1000;
	start_join(ssid, pass);
}

void wifi_auto(void)
{
	start_scan(MODE_AUTO_SCAN);
}

bool wifi_is_up(void) { return up; }
const char *wifi_ssid(void) { return cur_ssid; }
