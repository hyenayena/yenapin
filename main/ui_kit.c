/* What every screen is built of: the fonts, the display lock, labels, buttons, lists. */
#include "lvgl.h"
#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "emoji.h"
#include "ui_int.h"
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

extern const uint8_t font_regular_start[] asm("_binary_Inter_Regular_ttf_start");
extern const uint8_t font_regular_end[] asm("_binary_Inter_Regular_ttf_end");
extern const uint8_t font_semibold_start[] asm("_binary_Inter_SemiBold_ttf_start");
extern const uint8_t font_semibold_end[] asm("_binary_Inter_SemiBold_ttf_end");

lv_font_t *u_f_small, *u_f_body, *u_f_title, *u_f_big, *u_f_key;
lv_style_t u_st_anim;

/* The display lock, fairly. LVGL's task holds it through every pass of its timers and lets it go for a moment in
 * between: while something moved on every frame (the update box shaking) the app's task, waiting on the other core,
 * did not get in for 16 s (yena's answer reached the box after it had given up). A task waiting from the other core
 * counts itself here, and LVGL's task, between its timers (u_lock_yield), lets it have the lock first. */
static volatile int lock_waiters;

void u_lock(void)
{
#ifdef ESP_PLATFORM
	if (xPortGetCoreID() != CORE_UI) {
		__atomic_add_fetch(&lock_waiters, 1, __ATOMIC_SEQ_CST);
		bsp_display_lock(UINT32_MAX);
		__atomic_sub_fetch(&lock_waiters, 1, __ATOMIC_SEQ_CST);
		return;
	}
#endif
	bsp_display_lock(UINT32_MAX);
}
void u_unlock(void) { bsp_display_unlock(); }

/* An LVGL timer, so between the others: nothing of LVGL is half done here. */
void u_lock_yield(lv_timer_t *t)
{
	(void)t;
#ifdef ESP_PLATFORM
	if (!__atomic_load_n(&lock_waiters, __ATOMIC_SEQ_CST)) return;
	bsp_display_unlock();
	/* until they have it (then this waits on the lock for them to finish), 50 ms at most */
	for (int i = 0; i < 50 && __atomic_load_n(&lock_waiters, __ATOMIC_SEQ_CST); i++) vTaskDelay(1);
	bsp_display_lock(UINT32_MAX);
#endif
}

/* ---------- helpers ---------- */

lv_font_t *u_ttf(bool semibold, int size, const lv_font_t *fallback)
{
	const uint8_t *s = semibold ? font_semibold_start : font_regular_start;
	const uint8_t *e = semibold ? font_semibold_end : font_regular_end;
	/* No kerning: tiny_ttf looks up the pair of every glyph on every draw, which made each frame of a scrolling chat
	 * cost about a third more. The default glyph cache (256). */
	lv_font_t *f = lv_tiny_ttf_create_data_ex(s, e - s, size, LV_FONT_KERNING_NONE, 256);
	if (!f) return NULL;
	lv_font_t *emoji = emoji_font(size, fallback);
	f->fallback = emoji ? emoji : fallback;
	return f;
}

lv_obj_t *u_new_screen(void)
{
	lv_obj_t *s = lv_obj_create(NULL);
	lv_obj_set_style_bg_color(s, lv_color_hex(C_BG), 0);
	lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
	lv_obj_set_style_text_color(s, lv_color_hex(C_TEXT), 0);
	lv_obj_set_style_text_font(s, u_f_body, 0);
	lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
	return s;
}

lv_obj_t *u_label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color, int width)
{
	lv_obj_t *l = lv_label_create(parent);
	lv_label_set_text(l, text ? text : "");
	if (font) lv_obj_set_style_text_font(l, font, 0);
	lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
	if (width > 0) {
		lv_obj_set_width(l, width);
		lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
		lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	}
	return l;
}

static void menu_cb(lv_event_t *e)
{
	app_post(EV_UI_MENU, (int)(intptr_t)lv_event_get_user_data(e), NULL);
}

lv_obj_t *u_button(lv_obj_t *parent, const char *text, int w, int h, uint32_t bg, uint32_t fg)
{
	lv_obj_t *b = lv_button_create(parent);
	lv_obj_set_size(b, w, h);
	lv_obj_set_style_radius(b, h / 2, 0);
	lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
	lv_obj_set_style_bg_color(b, lv_color_hex(C_ACCENT), LV_STATE_PRESSED);
	lv_obj_set_style_shadow_width(b, 0, 0);
	lv_obj_add_style(b, &u_st_anim, 0);
	lv_obj_set_style_transform_width(b, -4, LV_STATE_PRESSED);
	lv_obj_set_style_transform_height(b, -3, LV_STATE_PRESSED);
	lv_obj_t *l = lv_label_create(b);
	lv_label_set_text(l, text);
	lv_obj_set_style_text_color(l, lv_color_hex(fg), 0);
	lv_obj_center(l);
	return b;
}

lv_obj_t *u_menu_button(lv_obj_t *parent, const char *text, menu_item_t item, int w, uint32_t bg, uint32_t fg)
{
	lv_obj_t *b = u_button(parent, text, w, 60, bg, fg);
	lv_obj_add_event_cb(b, menu_cb, LV_EVENT_CLICKED, (void *)(intptr_t)item);
	return b;
}

/* A vertical list below the eyes; it scrolls under nothing, so the eyes always stay clear. */
lv_obj_t *u_round_list(lv_obj_t *parent)
{
	lv_obj_t *c = lv_obj_create(parent);
	lv_obj_remove_style_all(c);
	lv_obj_set_size(c, SCR, SCR - TOP);
	lv_obj_align(c, LV_ALIGN_TOP_MID, 0, TOP);
	lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_top(c, 6, 0);
	lv_obj_set_style_pad_bottom(c, 120, 0);
	lv_obj_set_style_pad_row(c, 12, 0);
	lv_obj_set_scrollbar_mode(c, LV_SCROLLBAR_MODE_OFF);
	lv_obj_set_scroll_dir(c, LV_DIR_VER);
	return c;
}

/* Three shapes to build parts in, shared by everything that makes or changes a prop (all in LVGL's task; a part
 * keeps its own copy): in PSRAM, not in the internal RAM the panel's transfers and Wi-Fi need. */
prop_poly_t *u_shapes3(void)
{
	static prop_poly_t *s;
	if (!s) s = heap_caps_calloc(3, sizeof(prop_poly_t), MALLOC_CAP_SPIRAM);
	return s;
}
