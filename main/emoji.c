#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "emoji.h"

/* emoji.bin (tools/emoji.py): "YEMJ", u16 count, u16 size, count u32 code points (ascending), then count images
 * of size*size RGB565 followed by size*size alpha (LVGL RGB565A8). */
extern const uint8_t emoji_bin_start[] asm("_binary_emoji_bin_start");
extern const uint8_t emoji_bin_end[] asm("_binary_emoji_bin_end");

static const char *TAG = "emoji";
static uint16_t count, side;
static const uint32_t *codes;
static const uint8_t *pixels;
static lv_image_dsc_t *dscs;
static bool loaded, usable;

static bool load(void)
{
	if (loaded) return usable;
	loaded = true;
	size_t len = emoji_bin_end - emoji_bin_start;
	if (len < 8 || memcmp(emoji_bin_start, "YEMJ", 4) != 0) return false;
	memcpy(&count, emoji_bin_start + 4, 2);
	memcpy(&side, emoji_bin_start + 6, 2);
	size_t img = (size_t)side * side * 3;
	if (count == 0 || side == 0 || len < 8 + (size_t)count * 4 + (size_t)count * img) return false;
	codes = (const uint32_t *)(emoji_bin_start + 8);
	pixels = emoji_bin_start + 8 + (size_t)count * 4;
	dscs = heap_caps_calloc(count, sizeof(lv_image_dsc_t), MALLOC_CAP_SPIRAM);
	if (!dscs) return false;
	for (uint16_t i = 0; i < count; i++) {
		lv_image_dsc_t *d = &dscs[i];
		d->header.magic = LV_IMAGE_HEADER_MAGIC;
		d->header.cf = LV_COLOR_FORMAT_RGB565A8;
		d->header.w = side;
		d->header.h = side;
		d->header.stride = side * 2;
		d->data_size = img;
		d->data = pixels + (size_t)i * img;
	}
	usable = true;
	ESP_LOGI(TAG, "%u emoji, %upx", count, side);
	return true;
}

static const lv_image_dsc_t *find(uint32_t cp)
{
	int lo = 0, hi = (int)count - 1;
	while (lo <= hi) {
		int mid = (lo + hi) / 2;
		uint32_t c = codes[mid];
		if (c == cp) return &dscs[mid];
		if (c < cp) lo = mid + 1;
		else hi = mid - 1;
	}
	return NULL;
}

static const void *glyph(const lv_font_t *font, uint32_t unicode, uint32_t next, int32_t *offset_y, void *user_data)
{
	(void)font;
	(void)next;
	if (unicode < 0xA0 || !load()) return NULL;
	const lv_image_dsc_t *d = find(unicode);
	if (d) *offset_y = (int32_t)(intptr_t)user_data;
	return d;
}

lv_font_t *emoji_font(int size, const lv_font_t *fallback)
{
	if (!load()) return NULL;
	/* The image sits on the baseline; lift or lower it so its middle meets the middle of capitals (~0.36 em). */
	int32_t offset = (size * 36 + 50) / 100 - side / 2;
	lv_font_t *f = lv_imgfont_create(side, glyph, (void *)(intptr_t)offset);
	if (f) f->fallback = fallback;
	return f;
}
