#include "esp_heap_caps.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "esp_log.h"
#include "sodium.h"
#include "app.h"
#include "ota.h"

static const char *TAG = "ota";
/* the last bite takes the crust and the screen fades to dark (ui_ota: OTA_LAST_BITE_MS + OTA_FADE_MS) */
#define RESTART_AFTER_MS 2200

typedef struct {
	char *url;
	size_t size;
	uint8_t sha[32];
} job_t;

static volatile bool busy = false;

static void fail(job_t *job, const char *why)
{
	ESP_LOGE(TAG, "update failed: %s (internal free %u, largest %u)", why, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
		 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
	app_post(EV_OTA_FAIL, 0, app_strdup(why));
	free(job->url);
	free(job);
	busy = false;
	vTaskDelete(NULL);
}

static void ota_task(void *arg)
{
	job_t *job = arg;
	const esp_partition_t *slot = esp_ota_get_next_update_partition(NULL);
	if (!slot) fail(job, "No update slot");
	if (job->size > slot->size) fail(job, "The image is larger than the slot");

	esp_http_client_config_t cfg = {
		.url = job->url,
		.timeout_ms = 15000,
		.crt_bundle_attach = esp_crt_bundle_attach,
		.buffer_size = 4096,
	};
	esp_http_client_handle_t http = esp_http_client_init(&cfg);
	if (!http) fail(job, "HTTP client failed");
	if (esp_http_client_open(http, 0) != ESP_OK) {
		esp_http_client_cleanup(http);
		fail(job, "Could not reach the server");
	}
	esp_http_client_fetch_headers(http);
	int status = esp_http_client_get_status_code(http);
	if (status != 200) {
		esp_http_client_cleanup(http);
		fail(job, "The server refused the download");
	}

	esp_ota_handle_t ota;
	if (esp_ota_begin(slot, job->size, &ota) != ESP_OK) {
		esp_http_client_cleanup(http);
		fail(job, "Could not erase the update slot");
	}
	crypto_hash_sha256_state hs;
	crypto_hash_sha256_init(&hs);
	char *buf = malloc(4096);
	size_t total = 0;
	int last_pct = -1;
	bool ok = buf != NULL;
	while (ok && total < job->size) {
		int n = esp_http_client_read(http, buf, 4096);
		if (n <= 0) {
			ok = false;
			break;
		}
		if (total + n > job->size) {
			ok = false;
			break;
		}
		crypto_hash_sha256_update(&hs, (const uint8_t *)buf, n);
		if (esp_ota_write(ota, buf, n) != ESP_OK) ok = false;
		total += n;
		int pct = (int)(total * 100 / job->size);
		if (pct != last_pct) {
			last_pct = pct;
			app_post(EV_OTA_PROGRESS, pct, NULL);
		}
	}
	free(buf);
	esp_http_client_cleanup(http);
	uint8_t got[32];
	crypto_hash_sha256_final(&hs, got);
	if (!ok || total != job->size) {
		esp_ota_abort(ota);
		fail(job, "The download was cut short");
	}
	if (sodium_memcmp(got, job->sha, 32) != 0) {
		esp_ota_abort(ota);
		fail(job, "The image hash does not match");
	}
	if (esp_ota_end(ota) != ESP_OK) fail(job, "The image is not valid");

	esp_app_desc_t desc;
	if (esp_ota_get_partition_description(slot, &desc) != ESP_OK || strcmp(desc.project_name, FW_NAME) != 0) {
		fail(job, "The image is not yenapin firmware");
	}
	if (esp_ota_set_boot_partition(slot) != ESP_OK) fail(job, "Could not select the new image");
	ESP_LOGI(TAG, "update written, rebooting");
	app_post(EV_OTA_PROGRESS, 100, NULL);
	vTaskDelay(pdMS_TO_TICKS(RESTART_AFTER_MS));
	esp_restart();
}

void ota_start(const char *url, size_t size, const char *sha256_hex)
{
	if (busy) return;
	if (!url || size == 0) {
		app_post(EV_OTA_FAIL, 0, app_strdup("Nothing to download"));
		return;
	}
	job_t *job = calloc(1, sizeof(job_t));
	if (!job) return;
	size_t bin_len = 0;
	if (!sha256_hex || sodium_hex2bin(job->sha, 32, sha256_hex, strlen(sha256_hex), NULL, &bin_len, NULL) != 0 || bin_len != 32) {
		free(job);
		app_post(EV_OTA_FAIL, 0, app_strdup("Bad image hash"));
		return;
	}
	job->url = app_strdup(url);
	job->size = size;
	busy = true;
	ESP_LOGI(TAG, "update %u bytes; internal free %u, largest %u", (unsigned)size, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
		 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
	/* The stack stays in internal RAM: writing flash turns the PSRAM cache off. */
	if (xTaskCreate(ota_task, "ota", 8192, job, 4, NULL) != pdPASS) {
		ESP_LOGE(TAG, "no memory for the update task");
		free(job->url);
		free(job);
		busy = false;
		app_post(EV_OTA_FAIL, 0, app_strdup("Not enough memory"));
	}
}

bool ota_running(void) { return busy; }

bool ota_pending(void)
{
	esp_ota_img_states_t st;
	return esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
}

void ota_confirm(void)
{
	const esp_partition_t *running = esp_ota_get_running_partition();
	esp_ota_img_states_t st;
	if (esp_ota_get_state_partition(running, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
		esp_ota_mark_app_valid_cancel_rollback();
		ESP_LOGI(TAG, "new image confirmed");
	}
}
