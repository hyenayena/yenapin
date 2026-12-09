#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "store.h"
#include "plog.h"

static const char *TAG = "plog";

/* Past ota_1 (which ends at 0x1020000): not in partitions.csv, because an OTA update never rewrites the partition
 * table, so a pin flashed before the log existed gets the region too. */
#define REGION_OFFSET 0x1100000
#define REGION_SIZE 0x100000
#define SECTOR 4096
#define SECTORS (REGION_SIZE / SECTOR)
#define MAGIC 0x31474C50 /* "PLG1" */
#define TEXT_MAX 3056
#define FLUSH_AT (TEXT_MAX * 3 / 4)

typedef struct {
	uint32_t magic;
	uint32_t seq;
	uint32_t boot;
	uint16_t len;
	uint16_t lines;
} hdr_t;

/* The lines not in flash yet. RTC memory outlives a crash, a watchdog and a software reset, so the last lines before
 * one reach flash on the next start. */
typedef struct {
	uint32_t magic;
	uint32_t boot;
	uint16_t len;
	uint16_t lines;
	uint32_t dropped;
	char text[TEXT_MAX];
} mem_t;

RTC_NOINIT_ATTR static mem_t mem;
static portMUX_TYPE mem_lock = portMUX_INITIALIZER_UNLOCKED;
static const esp_partition_t *part;
static SemaphoreHandle_t mu;
static TaskHandle_t writer;
static vprintf_like_t prev_vprintf;
static uint8_t *image;
static uint32_t boot;
static uint32_t head; /* the newest part in flash, 0: none */
static uint32_t sent; /* the newest part yena has taken */
static int unsent;    /* lines in flash yena has not taken */

static uint32_t oldest(void) { return head >= SECTORS ? head - SECTORS + 1 : 1; }

static bool read_hdr(uint32_t seq, hdr_t *h)
{
	if (esp_partition_read(part, (seq % SECTORS) * SECTOR, h, sizeof(*h)) != ESP_OK) return false;
	return h->magic == MAGIC && h->seq == seq && h->len <= TEXT_MAX;
}

/* In place: drops the colour codes and carriage returns. */
static size_t clean(char *s, size_t n)
{
	size_t o = 0;
	for (size_t i = 0; i < n; i++) {
		if (s[i] == '\033') {
			while (i < n && s[i] != 'm') i++;
			continue;
		}
		if (s[i] != '\r') s[o++] = s[i];
	}
	return o;
}

static int hook(const char *fmt, va_list args)
{
	va_list copy;
	va_copy(copy, args);
	int r = prev_vprintf(fmt, args);
	if (!xPortInIsrContext()) {
		/* Small: this runs on the stack of whatever task logs. */
		char line[160];
		int n = vsnprintf(line, sizeof(line), fmt, copy);
		if (n > 0) {
			/* A cut line keeps its newline, or the next one would join it. */
			if (n >= (int)sizeof(line)) line[sizeof(line) - 2] = '\n';
			size_t len = clean(line, n < (int)sizeof(line) ? (size_t)n : sizeof(line) - 1);
			uint16_t nl = 0;
			for (size_t i = 0; i < len; i++) nl += line[i] == '\n';
			bool full;
			taskENTER_CRITICAL(&mem_lock);
			if (mem.len + len <= TEXT_MAX) {
				memcpy(mem.text + mem.len, line, len);
				mem.len += len;
				mem.lines += nl;
			} else {
				mem.dropped += len;
			}
			full = mem.len >= FLUSH_AT;
			taskEXIT_CRITICAL(&mem_lock);
			if (full && writer) xTaskNotifyGive(writer);
		}
	}
	va_end(copy);
	return r;
}

/* Under mu. */
static void write_part(const char *text, uint16_t len, uint16_t lines, uint32_t part_boot)
{
	uint32_t seq = head + 1;
	hdr_t old;
	if (seq > SECTORS && seq - SECTORS > sent && read_hdr(seq - SECTORS, &old)) unsent -= old.lines;
	size_t off = (seq % SECTORS) * SECTOR;
	hdr_t h = {.magic = MAGIC, .seq = seq, .boot = part_boot, .len = len, .lines = lines};
	/* The header goes last: a part cut short by a reset has none and is skipped. */
	if (esp_partition_erase_range(part, off, SECTOR) != ESP_OK
			|| esp_partition_write(part, off + sizeof(h), text, len) != ESP_OK
			|| esp_partition_write(part, off, &h, sizeof(h)) != ESP_OK) {
		ESP_LOGW(TAG, "part %lu not written", (unsigned long)seq);
		return;
	}
	head = seq;
	unsent += lines;
}

void plog_flush(void)
{
	if (!part) return;
	xSemaphoreTake(mu, portMAX_DELAY);
	uint16_t len, lines;
	uint32_t dropped, part_boot;
	taskENTER_CRITICAL(&mem_lock);
	len = mem.len;
	lines = mem.lines;
	dropped = mem.dropped;
	part_boot = mem.boot;
	memcpy(image, mem.text, len);
	mem.len = 0;
	mem.lines = 0;
	mem.dropped = 0;
	mem.boot = boot;
	taskEXIT_CRITICAL(&mem_lock);
	if (dropped) {
		int n = snprintf((char *)image + len, TEXT_MAX + 1 - len, "W plog: %lu bytes dropped\n", (unsigned long)dropped);
		if (n > 0 && len + n <= TEXT_MAX) {
			len += n;
			lines++;
		}
	}
	if (len) write_part((const char *)image, len, lines, part_boot);
	xSemaphoreGive(mu);
}

static void writer_task(void *arg)
{
	for (;;) {
		ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
		plog_flush();
	}
}

static void scan(void)
{
	hdr_t h;
	head = 0;
	for (uint32_t i = 0; i < SECTORS; i++)
		if (esp_partition_read(part, i * SECTOR, &h, sizeof(h)) == ESP_OK && h.magic == MAGIC && h.seq % SECTORS == i
				&& h.len <= TEXT_MAX && h.seq > head)
			head = h.seq;
	sent = (uint32_t)store_get_i32("plogsent", 0);
	if (sent > head) sent = head;
	unsent = 0;
	for (uint32_t s = head; s >= oldest() && s > sent; s--)
		if (read_hdr(s, &h)) unsent += h.lines;
}

void plog_init(void)
{
	boot = (uint32_t)store_get_i32("plogboot", 0) + 1;
	store_set_i32("plogboot", (int32_t)boot);
	esp_reset_reason_t why = esp_reset_reason();
	if (mem.magic != MAGIC || mem.len > TEXT_MAX || why == ESP_RST_POWERON || why == ESP_RST_BROWNOUT
			|| why == ESP_RST_UNKNOWN) {
		mem.magic = MAGIC;
		mem.len = 0;
		mem.lines = 0;
		mem.dropped = 0;
		mem.boot = boot;
	}
	mu = xSemaphoreCreateMutex();
	image = heap_caps_malloc(TEXT_MAX + 1, MALLOC_CAP_SPIRAM);
	uint32_t chip = 0;
	esp_flash_get_size(NULL, &chip);
	esp_err_t err = ESP_ERR_INVALID_SIZE;
	if (image && chip >= REGION_OFFSET + REGION_SIZE)
		err = esp_partition_register_external(esp_flash_default_chip, REGION_OFFSET, REGION_SIZE, "plog", ESP_PARTITION_TYPE_DATA,
				(esp_partition_subtype_t)0x40, &part);
	if (err != ESP_OK) {
		part = NULL;
		ESP_LOGW(TAG, "no log region: %s", esp_err_to_name(err));
		return;
	}
	scan();
	/* Lines kept from before a crash belong to that start: they go out under its number. */
	plog_flush();
	xTaskCreate(writer_task, "plog", 4096, NULL, 2, &writer);
	prev_vprintf = esp_log_set_vprintf(hook);
	ESP_LOGI(TAG, "start %lu, parts %lu..%lu, %d lines not taken", (unsigned long)boot, (unsigned long)oldest(),
			(unsigned long)head, unsent);
}

int plog_count(void)
{
	if (!part) return 0;
	xSemaphoreTake(mu, portMAX_DELAY);
	int n = unsent + mem.lines;
	xSemaphoreGive(mu);
	return n;
}

bool plog_full(void)
{
	if (!part) return false;
	xSemaphoreTake(mu, portMAX_DELAY);
	uint32_t from = sent + 1 > oldest() ? sent + 1 : oldest();
	bool full = head >= from && head - from + 1 >= SECTORS * 3 / 4;
	xSemaphoreGive(mu);
	return full;
}

uint32_t plog_cut(void)
{
	plog_flush();
	return head;
}

cJSON *plog_part(uint32_t upto)
{
	if (!part) return NULL;
	cJSON *j = NULL;
	xSemaphoreTake(mu, portMAX_DELAY);
	if (upto > head) upto = head;
	uint32_t first = sent + 1 > oldest() ? sent + 1 : oldest();
	hdr_t h;
	for (; first <= upto; first++) {
		if (!read_hdr(first, &h)) continue;
		char *text = heap_caps_malloc(h.len + 1, MALLOC_CAP_SPIRAM);
		if (!text) break;
		if (esp_partition_read(part, (first % SECTORS) * SECTOR + sizeof(h), text, h.len) != ESP_OK) {
			free(text);
			break;
		}
		text[h.len] = 0;
		int left = 0;
		hdr_t o;
		for (uint32_t s = first + 1; s <= upto; s++)
			if (read_hdr(s, &o)) left += o.lines;
		j = cJSON_CreateObject();
		cJSON_AddStringToObject(j, "t", "logs");
		cJSON_AddNumberToObject(j, "id", first);
		cJSON_AddNumberToObject(j, "boot", h.boot);
		cJSON_AddNumberToObject(j, "n", h.lines);
		cJSON_AddStringToObject(j, "x", text);
		cJSON_AddNumberToObject(j, "left", left);
		free(text);
		break;
	}
	xSemaphoreGive(mu);
	return j;
}

void plog_ack(uint32_t id)
{
	if (!part) return;
	xSemaphoreTake(mu, portMAX_DELAY);
	if (id > sent && id <= head) {
		hdr_t h;
		for (uint32_t s = sent + 1 > oldest() ? sent + 1 : oldest(); s <= id; s++)
			if (read_hdr(s, &h)) unsent -= h.lines;
		if (unsent < 0) unsent = 0;
		sent = id;
		store_set_i32("plogsent", (int32_t)sent);
	}
	xSemaphoreGive(mu);
}
