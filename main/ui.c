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

#define SCR 466
#define CX (SCR / 2)

#define C_BG 0x000000
#define C_TEXT 0xF2F2F2
#define C_DIM 0x8A8A8A
#define C_FAINT 0x2A2A2A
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
static bool dimmed = false;

static lv_obj_t *chat_scr, *chat_list, *chat_live, *chat_act, *chat_title, *chat_dot, *chat_ring, *chat_stop;
static lv_obj_t *ota_arc, *ota_label;

static void lock(void) { bsp_display_lock(UINT32_MAX); }
static void unlock(void) { bsp_display_unlock(); }

/* ---------- helpers ---------- */

static lv_font_t *ttf(bool semibold, int size, const lv_font_t *fallback)
{
	const uint8_t *s = semibold ? font_semibold_start : font_regular_start;
	const uint8_t *e = semibold ? font_semibold_end : font_regular_end;
	lv_font_t *f = lv_tiny_ttf_create_data(s, e - s, size);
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

static void load(lv_obj_t *scr)
{
	lv_obj_t *old = lv_screen_active();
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

/* A vertical list that snaps its items to the centre of the round screen. */
static lv_obj_t *round_list(lv_obj_t *parent)
{
	lv_obj_t *c = lv_obj_create(parent);
	lv_obj_remove_style_all(c);
	lv_obj_set_size(c, SCR, SCR);
	lv_obj_center(c);
	lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_top(c, 150, 0);
	lv_obj_set_style_pad_bottom(c, 150, 0);
	lv_obj_set_style_pad_row(c, 12, 0);
	lv_obj_set_scroll_snap_y(c, LV_SCROLL_SNAP_CENTER);
	lv_obj_set_scrollbar_mode(c, LV_SCROLLBAR_MODE_OFF);
	lv_obj_set_scroll_dir(c, LV_DIR_VER);
	return c;
}

/* ---------- backlight ---------- */

static void apply_brightness(void) { bsp_display_brightness_set(dimmed ? 0 : bright); }

static void idle_timer_cb(lv_timer_t *t)
{
	uint32_t idle = lv_display_get_inactive_time(NULL);
	if (!dimmed && idle > 90000) {
		dimmed = true;
		bsp_display_brightness_set(0);
	} else if (!dimmed && idle > 30000) {
		bsp_display_brightness_set(bright > 10 ? 10 : bright);
	} else if (dimmed && idle < 1000) {
		dimmed = false;
		apply_brightness();
	} else if (!dimmed && idle < 1000) {
		apply_brightness();
	}
}

void ui_brightness(int pct)
{
	lock();
	bright = pct < 5 ? 5 : pct > 100 ? 100 : pct;
	apply_brightness();
	unlock();
}

void ui_wake(void)
{
	lock();
	lv_display_trigger_activity(NULL);
	dimmed = false;
	apply_brightness();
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
		lv_obj_set_style_bg_color(toast_obj, lv_color_hex(0x202020), 0);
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
	lv_obj_align(toast_obj, LV_ALIGN_TOP_MID, 0, 64);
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
	lv_obj_set_style_pad_row(col, 14, 0);
	lv_obj_center(col);
	if (spinner) {
		lv_obj_t *sp = lv_spinner_create(col);
		lv_obj_set_size(sp, 56, 56);
		lv_obj_set_style_arc_color(sp, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
		lv_obj_set_style_arc_color(sp, lv_color_hex(C_FAINT), 0);
		lv_obj_set_style_arc_width(sp, 6, LV_PART_INDICATOR);
		lv_obj_set_style_arc_width(sp, 6, 0);
	} else if (icon) {
		label(col, icon, &lv_font_montserrat_40, C_ACCENT, 0);
	}
	if (title) label(col, title, f_title, C_TEXT, 340);
	if (text) label(col, text, f_body, C_DIM, 320);
	if (b1) menu_button(col, b1, i1, 220, C_FAINT, C_TEXT);
	if (b2) menu_button(col, b2, i2, 220, C_FAINT, C_TEXT);
	load(s);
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
	label(s, "Wi-Fi", f_title, C_ACCENT, 0);
	lv_obj_align(lv_obj_get_child(s, 0), LV_ALIGN_TOP_MID, 0, 40);
	lv_obj_t *list = round_list(s);
	lv_obj_move_background(list);
	if (!scan) {
		lv_obj_t *sp = lv_spinner_create(list);
		lv_obj_set_size(sp, 56, 56);
		lv_obj_set_style_arc_color(sp, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
		label(list, "Looking for networks", f_body, C_DIM, 300);
	} else {
		if (scan->count == 0) label(list, "No networks found", f_body, C_DIM, 300);
		for (int i = 0; i < scan->count; i++) {
			const wifi_ap_t *ap = &scan->aps[i];
			lv_obj_t *b = button(list, ap->ssid, 320, 64, ap->saved ? C_USER : C_FAINT, C_TEXT);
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
	load(s);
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

	lv_obj_t *t = label(s, title, f_small, C_ACCENT, 0);
	lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 22);

	/* The field ends just above the rows; its width follows the circle at its top edge. */
	const int ta_h = kb.multiline ? 84 : 52;
	const int ta_y = KB_ROWS_Y - 8 - ta_h;
	const int eye_w = password ? 48 : 0;
	const int ta_w = min_i(330, fit_w(ta_y, ta_h, KB_MARGIN)) - (password ? eye_w + 6 : 0);
	kb.ta = lv_textarea_create(s);
	lv_obj_set_size(kb.ta, ta_w, ta_h);
	lv_obj_align(kb.ta, LV_ALIGN_TOP_MID, password ? -(eye_w + 6) / 2 : 0, ta_y);
	lv_obj_set_style_bg_color(kb.ta, lv_color_hex(0x111111), 0);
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

	load(s);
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
	lv_obj_set_style_pad_row(col, 12, 0);
	lv_obj_center(col);
	label(col, "Pair with Yena", f_title, C_ACCENT, 0);
	label(col, "In the Yena console run", f_small, C_DIM, 320);
	label(col, cmd, f_body, C_TEXT, 360);
	label(col, shown, f_big, C_ACCENT, 380);
	label(col, server, f_small, C_DIM, 300);
	menu_button(col, "Server", MENU_SERVER, 160, C_FAINT, C_TEXT);
	load(s);
	unlock();
}

/* ---------- menu ---------- */

static void bright_cb(lv_event_t *e)
{
	lv_obj_t *sl = lv_event_get_target_obj(e);
	app_post(EV_UI_BRIGHTNESS, lv_slider_get_value(sl), NULL);
}

void ui_menu(const char *fw, const char *update, int brightness)
{
	char buf[64];
	lock();
	lv_obj_t *s = new_screen();
	lv_obj_t *list = round_list(s);
	label(list, "Settings", f_title, C_ACCENT, 0);
	menu_button(list, LV_SYMBOL_LEFT "  Back", MENU_BACK, 300, C_FAINT, C_TEXT);
	menu_button(list, LV_SYMBOL_EDIT "  New chat", MENU_NEW_CHAT, 300, C_FAINT, C_TEXT);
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
	load(s);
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
	lv_obj_set_style_bg_opa(confirm_obj, LV_OPA_90, 0);
	lv_obj_set_style_border_width(confirm_obj, 0, 0);
	lv_obj_remove_flag(confirm_obj, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *q = label(confirm_obj, question, f_title, C_TEXT, 320);
	lv_obj_align(q, LV_ALIGN_CENTER, 0, -60);
	lv_obj_t *no = button(confirm_obj, "Cancel", 140, 64, C_FAINT, C_TEXT);
	lv_obj_align(no, LV_ALIGN_CENTER, -78, 70);
	lv_obj_add_event_cb(no, confirm_cb, LV_EVENT_CLICKED, (void *)(intptr_t)-1);
	lv_obj_t *ok = button(confirm_obj, yes, 140, 64, C_ACCENT, C_BG);
	lv_obj_align(ok, LV_ALIGN_CENTER, 78, 70);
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
		ota_label = label(s, "", f_big, C_TEXT, 0);
		lv_obj_center(ota_label);
		lv_obj_t *t = label(s, "", f_small, C_DIM, 200);
		lv_obj_align(t, LV_ALIGN_CENTER, 0, 56);
		load(s);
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

static void build_chat(void)
{
	chat_scr = new_screen();

	chat_list = lv_obj_create(chat_scr);
	lv_obj_remove_style_all(chat_list);
	lv_obj_set_size(chat_list, SCR, SCR);
	lv_obj_set_flex_flow(chat_list, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_top(chat_list, 92, 0);
	lv_obj_set_style_pad_bottom(chat_list, 150, 0);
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
	lv_obj_align(chat_title, LV_ALIGN_TOP_MID, 0, 46);

	chat_dot = lv_obj_create(chat_scr);
	lv_obj_set_size(chat_dot, 10, 10);
	lv_obj_set_style_radius(chat_dot, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_border_width(chat_dot, 0, 0);
	lv_obj_set_style_bg_color(chat_dot, lv_color_hex(C_BAD), 0);
	lv_obj_align(chat_dot, LV_ALIGN_TOP_MID, -(BAT_W / 2 + 18), 21);
	build_battery(chat_scr);

	lv_obj_t *fade = lv_obj_create(chat_scr);
	lv_obj_remove_style_all(fade);
	lv_obj_set_size(fade, SCR, 136);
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
	load(chat_scr);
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

static void scroll_end(void)
{
	lv_obj_update_layout(chat_list);
	lv_obj_scroll_to_y(chat_list, LV_COORD_MAX, LV_ANIM_ON);
}

void ui_chat_add(bool user, const char *text)
{
	lock();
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
	scroll_end();
	unlock();
}

void ui_chat_delta(const char *text)
{
	lock();
	if (text && text[0]) {
		lv_label_set_text(chat_live, text);
		lv_obj_remove_flag(chat_live, LV_OBJ_FLAG_HIDDEN);
		scroll_end();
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

static void ask_destroy(void)
{
	if (ask.overlay) lv_obj_delete_async(ask.overlay);
	ask.overlay = NULL;
	cJSON_Delete(ask.qs);
	cJSON_Delete(ask.answers);
	ask.qs = NULL;
	ask.answers = NULL;
	ask.id[0] = 0;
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
	lv_obj_align(h, LV_ALIGN_TOP_MID, 0, 34);
	lv_obj_t *t = label(ask.overlay, tool, f_title, C_TEXT, 300);
	lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 62);

	lv_obj_t *box = lv_obj_create(ask.overlay);
	lv_obj_remove_style_all(box);
	lv_obj_set_size(box, 360, 196);
	lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 110);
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
	lv_obj_set_style_pad_top(col, 48, 0);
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
	lv_obj_t *other = button(col, LV_SYMBOL_KEYBOARD "  Other", 200, 52, C_BG, C_ACCENT);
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
		if (text && text[0]) question_answer(text);
	}
	unlock();
}

void ui_ask_resume(void)
{
	lock();
	if (ask.overlay) lv_obj_remove_flag(ask.overlay, LV_OBJ_FLAG_HIDDEN);
	unlock();
}

void ui_ask_close(const char *id)
{
	lock();
	if (ask.id[0] && (!id || strcmp(ask.id, id) == 0)) ask_destroy();
	unlock();
}

bool ui_ask_open(void) { return ask.id[0] != 0; }

/* ---------- init ---------- */

void ui_init(int brightness)
{
	bsp_display_start();
	bright = brightness;
	lock();
	f_small = ttf(false, 18, &lv_font_montserrat_20);
	f_body = ttf(false, 22, &lv_font_montserrat_20);
	f_key = ttf(false, 24, &lv_font_montserrat_20);
	f_title = ttf(true, 28, &lv_font_montserrat_28);
	f_big = ttf(true, 40, &lv_font_montserrat_40);
	build_chat();
	lv_timer_create(idle_timer_cb, 500, NULL);
	unlock();
	ui_status(NULL, "Yena pin", "Starting", true, NULL, 0, NULL, 0);
	apply_brightness();
}
