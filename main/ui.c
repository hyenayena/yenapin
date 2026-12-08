#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "esp_log.h"
#include "app.h"
#include "ui.h"
#include "emoji.h"
#include "eyes.h"
#include "power.h"

#define SCR 466
#define CX (SCR / 2)

#define C_BG 0x000000
#define C_TEXT 0xF2F2F2
#define C_DIM 0x8A8A8A
#define C_FAINT 0x1C1C1C
#define C_ACCENT 0xFFB020
#define C_USER 0x3A2A08
#define C_OK 0x2FBF71
#define C_BAD 0xE5484D

extern const uint8_t font_regular_start[] asm("_binary_Inter_Regular_ttf_start");
extern const uint8_t font_regular_end[] asm("_binary_Inter_Regular_ttf_end");
extern const uint8_t font_semibold_start[] asm("_binary_Inter_SemiBold_ttf_start");
extern const uint8_t font_semibold_end[] asm("_binary_Inter_SemiBold_ttf_end");

static lv_font_t *f_small, *f_body, *f_title, *f_big, *f_key;
static battery_t bat;
static int bright = 80;
static bool dimmed = false; /* the screen is dark */
static bool leaving = false; /* the character is on its way out; the screen goes dark when it is gone */
static bool lit = false; /* the first frame is on the panel: until then it stays dark (no flash of what it held) */

static lv_obj_t *chat_scr, *chat_list, *chat_live, *chat_act, *chat_title, *chat_dot, *chat_ring, *chat_stop;
static lv_obj_t *ota_arc, *ota_label;
static lv_obj_t *kb_scr;
static eyes_layout_t screen_eyes = EYES_TOP;
static lv_style_t st_anim;

static lv_obj_t *home_obj; /* the home: big eyes over everything, until the button */
static bool home;
static eyes_layout_t want_layout(void);
static bool waiting(void);

/* Content of a screen starts below the eyes. */
#define TOP (EYES_TOP_BOTTOM + 4)

static void lock(void) { bsp_display_lock(UINT32_MAX); }
static void unlock(void) { bsp_display_unlock(); }

/* ---------- helpers ---------- */

static lv_font_t *ttf(bool semibold, int size, const lv_font_t *fallback)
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

static lv_obj_t *new_screen(void)
{
	lv_obj_t *s = lv_obj_create(NULL);
	lv_obj_set_style_bg_color(s, lv_color_hex(C_BG), 0);
	lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
	lv_obj_set_style_text_color(s, lv_color_hex(C_TEXT), 0);
	lv_obj_set_style_text_font(s, f_body, 0);
	lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
	return s;
}

/* Shows a screen at once: no fade (a screen fading in shows what is under it). */
static void load(lv_obj_t *scr, eyes_layout_t eyes)
{
	screen_eyes = eyes;
	eyes_layout(want_layout());
	lv_obj_t *old = lv_screen_active();
	lv_anim_delete(scr, NULL);
	lv_obj_set_style_translate_x(scr, 0, 0);
	lv_obj_set_style_opa(scr, LV_OPA_COVER, 0);
	if (old == scr) return;
	lv_screen_load(scr);
	if (old && old != chat_scr) lv_obj_delete_async(old);
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color, int width)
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

static lv_obj_t *button(lv_obj_t *parent, const char *text, int w, int h, uint32_t bg, uint32_t fg)
{
	lv_obj_t *b = lv_button_create(parent);
	lv_obj_set_size(b, w, h);
	lv_obj_set_style_radius(b, h / 2, 0);
	lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
	lv_obj_set_style_bg_color(b, lv_color_hex(C_ACCENT), LV_STATE_PRESSED);
	lv_obj_set_style_shadow_width(b, 0, 0);
	lv_obj_add_style(b, &st_anim, 0);
	lv_obj_set_style_transform_width(b, -4, LV_STATE_PRESSED);
	lv_obj_set_style_transform_height(b, -3, LV_STATE_PRESSED);
	lv_obj_t *l = lv_label_create(b);
	lv_label_set_text(l, text);
	lv_obj_set_style_text_color(l, lv_color_hex(fg), 0);
	lv_obj_center(l);
	return b;
}

static lv_obj_t *menu_button(lv_obj_t *parent, const char *text, menu_item_t item, int w, uint32_t bg, uint32_t fg)
{
	lv_obj_t *b = button(parent, text, w, 60, bg, fg);
	lv_obj_add_event_cb(b, menu_cb, LV_EVENT_CLICKED, (void *)(intptr_t)item);
	return b;
}

/* A vertical list below the eyes; it scrolls under nothing, so the eyes always stay clear. */
static lv_obj_t *round_list(lv_obj_t *parent)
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

/* ---------- backlight ---------- */

/* Brightness is a panel command on the display's SPI bus, which LVGL's task uses for every frame: call this only with
 * the display lock held (two tasks on the panel at once wait for each other forever). */
static void apply_brightness(void) { bsp_display_brightness_set(dimmed || !lit ? 0 : bright); }

/* ---------- the home: only the eyes ---------- */

static void set_home(bool on)
{
	home = on;
	if (home_obj) {
		if (on) lv_obj_remove_flag(home_obj, LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(home_obj, LV_OBJ_FLAG_HIDDEN);
	}
	eyes_layout(want_layout());
}

void ui_home(bool on)
{
	lock();
	set_home(on);
	unlock();
}

bool ui_home_active(void) { return home; }

#define HOME_AFTER_MS 60000
static uint32_t dark_after_ms = SCREEN_OFF_DEFAULT * 1000;

/* The screen lights up and the character comes back (also when it was only on its way out). */
static void wake(void)
{
	bool was_dark = dimmed;
	dimmed = false;
	leaving = false;
	eyes_pause(false);
	if (was_dark) apply_brightness();
	eyes_arrive();
}

static void idle_timer_cb(lv_timer_t *t)
{
	uint32_t idle = lv_display_get_inactive_time(NULL);
	/* Untouched for a minute: back to the eyes, unless something waits for an answer or text is being typed. */
	if (!home && idle > HOME_AFTER_MS && !waiting()) set_home(true);
	/* No dim step: full brightness until the character walks off into the pin, then dark (AMOLED burn-in). */
	if (!dimmed && !leaving && idle > dark_after_ms) {
		leaving = true;
		eyes_leave();
	} else if (leaving && idle < 1000) {
		wake();
	} else if (leaving && eyes_gone()) {
		leaving = false;
		dimmed = true;
		eyes_pause(true);
		bsp_display_brightness_set(0);
		/* The app puts the pin to sleep now, unless something must keep running. */
		app_post(EV_UI_DARK, 0, NULL);
	} else if (dimmed && idle < 1000) {
		wake();
	}
}

void ui_brightness(int pct)
{
	lock();
	bright = pct < 5 ? 5 : pct > 100 ? 100 : pct;
	apply_brightness();
	unlock();
}

void ui_screen_off(int sec)
{
	lock();
	dark_after_ms = (uint32_t)(sec < 15 ? 15 : sec > 3600 ? 3600 : sec) * 1000;
	unlock();
}

void ui_button(void)
{
	lock();
	if (dimmed || leaving) {
		/* The first press wakes a dark screen (or calls the character back on its way out). */
		lv_display_trigger_activity(NULL);
		wake();
	} else {
		lv_display_trigger_activity(NULL);
		set_home(!home);
	}
	unlock();
}

bool ui_dark(void)
{
	lock();
	bool d = dimmed;
	unlock();
	return d;
}

/* The battery is empty: a small dim face and an empty battery on black, nothing else, the panel nearly off. */
void ui_empty(void)
{
	lock();
	eyes_pause(true);
	lv_obj_t *o = lv_obj_create(lv_layer_sys());
	lv_obj_remove_style_all(o);
	lv_obj_set_size(o, SCR, SCR);
	lv_obj_set_style_bg_color(o, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
	lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
	const lv_color_t dim = lv_color_hex(0x5A5A5A);
	lv_obj_t *face = lv_obj_create(o);
	lv_obj_remove_style_all(face);
	lv_obj_set_size(face, 64, 64);
	lv_obj_set_style_radius(face, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_border_width(face, 3, 0);
	lv_obj_set_style_border_color(face, dim, 0);
	lv_obj_remove_flag(face, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_align(face, LV_ALIGN_CENTER, 0, -26);
	for (int i = 0; i < 2; i++) {
		lv_obj_t *e = lv_obj_create(face);
		lv_obj_remove_style_all(e);
		lv_obj_set_size(e, 7, 7);
		lv_obj_set_style_radius(e, LV_RADIUS_CIRCLE, 0);
		lv_obj_set_style_bg_color(e, dim, 0);
		lv_obj_set_style_bg_opa(e, LV_OPA_COVER, 0);
		lv_obj_align(e, LV_ALIGN_CENTER, i ? 10 : -10, -7);
	}
	lv_obj_t *smile = lv_arc_create(face);
	lv_obj_remove_style_all(smile);
	lv_obj_set_size(smile, 30, 30);
	lv_arc_set_bg_angles(smile, 30, 150);
	lv_obj_set_style_arc_width(smile, 3, LV_PART_MAIN);
	lv_obj_set_style_arc_color(smile, dim, LV_PART_MAIN);
	lv_obj_set_style_arc_rounded(smile, true, LV_PART_MAIN);
	lv_obj_remove_flag(smile, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_align(smile, LV_ALIGN_CENTER, 0, -4);
	lv_obj_t *bat_l = lv_label_create(o);
	lv_label_set_text(bat_l, LV_SYMBOL_BATTERY_EMPTY);
	lv_obj_set_style_text_font(bat_l, &lv_font_montserrat_28, 0);
	lv_obj_set_style_text_color(bat_l, lv_color_hex(0x6A2427), 0);
	lv_obj_align(bat_l, LV_ALIGN_CENTER, 0, 40);
	dimmed = false;
	leaving = false;
	bsp_display_brightness_set(20);
	unlock();
}

void ui_wake(void)
{
	lock();
	lv_display_trigger_activity(NULL);
	if (dimmed || leaving) wake();
	unlock();
}

/* ---------- toast ---------- */

static lv_obj_t *toast_obj;

static void toast_hide(lv_timer_t *t)
{
	if (toast_obj) lv_obj_add_flag(toast_obj, LV_OBJ_FLAG_HIDDEN);
	lv_timer_delete(t);
}

void ui_toast(const char *text)
{
	lock();
	if (!toast_obj) {
		toast_obj = lv_label_create(lv_layer_sys());
		lv_obj_set_style_bg_color(toast_obj, lv_color_hex(C_FAINT), 0);
		lv_obj_set_style_bg_opa(toast_obj, LV_OPA_COVER, 0);
		lv_obj_set_style_radius(toast_obj, 18, 0);
		lv_obj_set_style_pad_hor(toast_obj, 18, 0);
		lv_obj_set_style_pad_ver(toast_obj, 10, 0);
		lv_obj_set_style_text_font(toast_obj, f_small, 0);
		lv_obj_set_style_text_color(toast_obj, lv_color_hex(C_TEXT), 0);
		lv_obj_set_style_text_align(toast_obj, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_set_width(toast_obj, 300);
		lv_label_set_long_mode(toast_obj, LV_LABEL_LONG_MODE_WRAP);
	}
	lv_label_set_text(toast_obj, text);
	if (home) lv_obj_align(toast_obj, LV_ALIGN_BOTTOM_MID, 0, -56);
	else lv_obj_align(toast_obj, LV_ALIGN_TOP_MID, 0, TOP);
	lv_obj_remove_flag(toast_obj, LV_OBJ_FLAG_HIDDEN);
	lv_timer_create(toast_hide, 2600, NULL);
	unlock();
}

/* ---------- status ---------- */

void ui_status(const char *icon, const char *title, const char *text, bool spinner,
		const char *b1, menu_item_t i1, const char *b2, menu_item_t i2)
{
	lock();
	lv_obj_t *s = new_screen();
	lv_obj_t *col = lv_obj_create(s);
	lv_obj_remove_style_all(col);
	lv_obj_set_size(col, 360, LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(col, 12, 0);
	lv_obj_align(col, LV_ALIGN_TOP_MID, 0, TOP + 8);
	(void)icon;
	if (title) label(col, title, f_title, C_TEXT, 340);
	if (text) label(col, text, f_body, C_DIM, 320);
	if (spinner) {
		lv_obj_t *sp = lv_spinner_create(col);
		lv_obj_set_size(sp, 30, 30);
		lv_obj_set_style_arc_color(sp, lv_color_hex(C_DIM), LV_PART_INDICATOR);
		lv_obj_set_style_arc_opa(sp, LV_OPA_TRANSP, 0);
		lv_obj_set_style_arc_width(sp, 3, LV_PART_INDICATOR);
	}
	if (b1) menu_button(col, b1, i1, 220, C_FAINT, C_TEXT);
	if (b2) menu_button(col, b2, i2, 220, C_FAINT, C_TEXT);
	load(s, EYES_TOP);
	unlock();
}

/* ---------- Wi-Fi list ---------- */

static void wifi_pick_cb(lv_event_t *e)
{
	lv_obj_t *b = lv_event_get_target_obj(e);
	const char *ssid = lv_label_get_text(lv_obj_get_child(b, 0));
	app_post(EV_UI_WIFI_PICK, (int)(intptr_t)lv_event_get_user_data(e), app_strdup(ssid));
}

static void rescan_cb(lv_event_t *e) { app_post(EV_UI_WIFI_RESCAN, 0, NULL); }

void ui_wifi_list(const wifi_scan_t *scan)
{
	lock();
	lv_obj_t *s = new_screen();
	lv_obj_t *list = round_list(s);
	label(list, "Wi-Fi", f_small, C_DIM, 0);
	if (!scan) {
		label(list, "Looking for networks", f_body, C_DIM, 300);
	} else {
		if (scan->count == 0) label(list, "No networks found", f_body, C_DIM, 300);
		for (int i = 0; i < scan->count; i++) {
			const wifi_ap_t *ap = &scan->aps[i];
			lv_obj_t *b = button(list, ap->ssid, 320, 60, ap->saved ? C_USER : C_FAINT, C_TEXT);
			lv_obj_t *l = lv_obj_get_child(b, 0);
			lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
			lv_obj_set_width(l, 220);
			lv_obj_align(l, LV_ALIGN_LEFT_MID, 8, 0);
			const char *bars = ap->rssi > -60 ? LV_SYMBOL_WIFI : ap->rssi > -75 ? LV_SYMBOL_WIFI : LV_SYMBOL_WARNING;
			lv_obj_t *icon = label(b, ap->secure ? LV_SYMBOL_EYE_CLOSE : bars, &lv_font_montserrat_20, C_DIM, 0);
			lv_obj_align(icon, LV_ALIGN_RIGHT_MID, -8, 0);
			lv_obj_add_event_cb(b, wifi_pick_cb, LV_EVENT_CLICKED, (void *)(intptr_t)(ap->secure && !ap->saved ? 1 : 0));
		}
		lv_obj_t *r = button(list, LV_SYMBOL_REFRESH "  Rescan", 220, 60, C_BG, C_ACCENT);
		lv_obj_add_event_cb(r, rescan_cb, LV_EVENT_CLICKED, NULL);
	}
	load(s, EYES_TOP);
	unlock();
}

/* ---------- keyboard ---------- */

/* The widest box of height h at the top y that stays inside the round panel, margin px from the edge at its corners. */
static int fit_w(int y, int h, int margin)
{
	const int r = SCR / 2;
	int d = abs(y - r) > abs(y + h - r) ? abs(y - r) : abs(y + h - r);
	if (d >= r - margin) return 0;
	int half = (int)sqrtf((float)((r - margin) * (r - margin) - d * d));
	return 2 * half;
}

static int min_i(int a, int b) { return a < b ? a : b; }

/* Rows sit around the middle of the circle, where it is widest; the actions take the narrow bottom. */
#define KB_ROW_H 52
#define KB_ROW_GAP 6
#define KB_ROWS_Y 146
#define KB_ACT_H 50
#define KB_MARGIN 6

enum { KB_LOWER, KB_UPPER, KB_NUM, KB_SYM };

#define K_SHIFT LV_SYMBOL_UP
#define K_BACK LV_SYMBOL_BACKSPACE
#define K_NUM "123"
#define K_ABC "abc"
#define K_SYM "#+="
#define K_SPACE "space"
#define K_ENTER LV_SYMBOL_NEW_LINE

static const char *const map_r1[4][11] = {
	{"q", "w", "e", "r", "t", "y", "u", "i", "o", "p", ""},
	{"Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", ""},
	{"1", "2", "3", "4", "5", "6", "7", "8", "9", "0", ""},
	{"[", "]", "{", "}", "#", "%", "^", "*", "+", "=", ""},
};
static const char *const map_r2[4][10] = {
	{"a", "s", "d", "f", "g", "h", "j", "k", "l", ""},
	{"A", "S", "D", "F", "G", "H", "J", "K", "L", ""},
	{"-", "/", ":", ";", "(", ")", "$", "&", "@", ""},
	{"_", "\\", "|", "~", "<", ">", "`", "'", "\"", ""},
};
static const char *const map_r3[4][10] = {
	{K_SHIFT, "z", "x", "c", "v", "b", "n", "m", K_BACK, ""},
	{K_SHIFT, "Z", "X", "C", "V", "B", "N", "M", K_BACK, ""},
	{K_SYM, ".", ",", "?", "!", "'", "\"", "#", K_BACK, ""},
	{K_NUM, ".", ",", "?", "!", "*", "%", "&", K_BACK, ""},
};
static const char *const map_r4[4][6] = {
	{K_NUM, ",", K_SPACE, ".", K_ENTER, ""},
	{K_NUM, ",", K_SPACE, ".", K_ENTER, ""},
	{K_ABC, ",", K_SPACE, ".", K_ENTER, ""},
	{K_ABC, ",", K_SPACE, ".", K_ENTER, ""},
};

static struct {
	lv_obj_t *ta, *rows[4], *preview, *preview_label;
	int layer;
	bool caps_once;
	bool multiline;
	text_purpose_t purpose;
} kb;

static void kb_apply_layer(void)
{
	lv_buttonmatrix_set_map(kb.rows[0], map_r1[kb.layer]);
	lv_buttonmatrix_set_map(kb.rows[1], map_r2[kb.layer]);
	lv_buttonmatrix_set_map(kb.rows[2], map_r3[kb.layer]);
	lv_buttonmatrix_set_map(kb.rows[3], map_r4[kb.layer]);
	for (int r = 0; r < 4; r++) {
		lv_buttonmatrix_set_button_ctrl_all(kb.rows[r], LV_BUTTONMATRIX_CTRL_CLICK_TRIG | LV_BUTTONMATRIX_CTRL_NO_REPEAT);
	}
	lv_buttonmatrix_clear_button_ctrl(kb.rows[2], 8, LV_BUTTONMATRIX_CTRL_NO_REPEAT);
	lv_buttonmatrix_set_button_width(kb.rows[2], 0, 3);
	lv_buttonmatrix_set_button_width(kb.rows[2], 8, 3);
	for (int i = 1; i < 8; i++) lv_buttonmatrix_set_button_width(kb.rows[2], i, 2);
	lv_buttonmatrix_set_button_width(kb.rows[3], 0, 3);
	lv_buttonmatrix_set_button_width(kb.rows[3], 1, 2);
	lv_buttonmatrix_set_button_width(kb.rows[3], 2, 6);
	lv_buttonmatrix_set_button_width(kb.rows[3], 3, 2);
	lv_buttonmatrix_set_button_width(kb.rows[3], 4, 3);
	if (kb.layer == KB_UPPER) lv_buttonmatrix_set_button_ctrl(kb.rows[2], 0, LV_BUTTONMATRIX_CTRL_CHECKED);
}

static void kb_done(void)
{
	const char *text = lv_textarea_get_text(kb.ta);
	app_post(EV_UI_TEXT_DONE, kb.purpose, app_strdup(text));
}

static void kb_key(const char *k)
{
	if (strcmp(k, K_SHIFT) == 0) {
		kb.layer = kb.layer == KB_UPPER ? KB_LOWER : KB_UPPER;
		kb.caps_once = kb.layer == KB_UPPER;
		kb_apply_layer();
	} else if (strcmp(k, K_NUM) == 0) {
		kb.layer = KB_NUM;
		kb_apply_layer();
	} else if (strcmp(k, K_ABC) == 0) {
		kb.layer = KB_LOWER;
		kb_apply_layer();
	} else if (strcmp(k, K_SYM) == 0) {
		kb.layer = KB_SYM;
		kb_apply_layer();
	} else if (strcmp(k, K_BACK) == 0) {
		lv_textarea_delete_char(kb.ta);
	} else if (strcmp(k, K_ENTER) == 0) {
		if (kb.multiline) lv_textarea_add_char(kb.ta, '\n');
		else kb_done();
	} else if (strcmp(k, K_SPACE) == 0) {
		lv_textarea_add_char(kb.ta, ' ');
	} else {
		lv_textarea_add_text(kb.ta, k);
		if (kb.caps_once) {
			kb.caps_once = false;
			kb.layer = KB_LOWER;
			kb_apply_layer();
		}
	}
}

static void kb_row_cb(lv_event_t *e)
{
	lv_obj_t *bm = lv_event_get_target_obj(e);
	lv_event_code_t code = lv_event_get_code(e);
	uint32_t id = lv_buttonmatrix_get_selected_button(bm);
	const char *txt = id == LV_BUTTONMATRIX_BUTTON_NONE ? NULL : lv_buttonmatrix_get_button_text(bm, id);
	if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) {
		if (txt && strlen(txt) <= 2) {
			lv_label_set_text(kb.preview_label, txt);
			lv_obj_remove_flag(kb.preview, LV_OBJ_FLAG_HIDDEN);
		} else {
			lv_obj_add_flag(kb.preview, LV_OBJ_FLAG_HIDDEN);
		}
	} else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
		lv_obj_add_flag(kb.preview, LV_OBJ_FLAG_HIDDEN);
	} else if (code == LV_EVENT_VALUE_CHANGED && txt) {
		kb_key(txt);
	}
}

static void kb_cancel_cb(lv_event_t *e) { app_post(EV_UI_TEXT_CANCEL, kb.purpose, NULL); }
static void kb_ok_cb(lv_event_t *e) { kb_done(); }

static void kb_reveal_cb(lv_event_t *e)
{
	lv_textarea_set_password_mode(kb.ta, !lv_textarea_get_password_mode(kb.ta));
}

static lv_obj_t *kb_row(lv_obj_t *s, int y, int cap)
{
	lv_obj_t *bm = lv_buttonmatrix_create(s);
	lv_obj_set_size(bm, min_i(cap, fit_w(y, KB_ROW_H, KB_MARGIN)), KB_ROW_H);
	lv_obj_align(bm, LV_ALIGN_TOP_MID, 0, y);
	lv_obj_set_style_bg_opa(bm, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(bm, 0, 0);
	lv_obj_set_style_pad_all(bm, 0, 0);
	lv_obj_set_style_pad_column(bm, 4, 0);
	lv_obj_set_style_bg_color(bm, lv_color_hex(0x1C1C1C), LV_PART_ITEMS);
	lv_obj_set_style_bg_color(bm, lv_color_hex(C_ACCENT), LV_PART_ITEMS | LV_STATE_PRESSED);
	lv_obj_set_style_bg_color(bm, lv_color_hex(C_USER), LV_PART_ITEMS | LV_STATE_CHECKED);
	lv_obj_set_style_text_color(bm, lv_color_hex(C_TEXT), LV_PART_ITEMS);
	lv_obj_set_style_text_font(bm, f_key, LV_PART_ITEMS);
	lv_obj_set_style_radius(bm, 10, LV_PART_ITEMS);
	lv_obj_set_style_shadow_width(bm, 0, LV_PART_ITEMS);
	lv_obj_set_style_border_width(bm, 0, LV_PART_ITEMS);
	lv_obj_add_event_cb(bm, kb_row_cb, LV_EVENT_ALL, NULL);
	return bm;
}

void ui_text(text_purpose_t purpose, const char *title, const char *initial, bool password)
{
	lock();
	lv_obj_t *s = new_screen();
	kb.purpose = purpose;
	kb.multiline = purpose == TEXT_MESSAGE || purpose == TEXT_ANSWER;
	kb.layer = KB_LOWER;
	kb.caps_once = false;

	if (!kb.multiline) {
		lv_obj_t *t = label(s, title, f_small, C_DIM, 0);
		lv_obj_set_width(t, 280);
		lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
		lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 50);
	}

	/* The field ends just above the rows; its width follows the circle at its top edge. */
	const int ta_h = kb.multiline ? 84 : 52;
	const int ta_y = KB_ROWS_Y - 8 - ta_h;
	const int eye_w = password ? 48 : 0;
	const int ta_w = min_i(330, fit_w(ta_y, ta_h, KB_MARGIN)) - (password ? eye_w + 6 : 0);
	kb.ta = lv_textarea_create(s);
	lv_obj_set_size(kb.ta, ta_w, ta_h);
	lv_obj_align(kb.ta, LV_ALIGN_TOP_MID, password ? -(eye_w + 6) / 2 : 0, ta_y);
	lv_obj_set_style_bg_color(kb.ta, lv_color_hex(0x0C0C0C), 0);
	lv_obj_set_style_border_color(kb.ta, lv_color_hex(C_FAINT), 0);
	lv_obj_set_style_border_width(kb.ta, 2, 0);
	lv_obj_set_style_radius(kb.ta, 16, 0);
	lv_obj_set_style_text_color(kb.ta, lv_color_hex(C_TEXT), 0);
	lv_obj_set_style_text_font(kb.ta, f_body, 0);
	lv_textarea_set_one_line(kb.ta, !kb.multiline);
	lv_textarea_set_max_length(kb.ta, kb.multiline ? 2000 : 128);
	lv_textarea_set_password_mode(kb.ta, password);
	lv_textarea_set_password_show_time(kb.ta, 900);
	lv_textarea_set_text(kb.ta, initial ? initial : "");
	if (kb.multiline) lv_textarea_set_placeholder_text(kb.ta, title);
	lv_obj_set_style_text_color(kb.ta, lv_color_hex(C_DIM), LV_PART_TEXTAREA_PLACEHOLDER);
	lv_obj_add_state(kb.ta, LV_STATE_FOCUSED);
	if (password) {
		lv_obj_t *eye = button(s, LV_SYMBOL_EYE_OPEN, eye_w, ta_h, C_FAINT, C_DIM);
		lv_obj_align_to(eye, kb.ta, LV_ALIGN_OUT_RIGHT_MID, 6, 0);
		lv_obj_add_event_cb(eye, kb_reveal_cb, LV_EVENT_CLICKED, NULL);
	}

	/* Caps keep the key sizes even: 10, 9, 9 and 5 keys. */
	static const int caps[4] = {430, 400, 430, 400};
	for (int r = 0; r < 4; r++) kb.rows[r] = kb_row(s, KB_ROWS_Y + r * (KB_ROW_H + KB_ROW_GAP), caps[r]);
	kb_apply_layer();

	const int act_y = KB_ROWS_Y + 4 * (KB_ROW_H + KB_ROW_GAP) + 2;
	const int act_w = (fit_w(act_y, KB_ACT_H, KB_MARGIN + 4) - 10) / 2;
	lv_obj_t *cancel = button(s, "Cancel", act_w, KB_ACT_H, C_FAINT, C_TEXT);
	lv_obj_align(cancel, LV_ALIGN_TOP_MID, -(act_w + 10) / 2, act_y);
	lv_obj_add_event_cb(cancel, kb_cancel_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_t *ok = button(s, purpose == TEXT_MESSAGE ? "Send" : "OK", act_w, KB_ACT_H, C_ACCENT, C_BG);
	lv_obj_align(ok, LV_ALIGN_TOP_MID, (act_w + 10) / 2, act_y);
	lv_obj_add_event_cb(ok, kb_ok_cb, LV_EVENT_CLICKED, NULL);

	kb.preview = lv_obj_create(s);
	lv_obj_set_size(kb.preview, 96, 96);
	lv_obj_set_style_radius(kb.preview, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_bg_color(kb.preview, lv_color_hex(C_ACCENT), 0);
	lv_obj_set_style_border_width(kb.preview, 0, 0);
	lv_obj_remove_flag(kb.preview, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_align(kb.preview, LV_ALIGN_TOP_MID, 0, 50);
	kb.preview_label = label(kb.preview, "", f_big, C_BG, 0);
	lv_obj_center(kb.preview_label);
	lv_obj_add_flag(kb.preview, LV_OBJ_FLAG_HIDDEN);

	kb_scr = s;
	load(s, EYES_MINI);
	unlock();
}

/* ---------- pairing ---------- */

void ui_pairing(const char *code, const char *server)
{
	char shown[20], cmd[48];
	snprintf(shown, sizeof(shown), "%.4s %.4s %.4s", code, code + 4, code + 8);
	snprintf(cmd, sizeof(cmd), "pin pair %.4s-%.4s-%.4s", code, code + 4, code + 8);
	lock();
	lv_obj_t *s = new_screen();
	lv_obj_t *col = lv_obj_create(s);
	lv_obj_remove_style_all(col);
	lv_obj_set_size(col, 380, LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(col, 10, 0);
	lv_obj_align(col, LV_ALIGN_TOP_MID, 0, TOP);
	label(col, "To pair, run in Yena", f_small, C_DIM, 320);
	label(col, cmd, f_body, C_TEXT, 360);
	label(col, shown, f_big, C_ACCENT, 380);
	label(col, server, f_small, C_DIM, 300);
	menu_button(col, "Server", MENU_SERVER, 160, C_FAINT, C_TEXT);
	load(s, EYES_TOP);
	unlock();
}

/* ---------- menu ---------- */

static void bright_cb(lv_event_t *e)
{
	lv_obj_t *sl = lv_event_get_target_obj(e);
	app_post(EV_UI_BRIGHTNESS, lv_slider_get_value(sl), NULL);
}

static const int OFF_S[] = {30, 60, 90, 180, 600};
static const char *const OFF_LABEL[] = {"30s", "1m", "90s", "3m", "10m"};
#define OFF_N ((int)(sizeof(OFF_S) / sizeof(OFF_S[0])))

static void off_cb(lv_event_t *e)
{
	lv_obj_t *b = lv_event_get_target_obj(e);
	lv_obj_t *row = lv_obj_get_parent(b);
	for (uint32_t i = 0; i < lv_obj_get_child_count(row); i++) {
		lv_obj_t *c = lv_obj_get_child(row, i);
		lv_obj_set_style_bg_color(c, lv_color_hex(c == b ? C_USER : C_FAINT), 0);
	}
	app_post(EV_UI_SCREEN_OFF, OFF_S[(intptr_t)lv_event_get_user_data(e)], NULL);
}

/* "Screen off after": one button per time, the picked one lit. */
static void screen_off_row(lv_obj_t *list, int screen_off)
{
	label(list, "Screen off after", f_small, C_DIM, 0);
	lv_obj_t *row = lv_obj_create(list);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(row, 6, 0);
	lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
	int pick = OFF_N - 1;
	for (int i = OFF_N - 1; i >= 0; i--)
		if (screen_off <= OFF_S[i]) pick = i;
	for (int i = 0; i < OFF_N; i++) {
		lv_obj_t *b = button(row, OFF_LABEL[i], 56, 48, i == pick ? C_USER : C_FAINT, C_TEXT);
		lv_obj_add_event_cb(b, off_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
	}
}

void ui_menu(const char *fw, const char *update, int brightness, int screen_off)
{
	char buf[64];
	lock();
	lv_obj_t *s = new_screen();
	lv_obj_t *list = round_list(s);
	label(list, "Settings", f_small, C_DIM, 0);
	menu_button(list, LV_SYMBOL_EDIT "  New chat", MENU_NEW_CHAT, 300, C_FAINT, C_TEXT);
	menu_button(list, LV_SYMBOL_EYE_OPEN "  Emotions", MENU_EMOTIONS, 300, C_FAINT, C_TEXT);
	menu_button(list, LV_SYMBOL_WIFI "  Wi-Fi", MENU_WIFI, 300, C_FAINT, C_TEXT);
	menu_button(list, LV_SYMBOL_HOME "  Server", MENU_SERVER, 300, C_FAINT, C_TEXT);
	lv_obj_t *bl = label(list, "Brightness", f_small, C_DIM, 0);
	(void)bl;
	lv_obj_t *sl = lv_slider_create(list);
	lv_obj_set_size(sl, 260, 18);
	lv_slider_set_range(sl, 5, 100);
	lv_slider_set_value(sl, brightness, LV_ANIM_OFF);
	lv_obj_set_style_bg_color(sl, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(sl, lv_color_hex(C_ACCENT), LV_PART_KNOB);
	lv_obj_add_event_cb(sl, bright_cb, LV_EVENT_RELEASED, NULL);
	screen_off_row(list, screen_off);
	if (update && update[0]) {
		snprintf(buf, sizeof(buf), LV_SYMBOL_DOWNLOAD "  Update to %s", update);
		menu_button(list, buf, MENU_UPDATE, 300, C_USER, C_ACCENT);
	} else {
		menu_button(list, LV_SYMBOL_REFRESH "  Check for update", MENU_UPDATE, 300, C_FAINT, C_TEXT);
	}
	menu_button(list, LV_SYMBOL_TRASH "  Forget pairing", MENU_FORGET, 300, C_FAINT, C_BAD);
	if (bat.known) {
		snprintf(buf, sizeof(buf), "Battery %d%%%s", bat.percent, bat.charging ? ", charging" : bat.power ? ", on power" : "");
		label(list, buf, f_small, C_DIM, 0);
	}
	snprintf(buf, sizeof(buf), "yenapin %s", fw);
	label(list, buf, f_small, C_DIM, 0);
	load(s, EYES_TOP);
	unlock();
}

/* ---------- emotions (a test page in the settings) ---------- */

static void emotion_cb(lv_event_t *e)
{
	lv_obj_t *b = lv_event_get_target_obj(e);
	lv_obj_t *list = lv_obj_get_parent(b);
	for (uint32_t i = 0; i < lv_obj_get_child_count(list); i++) {
		lv_obj_t *c = lv_obj_get_child(list, i);
		if (lv_obj_check_type(c, &lv_button_class)) lv_obj_set_style_bg_color(c, lv_color_hex(c == b ? C_USER : C_FAINT), 0);
	}
	const char *name = lv_label_get_text(lv_obj_get_child(b, 0));
	eyes_play(name);
	app_post(EV_UI_EMOTION, 0, app_strdup(name));
}

void ui_emotions(void)
{
	lock();
	lv_obj_t *s = new_screen();
	lv_obj_t *list = round_list(s);
	label(list, "Emotions", f_small, C_DIM, 0);
	const char *names[EYES_MAX];
	int n = eyes_names(names, EYES_MAX);
	const char *now = eyes_current();
	for (int i = 0; i < n; i++) {
		lv_obj_t *b = button(list, names[i], 260, 56, strcmp(names[i], now) == 0 ? C_USER : C_FAINT, C_TEXT);
		lv_obj_add_event_cb(b, emotion_cb, LV_EVENT_CLICKED, NULL);
	}
	label(list, "Edit them in Yena: /pin/eyes", f_small, C_DIM, 280);
	load(s, EYES_TOP);
	unlock();
}

bool ui_eyes_play(const char *name)
{
	lock();
	bool ok = eyes_play(name);
	unlock();
	return ok;
}

bool ui_eyes_define(const cJSON *json)
{
	lock();
	bool ok = eyes_define(json);
	unlock();
	return ok;
}

void ui_eyes_keep(const cJSON *names)
{
	lock();
	eyes_keep_only(names);
	unlock();
}

/* ---------- confirm ---------- */

static lv_obj_t *confirm_obj;

static void confirm_cb(lv_event_t *e)
{
	int v = (int)(intptr_t)lv_event_get_user_data(e);
	if (confirm_obj) {
		lv_obj_delete_async(confirm_obj);
		confirm_obj = NULL;
	}
	if (v >= 0) app_post(EV_UI_CONFIRM, v, NULL);
}

void ui_confirm(confirm_t what, const char *question, const char *yes)
{
	lock();
	if (confirm_obj) lv_obj_delete(confirm_obj);
	confirm_obj = lv_obj_create(lv_layer_top());
	lv_obj_set_size(confirm_obj, SCR, SCR);
	lv_obj_set_style_radius(confirm_obj, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_bg_color(confirm_obj, lv_color_hex(C_BG), 0);
	lv_obj_set_style_bg_opa(confirm_obj, LV_OPA_COVER, 0);
	lv_obj_set_style_border_width(confirm_obj, 0, 0);
	lv_obj_remove_flag(confirm_obj, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *q = label(confirm_obj, question, f_title, C_TEXT, 320);
	lv_obj_align(q, LV_ALIGN_TOP_MID, 0, TOP + 10);
	lv_obj_t *no = button(confirm_obj, "Cancel", 140, 64, C_FAINT, C_TEXT);
	lv_obj_align(no, LV_ALIGN_CENTER, -78, 100);
	lv_obj_add_event_cb(no, confirm_cb, LV_EVENT_CLICKED, (void *)(intptr_t)-1);
	lv_obj_t *ok = button(confirm_obj, yes, 140, 64, C_ACCENT, C_BG);
	lv_obj_align(ok, LV_ALIGN_CENTER, 78, 100);
	lv_obj_add_event_cb(ok, confirm_cb, LV_EVENT_CLICKED, (void *)(intptr_t)what);
	unlock();
}

/* ---------- OTA ---------- */

void ui_ota(int pct, const char *text)
{
	lock();
	if (!ota_arc || lv_obj_get_screen(ota_arc) != lv_screen_active()) {
		lv_obj_t *s = new_screen();
		ota_arc = lv_arc_create(s);
		lv_obj_set_size(ota_arc, 300, 300);
		lv_obj_center(ota_arc);
		lv_arc_set_rotation(ota_arc, 270);
		lv_arc_set_bg_angles(ota_arc, 0, 360);
		lv_arc_set_range(ota_arc, 0, 100);
		lv_obj_remove_style(ota_arc, NULL, LV_PART_KNOB);
		lv_obj_remove_flag(ota_arc, LV_OBJ_FLAG_CLICKABLE);
		lv_obj_set_style_arc_color(ota_arc, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
		lv_obj_set_style_arc_color(ota_arc, lv_color_hex(C_FAINT), 0);
		lv_obj_set_style_arc_width(ota_arc, 14, LV_PART_INDICATOR);
		lv_obj_set_style_arc_width(ota_arc, 14, 0);
		ota_label = label(s, "", f_title, C_TEXT, 0);
		lv_obj_align(ota_label, LV_ALIGN_CENTER, 0, 70);
		lv_obj_t *t = label(s, "", f_small, C_DIM, 200);
		lv_obj_align(t, LV_ALIGN_CENTER, 0, 104);
		load(s, EYES_CENTER);
	}
	lv_arc_set_value(ota_arc, pct);
	lv_label_set_text_fmt(ota_label, "%d%%", pct);
	lv_label_set_text(lv_obj_get_child(lv_obj_get_screen(ota_arc), 2), text ? text : "");
	unlock();
}

/* ---------- chat ---------- */

static void compose_cb(lv_event_t *e) { app_post(EV_UI_COMPOSE, 0, NULL); }
static void stop_cb(lv_event_t *e) { app_post(EV_UI_STOP, 0, NULL); }

static lv_obj_t *round_button(lv_obj_t *parent, const char *sym, int d, uint32_t bg, uint32_t fg, const lv_font_t *font)
{
	lv_obj_t *b = button(parent, sym, d, d, bg, fg);
	lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_text_font(lv_obj_get_child(b, 0), font, 0);
	return b;
}

/* ---------- battery ---------- */

#define BAT_W 64
#define BAT_H 28

static lv_obj_t *bat_box, *bat_fill, *bat_text, *bat_bolt;

static uint32_t bat_color(battery_t b)
{
	if (b.power) return C_OK;
	if (b.percent <= 15) return C_BAD;
	if (b.percent <= 30) return C_ACCENT;
	return C_OK;
}

static void build_battery(lv_obj_t *parent)
{
	lv_obj_t *wrap = lv_obj_create(parent);
	lv_obj_remove_style_all(wrap);
	lv_obj_set_size(wrap, BAT_W + 5, BAT_H);
	lv_obj_remove_flag(wrap, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_align(wrap, LV_ALIGN_TOP_MID, 0, 12);
	lv_obj_add_flag(wrap, LV_OBJ_FLAG_HIDDEN);
	bat_box = wrap;

	lv_obj_t *body = lv_obj_create(wrap);
	lv_obj_remove_style_all(body);
	lv_obj_set_size(body, BAT_W, BAT_H);
	lv_obj_set_style_radius(body, 7, 0);
	lv_obj_set_style_border_width(body, 2, 0);
	lv_obj_set_style_border_color(body, lv_color_hex(C_DIM), 0);
	lv_obj_set_style_border_opa(body, LV_OPA_COVER, 0);
	lv_obj_set_style_pad_all(body, 3, 0);
	lv_obj_remove_flag(body, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

	lv_obj_t *nub = lv_obj_create(wrap);
	lv_obj_remove_style_all(nub);
	lv_obj_set_size(nub, 4, 10);
	lv_obj_set_style_radius(nub, 2, 0);
	lv_obj_set_style_bg_color(nub, lv_color_hex(C_DIM), 0);
	lv_obj_set_style_bg_opa(nub, LV_OPA_COVER, 0);
	lv_obj_align(nub, LV_ALIGN_LEFT_MID, BAT_W + 1, 0);

	bat_fill = lv_obj_create(body);
	lv_obj_remove_style_all(bat_fill);
	lv_obj_set_height(bat_fill, lv_pct(100));
	lv_obj_set_style_radius(bat_fill, 4, 0);
	lv_obj_set_style_bg_opa(bat_fill, LV_OPA_60, 0);
	lv_obj_align(bat_fill, LV_ALIGN_LEFT_MID, 0, 0);

	bat_text = label(body, "", f_small, C_TEXT, 0);
	lv_obj_align(bat_text, LV_ALIGN_CENTER, 0, 0);

	bat_bolt = label(body, LV_SYMBOL_CHARGE, &lv_font_montserrat_14, C_TEXT, 0);
	lv_obj_align(bat_bolt, LV_ALIGN_LEFT_MID, -1, 0);
	lv_obj_add_flag(bat_bolt, LV_OBJ_FLAG_HIDDEN);
}

void ui_battery(battery_t b)
{
	lock();
	bat = b;
	if (bat_box) {
		if (!b.known) {
			lv_obj_add_flag(bat_box, LV_OBJ_FLAG_HIDDEN);
		} else {
			char buf[8];
			snprintf(buf, sizeof(buf), "%d%%", b.percent);
			lv_label_set_text(bat_text, buf);
			int inner = BAT_W - 2 * (2 + 3);
			int w = inner * b.percent / 100;
			lv_obj_set_width(bat_fill, w < 3 ? 3 : w);
			lv_obj_set_style_bg_color(bat_fill, lv_color_hex(bat_color(b)), 0);
			if (b.power) {
				lv_obj_remove_flag(bat_bolt, LV_OBJ_FLAG_HIDDEN);
				lv_obj_align(bat_text, LV_ALIGN_CENTER, 6, 0);
			} else {
				lv_obj_add_flag(bat_bolt, LV_OBJ_FLAG_HIDDEN);
				lv_obj_align(bat_text, LV_ALIGN_CENTER, 0, 0);
			}
			lv_obj_remove_flag(bat_box, LV_OBJ_FLAG_HIDDEN);
		}
	}
	unlock();
}

/* The opaque band at the bottom of the chat, behind the buttons. */
#define CHAT_BAND 136

static void build_chat(void)
{
	chat_scr = new_screen();

	/* The list ends where the opaque band with the buttons starts: what scrolls under the band is never seen, and a
	 * list over the whole screen made every scroll frame draw and send those rows too. */
	chat_list = lv_obj_create(chat_scr);
	lv_obj_remove_style_all(chat_list);
	lv_obj_set_size(chat_list, SCR, SCR - CHAT_BAND);
	lv_obj_align(chat_list, LV_ALIGN_TOP_MID, 0, 0);
	lv_obj_set_flex_flow(chat_list, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_top(chat_list, TOP + 30, 0);
	lv_obj_set_style_pad_bottom(chat_list, 150 - CHAT_BAND, 0);
	lv_obj_set_style_pad_hor(chat_list, 58, 0);
	lv_obj_set_style_pad_row(chat_list, 14, 0);
	lv_obj_set_scrollbar_mode(chat_list, LV_SCROLLBAR_MODE_OFF);
	lv_obj_set_scroll_dir(chat_list, LV_DIR_VER);

	chat_live = label(chat_list, "", f_body, C_DIM, 0);
	lv_obj_set_width(chat_live, lv_pct(100));
	lv_label_set_long_mode(chat_live, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_add_flag(chat_live, LV_OBJ_FLAG_HIDDEN);

	chat_title = label(chat_scr, "Yena", f_small, C_DIM, 0);
	lv_obj_set_width(chat_title, 220);
	lv_label_set_long_mode(chat_title, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_style_text_align(chat_title, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_align(chat_title, LV_ALIGN_TOP_MID, 0, TOP);

	chat_dot = lv_obj_create(chat_scr);
	lv_obj_set_size(chat_dot, 10, 10);
	lv_obj_set_style_radius(chat_dot, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_border_width(chat_dot, 0, 0);
	lv_obj_set_style_bg_color(chat_dot, lv_color_hex(C_BAD), 0);
	lv_obj_align(chat_dot, LV_ALIGN_TOP_MID, -(BAT_W / 2 + 18), 21);
	build_battery(chat_scr);

	lv_obj_t *fade = lv_obj_create(chat_scr);
	lv_obj_remove_style_all(fade);
	lv_obj_set_size(fade, SCR, CHAT_BAND);
	lv_obj_align(fade, LV_ALIGN_BOTTOM_MID, 0, 0);
	lv_obj_set_style_bg_color(fade, lv_color_hex(C_BG), 0);
	lv_obj_set_style_bg_opa(fade, LV_OPA_COVER, 0);
	lv_obj_remove_flag(fade, LV_OBJ_FLAG_CLICKABLE);

	chat_act = label(chat_scr, "", f_small, C_DIM, 0);
	lv_obj_set_width(chat_act, 300);
	lv_label_set_long_mode(chat_act, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_style_text_align(chat_act, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_align(chat_act, LV_ALIGN_BOTTOM_MID, 0, -124);

	lv_obj_t *menu = round_button(chat_scr, LV_SYMBOL_SETTINGS, 58, C_FAINT, C_TEXT, &lv_font_montserrat_20);
	lv_obj_align(menu, LV_ALIGN_BOTTOM_MID, -104, -36);
	lv_obj_add_event_cb(menu, menu_cb, LV_EVENT_CLICKED, (void *)(intptr_t)MENU_OPEN);

	lv_obj_t *compose = round_button(chat_scr, LV_SYMBOL_EDIT, 88, C_ACCENT, C_BG, &lv_font_montserrat_28);
	lv_obj_align(compose, LV_ALIGN_BOTTOM_MID, 0, -24);
	lv_obj_add_event_cb(compose, compose_cb, LV_EVENT_CLICKED, NULL);

	chat_stop = round_button(chat_scr, LV_SYMBOL_STOP, 58, C_FAINT, C_BAD, &lv_font_montserrat_20);
	lv_obj_align(chat_stop, LV_ALIGN_BOTTOM_MID, 104, -36);
	lv_obj_add_event_cb(chat_stop, stop_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_add_flag(chat_stop, LV_OBJ_FLAG_HIDDEN);

	chat_ring = lv_spinner_create(chat_scr);
	lv_obj_set_size(chat_ring, SCR - 4, SCR - 4);
	lv_obj_center(chat_ring);
	lv_obj_remove_flag(chat_ring, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_style_arc_width(chat_ring, 4, LV_PART_INDICATOR);
	lv_obj_set_style_arc_width(chat_ring, 0, 0);
	lv_obj_set_style_arc_color(chat_ring, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
	lv_spinner_set_anim_params(chat_ring, 2200, 60);
	lv_obj_add_flag(chat_ring, LV_OBJ_FLAG_HIDDEN);
}

void ui_chat_show(void)
{
	lock();
	load(chat_scr, EYES_TOP);
	unlock();
}

bool ui_chat_visible(void) { return lv_screen_active() == chat_scr; }

void ui_chat_clear(void)
{
	lock();
	while (lv_obj_get_child_count(chat_list) > 1) lv_obj_delete(lv_obj_get_child(chat_list, 0));
	lv_obj_add_flag(chat_live, LV_OBJ_FLAG_HIDDEN);
	lv_label_set_text(chat_act, "");
	unlock();
}

/* Whether the list shows its end (within a line): only then does new text keep it there, so reading back is not
 * pulled down by every piece of an answer. */
static bool at_end(void)
{
	lv_obj_update_layout(chat_list);
	return lv_obj_get_scroll_bottom(chat_list) <= 24;
}

/* Animated only for a whole new message: an answer arrives in pieces a few times a second, and an animation started
 * by each one never finished, so the whole list was drawn again on every frame for as long as the answer lasted. */
static void scroll_end(lv_anim_enable_t anim)
{
	lv_obj_update_layout(chat_list);
	lv_obj_scroll_to_y(chat_list, LV_COORD_MAX, anim);
}

void ui_chat_add(bool user, const char *text)
{
	lock();
	bool follow = user || at_end();
	while (lv_obj_get_child_count(chat_list) > 40) lv_obj_delete(lv_obj_get_child(chat_list, 0));
	lv_obj_t *l = lv_label_create(chat_list);
	lv_label_set_text(l, text);
	lv_obj_set_width(l, lv_pct(100));
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
	if (user) {
		lv_obj_set_style_text_color(l, lv_color_hex(C_ACCENT), 0);
		lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_RIGHT, 0);
		lv_obj_set_style_bg_color(l, lv_color_hex(C_USER), 0);
		lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
		lv_obj_set_style_radius(l, 14, 0);
		lv_obj_set_style_pad_all(l, 10, 0);
	} else {
		lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
		lv_obj_add_flag(chat_live, LV_OBJ_FLAG_HIDDEN);
	}
	lv_obj_move_to_index(chat_live, -1);
	if (follow) scroll_end(LV_ANIM_ON);
	unlock();
}

void ui_chat_delta(const char *text)
{
	lock();
	if (text && text[0]) {
		bool follow = at_end();
		lv_label_set_text(chat_live, text);
		lv_obj_remove_flag(chat_live, LV_OBJ_FLAG_HIDDEN);
		if (follow) scroll_end(LV_ANIM_OFF);
	} else {
		lv_obj_add_flag(chat_live, LV_OBJ_FLAG_HIDDEN);
	}
	unlock();
}

void ui_chat_activity(const char *text)
{
	lock();
	lv_label_set_text(chat_act, text ? text : "");
	unlock();
}

void ui_chat_state(chat_state_t state, const char *title, bool online)
{
	lock();
	if (title) lv_label_set_text(chat_title, title[0] ? title : "Yena");
	lv_obj_set_style_bg_color(chat_dot, lv_color_hex(online ? C_OK : C_BAD), 0);
	if (state == CHAT_RUNNING) {
		lv_obj_remove_flag(chat_ring, LV_OBJ_FLAG_HIDDEN);
		lv_obj_remove_flag(chat_stop, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_obj_add_flag(chat_ring, LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(chat_stop, LV_OBJ_FLAG_HIDDEN);
		lv_label_set_text(chat_act, "");
	}
	unlock();
}

/* ---------- asks: tool permissions and questions ---------- */

static struct {
	char id[64];
	lv_obj_t *overlay;
	cJSON *qs;
	cJSON *answers;
	int idx;
	lv_obj_t *opts[4];
	int opt_count;
	bool multi;
} ask;

/* Where the eyes go now: small over an open ask, big on the home, else where the screen wants them. */
static eyes_layout_t want_layout(void)
{
	if (ask.overlay && !lv_obj_has_flag(ask.overlay, LV_OBJ_FLAG_HIDDEN)) return EYES_MINI;
	if (home) return EYES_FULL;
	return screen_eyes;
}

/* Something on screen waits for the user: an ask, a confirmation, the keyboard or an update. */
static bool waiting(void)
{
	lv_obj_t *act = lv_screen_active();
	return ask.id[0] || confirm_obj || act == kb_scr || (ota_arc && lv_obj_get_screen(ota_arc) == act);
}

static void ask_destroy(void)
{
	if (ask.overlay) lv_obj_delete_async(ask.overlay);
	ask.overlay = NULL;
	cJSON_Delete(ask.qs);
	cJSON_Delete(ask.answers);
	ask.qs = NULL;
	ask.answers = NULL;
	ask.id[0] = 0;
	eyes_layout(want_layout());
}

static void ask_send(const char *kind, cJSON *answers)
{
	cJSON *j = cJSON_CreateObject();
	cJSON_AddStringToObject(j, "t", "answer");
	cJSON_AddStringToObject(j, "id", ask.id);
	cJSON_AddStringToObject(j, "k", kind);
	if (answers) cJSON_AddItemToObject(j, "a", answers);
	app_post(EV_UI_ANSWER, 0, j);
}

static lv_obj_t *ask_overlay(void)
{
	lv_obj_t *o = lv_obj_create(lv_layer_top());
	lv_obj_set_size(o, SCR, SCR);
	lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_bg_color(o, lv_color_hex(C_BG), 0);
	lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
	lv_obj_set_style_border_color(o, lv_color_hex(C_ACCENT), 0);
	lv_obj_set_style_border_width(o, 3, 0);
	lv_obj_set_style_text_color(o, lv_color_hex(C_TEXT), 0);
	lv_obj_set_style_pad_all(o, 0, 0);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
	eyes_layout(EYES_MINI);
	return o;
}

static void tool_cb(lv_event_t *e)
{
	bool allow = (int)(intptr_t)lv_event_get_user_data(e) == 1;
	ask_send(allow ? "allow" : "deny", NULL);
	ask_destroy();
}

void ui_ask_tool(const char *id, const char *tool, const char *summary, const char *detail)
{
	lock();
	ask_destroy();
	strlcpy(ask.id, id, sizeof(ask.id));
	ask.overlay = ask_overlay();
	lv_obj_t *h = label(ask.overlay, "Allow?", f_small, C_ACCENT, 0);
	lv_obj_align(h, LV_ALIGN_TOP_MID, 0, 54);
	lv_obj_t *t = label(ask.overlay, tool, f_title, C_TEXT, 300);
	lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 78);

	lv_obj_t *box = lv_obj_create(ask.overlay);
	lv_obj_remove_style_all(box);
	lv_obj_set_size(box, 360, 186);
	lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 122);
	lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(box, 8, 0);
	lv_obj_set_scrollbar_mode(box, LV_SCROLLBAR_MODE_OFF);
	if (summary && summary[0]) {
		lv_obj_t *s = label(box, summary, f_body, C_TEXT, 360);
		lv_obj_set_style_text_align(s, LV_TEXT_ALIGN_LEFT, 0);
	}
	if (detail && detail[0]) {
		lv_obj_t *d = label(box, detail, f_small, C_DIM, 360);
		lv_obj_set_style_text_align(d, LV_TEXT_ALIGN_LEFT, 0);
	}

	lv_obj_t *deny = button(ask.overlay, "Deny", 144, 72, C_FAINT, C_BAD);
	lv_obj_align(deny, LV_ALIGN_TOP_MID, -78, 316);
	lv_obj_add_event_cb(deny, tool_cb, LV_EVENT_CLICKED, (void *)(intptr_t)0);
	lv_obj_t *allow = button(ask.overlay, "Allow", 144, 72, C_OK, C_BG);
	lv_obj_align(allow, LV_ALIGN_TOP_MID, 78, 316);
	lv_obj_add_event_cb(allow, tool_cb, LV_EVENT_CLICKED, (void *)(intptr_t)1);
	unlock();
	ui_wake();
}

static void question_render(void);

static void question_answer(const char *answer)
{
	const cJSON *q = cJSON_GetArrayItem(ask.qs, ask.idx);
	const cJSON *text = cJSON_GetObjectItemCaseSensitive(q, "q");
	cJSON_AddStringToObject(ask.answers, cJSON_IsString(text) ? text->valuestring : "", answer);
	ask.idx++;
	if (ask.idx >= cJSON_GetArraySize(ask.qs)) {
		cJSON *a = ask.answers;
		ask.answers = NULL;
		ask_send("answers", a);
		ask_destroy();
	} else {
		question_render();
	}
}

static void option_cb(lv_event_t *e)
{
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	if (ask.multi) return;
	const cJSON *q = cJSON_GetArrayItem(ask.qs, ask.idx);
	const cJSON *o = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(q, "o"), i);
	const cJSON *l = cJSON_GetObjectItemCaseSensitive(o, "l");
	question_answer(cJSON_IsString(l) ? l->valuestring : "");
}

static void multi_done_cb(lv_event_t *e)
{
	const cJSON *q = cJSON_GetArrayItem(ask.qs, ask.idx);
	const cJSON *opts = cJSON_GetObjectItemCaseSensitive(q, "o");
	char buf[512] = "";
	for (int i = 0; i < ask.opt_count; i++) {
		if (!lv_obj_has_state(ask.opts[i], LV_STATE_CHECKED)) continue;
		const cJSON *l = cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(opts, i), "l");
		if (!cJSON_IsString(l)) continue;
		if (buf[0]) strlcat(buf, ", ", sizeof(buf));
		strlcat(buf, l->valuestring, sizeof(buf));
	}
	if (buf[0]) question_answer(buf);
}

static void other_cb(lv_event_t *e)
{
	lv_obj_add_flag(ask.overlay, LV_OBJ_FLAG_HIDDEN);
	eyes_layout(want_layout());
	app_post(EV_UI_COMPOSE, 1, NULL);
}

static void dismiss_cb(lv_event_t *e)
{
	ask_send("deny", NULL);
	ask_destroy();
}

static void question_render(void)
{
	if (ask.overlay) lv_obj_delete_async(ask.overlay);
	ask.overlay = ask_overlay();
	const cJSON *q = cJSON_GetArrayItem(ask.qs, ask.idx);
	const cJSON *h = cJSON_GetObjectItemCaseSensitive(q, "h");
	const cJSON *text = cJSON_GetObjectItemCaseSensitive(q, "q");
	const cJSON *opts = cJSON_GetObjectItemCaseSensitive(q, "o");
	ask.multi = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(q, "m"));
	int total = cJSON_GetArraySize(ask.qs);

	lv_obj_t *col = lv_obj_create(ask.overlay);
	lv_obj_remove_style_all(col);
	lv_obj_set_size(col, SCR, SCR);
	lv_obj_center(col);
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_top(col, 56, 0);
	lv_obj_set_style_pad_bottom(col, 90, 0);
	lv_obj_set_style_pad_row(col, 10, 0);
	lv_obj_set_scrollbar_mode(col, LV_SCROLLBAR_MODE_OFF);

	char head[64];
	if (total > 1) snprintf(head, sizeof(head), "%s  %d/%d", cJSON_IsString(h) ? h->valuestring : "Question", ask.idx + 1, total);
	else snprintf(head, sizeof(head), "%s", cJSON_IsString(h) ? h->valuestring : "Question");
	label(col, head, f_small, C_ACCENT, 300);
	lv_obj_t *qt = label(col, cJSON_IsString(text) ? text->valuestring : "", f_body, C_TEXT, 330);
	lv_obj_set_style_pad_bottom(qt, 6, 0);

	ask.opt_count = 0;
	const cJSON *o;
	cJSON_ArrayForEach(o, opts)
	{
		if (ask.opt_count >= 4) break;
		const cJSON *l = cJSON_GetObjectItemCaseSensitive(o, "l");
		const cJSON *d = cJSON_GetObjectItemCaseSensitive(o, "d");
		lv_obj_t *b = lv_button_create(col);
		lv_obj_set_size(b, 330, LV_SIZE_CONTENT);
		lv_obj_set_style_radius(b, 18, 0);
		lv_obj_set_style_pad_ver(b, 12, 0);
		lv_obj_set_style_bg_color(b, lv_color_hex(C_FAINT), 0);
		lv_obj_set_style_bg_color(b, lv_color_hex(C_ACCENT), LV_STATE_PRESSED);
		lv_obj_set_style_bg_color(b, lv_color_hex(C_USER), LV_STATE_CHECKED);
		lv_obj_set_style_border_color(b, lv_color_hex(C_ACCENT), LV_STATE_CHECKED);
		lv_obj_set_style_border_width(b, 2, LV_STATE_CHECKED);
		lv_obj_set_style_shadow_width(b, 0, 0);
		lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
		if (ask.multi) lv_obj_add_flag(b, LV_OBJ_FLAG_CHECKABLE);
		label(b, cJSON_IsString(l) ? l->valuestring : "", f_body, C_TEXT, 300);
		if (cJSON_IsString(d) && d->valuestring[0]) label(b, d->valuestring, f_small, C_DIM, 300);
		lv_obj_add_event_cb(b, option_cb, LV_EVENT_CLICKED, (void *)(intptr_t)ask.opt_count);
		ask.opts[ask.opt_count++] = b;
	}
	if (ask.multi) {
		lv_obj_t *done = button(col, "Done", 200, 56, C_ACCENT, C_BG);
		lv_obj_add_event_cb(done, multi_done_cb, LV_EVENT_CLICKED, NULL);
	}
	lv_obj_t *other = button(col, LV_SYMBOL_KEYBOARD "  Other", 200, 52, C_BG, C_DIM);
	lv_obj_add_event_cb(other, other_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_t *skip = button(col, "Dismiss", 160, 48, C_BG, C_DIM);
	lv_obj_add_event_cb(skip, dismiss_cb, LV_EVENT_CLICKED, NULL);
}

void ui_ask_question(const char *id, const cJSON *questions)
{
	lock();
	ask_destroy();
	strlcpy(ask.id, id, sizeof(ask.id));
	ask.qs = cJSON_Duplicate(questions, true);
	ask.answers = cJSON_CreateObject();
	ask.idx = 0;
	if (!ask.qs || cJSON_GetArraySize(ask.qs) == 0) {
		ask_destroy();
		unlock();
		return;
	}
	question_render();
	unlock();
	ui_wake();
}

void ui_ask_other(const char *text)
{
	lock();
	if (ask.overlay && ask.qs) {
		lv_obj_remove_flag(ask.overlay, LV_OBJ_FLAG_HIDDEN);
		eyes_layout(EYES_MINI);
		if (text && text[0]) question_answer(text);
	}
	unlock();
}

void ui_ask_resume(void)
{
	lock();
	if (ask.overlay) {
		lv_obj_remove_flag(ask.overlay, LV_OBJ_FLAG_HIDDEN);
		eyes_layout(EYES_MINI);
	}
	unlock();
}

void ui_ask_close(const char *id)
{
	lock();
	if (ask.id[0] && (!id || strcmp(ask.id, id) == 0)) ask_destroy();
	unlock();
}

bool ui_ask_open(void) { return ask.id[0] != 0; }

/* ---------- swipe from the left edge: back ---------- */

static lv_indev_read_cb_t touch_read;
static struct {
	bool down, edge, engaged;
	int x0, y0, dx;
	lv_obj_t *target;
} sw;

/* The left edge of the round panel at height y. */
static int edge_x(int y)
{
	float r = SCR / 2.0f, d = (float)(y - CX);
	float half = r * r > d * d ? sqrtf(r * r - d * d) : 0;
	return CX - (int)half;
}

/* What a swipe moves: the confirmation when one is open, else the screen, unless the screen has nowhere to go back. */
static lv_obj_t *swipe_target(void)
{
	if (home || ask.id[0]) return NULL;
	if (confirm_obj) return confirm_obj;
	lv_obj_t *a = lv_screen_active();
	if (a == chat_scr || (ota_arc && lv_obj_get_screen(ota_arc) == a)) return NULL;
	return a;
}

static void slide_x(void *o, int32_t v) { lv_obj_set_style_translate_x(o, v, 0); }
static void slide_opa(void *o, int32_t v) { lv_obj_set_style_opa(o, (lv_opa_t)v, 0); }

static void slide(lv_obj_t *o, int32_t to, uint32_t ms, lv_anim_completed_cb_t done)
{
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, o);
	lv_anim_set_exec_cb(&a, slide_x);
	lv_anim_set_values(&a, lv_obj_get_style_translate_x(o, 0), to);
	lv_anim_set_duration(&a, ms);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	if (done) lv_anim_set_completed_cb(&a, done);
	lv_anim_start(&a);
	lv_anim_t b;
	lv_anim_init(&b);
	lv_anim_set_var(&b, o);
	lv_anim_set_exec_cb(&b, slide_opa);
	lv_anim_set_values(&b, lv_obj_get_style_opa(o, 0), to == 0 ? LV_OPA_COVER : LV_OPA_TRANSP);
	lv_anim_set_duration(&b, ms);
	lv_anim_start(&b);
}

static void settle_cb(lv_timer_t *t)
{
	lv_obj_t *a = lv_screen_active();
	if (lv_obj_get_style_translate_x(a, 0) != 0) slide(a, 0, 220, NULL);
	lv_timer_delete(t);
}

static void back_done(lv_anim_t *a)
{
	lv_obj_t *o = a->var;
	if (o == confirm_obj) {
		lv_obj_delete_async(confirm_obj);
		confirm_obj = NULL;
		return;
	}
	if (o == kb_scr) app_post(EV_UI_TEXT_CANCEL, kb.purpose, NULL);
	else app_post(EV_UI_BACK, 0, NULL);
	/* If nothing replaces the screen, bring it back. */
	lv_timer_create(settle_cb, 700, NULL);
}

static void swipe_read(lv_indev_t *indev, lv_indev_data_t *data)
{
	touch_read(indev, data);
	int x = data->point.x, y = data->point.y;
	bool pressed = data->state == LV_INDEV_STATE_PRESSED;
	/* A touch wakes the screen at once; on a dark screen it does nothing else (nothing under the finger fires). */
	if (pressed && !sw.down && (dimmed || leaving)) {
		bool dark = dimmed;
		wake();
		if (dark) {
			lv_indev_wait_release(indev);
			return;
		}
	}
	if (pressed && !sw.down) {
		sw.down = true;
		sw.x0 = x;
		sw.y0 = y;
		sw.dx = 0;
		sw.engaged = false;
		sw.target = swipe_target();
		sw.edge = sw.target && x - edge_x(y) < 36;
		eyes_look(x, y);
	} else if (pressed && sw.edge) {
		int dx = x - sw.x0, dy = y - sw.y0;
		if (!sw.engaged && dx > 16 && dx > 2 * abs(dy)) {
			sw.engaged = true;
			/* The press under the finger is lost, so no button fires when the swipe ends. */
			lv_indev_wait_release(indev);
			lv_anim_delete(sw.target, NULL);
		}
		if (sw.engaged) {
			sw.dx = dx < 0 ? 0 : dx;
			lv_obj_set_style_translate_x(sw.target, sw.dx, 0);
			lv_obj_set_style_opa(sw.target, (lv_opa_t)(255 - LV_MIN(sw.dx, SCR) * 160 / SCR), 0);
		}
	} else if (!pressed && sw.down) {
		sw.down = false;
		if (sw.engaged) {
			sw.engaged = false;
			if (sw.dx > 110) slide(sw.target, SCR, 160, back_done);
			else slide(sw.target, 0, 220, NULL);
		}
	}
}

static void hook_touch(void)
{
	for (lv_indev_t *in = lv_indev_get_next(NULL); in; in = lv_indev_get_next(in)) {
		if (lv_indev_get_type(in) != LV_INDEV_TYPE_POINTER) continue;
		touch_read = lv_indev_get_read_cb(in);
		if (touch_read) lv_indev_set_read_cb(in, swipe_read);
		return;
	}
}

/* ---------- init ---------- */

void ui_init(int brightness, bool home_first)
{
	power_display_start();
	bright = brightness;
	lock();
	static const lv_style_prop_t props[] = {LV_STYLE_TRANSFORM_WIDTH, LV_STYLE_TRANSFORM_HEIGHT, LV_STYLE_BG_COLOR, 0};
	static lv_style_transition_dsc_t tr;
	lv_style_transition_dsc_init(&tr, props, lv_anim_path_ease_out, 140, 0, NULL);
	lv_style_init(&st_anim);
	lv_style_set_transition(&st_anim, &tr);
	f_small = ttf(false, 18, &lv_font_montserrat_20);
	f_body = ttf(false, 22, &lv_font_montserrat_20);
	f_key = ttf(false, 24, &lv_font_montserrat_20);
	f_title = ttf(true, 28, &lv_font_montserrat_28);
	f_big = ttf(true, 40, &lv_font_montserrat_40);
	build_chat();
	/* Under every screen: black, so nothing light shows through while a screen slides away. */
	lv_obj_set_style_bg_color(lv_layer_bottom(), lv_color_black(), 0);
	lv_obj_set_style_bg_opa(lv_layer_bottom(), LV_OPA_COVER, 0);
	home_obj = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(home_obj);
	lv_obj_set_size(home_obj, SCR, SCR);
	lv_obj_set_style_bg_color(home_obj, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(home_obj, LV_OPA_COVER, 0);
	lv_obj_add_flag(home_obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(home_obj, LV_OBJ_FLAG_SCROLLABLE);
	eyes_init();
	set_home(home_first);
	eyes_mark_font(f_big);
	hook_touch();
	lv_timer_create(idle_timer_cb, 500, NULL);
	unlock();
	ui_status(NULL, "Yena pin", "Starting", true, NULL, 0, NULL, 0);
}

/* Called by LVGL's task once a whole frame is drawn: the panel lights up on it and the character walks in. */
static void first_frame_cb(lv_event_t *e)
{
	lv_display_remove_event_cb_with_user_data(lv_event_get_target(e), first_frame_cb, NULL);
	lit = true;
	apply_brightness();
	eyes_arrive();
}

void ui_start(void)
{
	lock();
	eyes_settle();
	lv_display_t *d = lv_display_get_default();
	lv_display_add_event_cb(d, first_frame_cb, LV_EVENT_REFR_READY, NULL);
	lv_obj_invalidate(lv_screen_active());
	unlock();
}

bool ui_arrived(void)
{
	lock();
	bool r = lit && eyes_here();
	unlock();
	return r;
}
