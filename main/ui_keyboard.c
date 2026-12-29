/* The keyboard and its text field. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "ui_int.h"

lv_obj_t *u_kb_scr;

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

enum { KB_LOWER, KB_UPPER, KB_UK_LOWER, KB_UK_UPPER, KB_NUM, KB_SYM, KB_LAYERS };

#define K_SHIFT LV_SYMBOL_UP
#define K_BACK LV_SYMBOL_BACKSPACE
#define K_NUM "123"
#define K_ABC "abc"
#define K_SYM "#+="
#define K_SPACE "space"
#define K_ENTER LV_SYMBOL_NEW_LINE
#define K_UK "Укр"
#define K_EN "Eng"

static const char *const map_r1[KB_LAYERS][13] = {
	{"q", "w", "e", "r", "t", "y", "u", "i", "o", "p", ""},
	{"Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", ""},
	{"й", "ц", "у", "к", "е", "н", "г", "ш", "щ", "з", "х", "ї", ""},
	{"Й", "Ц", "У", "К", "Е", "Н", "Г", "Ш", "Щ", "З", "Х", "Ї", ""},
	{"1", "2", "3", "4", "5", "6", "7", "8", "9", "0", ""},
	{"[", "]", "{", "}", "#", "%", "^", "*", "+", "=", ""},
};
static const char *const map_r2[KB_LAYERS][13] = {
	{"a", "s", "d", "f", "g", "h", "j", "k", "l", ""},
	{"A", "S", "D", "F", "G", "H", "J", "K", "L", ""},
	{"ф", "і", "в", "а", "п", "р", "о", "л", "д", "ж", "є", "ґ", ""},
	{"Ф", "І", "В", "А", "П", "Р", "О", "Л", "Д", "Ж", "Є", "Ґ", ""},
	{"-", "/", ":", ";", "(", ")", "$", "&", "@", ""},
	{"_", "\\", "|", "~", "<", ">", "`", "'", "\"", ""},
};
static const char *const map_r3[KB_LAYERS][13] = {
	{K_SHIFT, "z", "x", "c", "v", "b", "n", "m", K_BACK, ""},
	{K_SHIFT, "Z", "X", "C", "V", "B", "N", "M", K_BACK, ""},
	{K_SHIFT, "я", "ч", "с", "м", "и", "т", "ь", "б", "ю", K_BACK, ""},
	{K_SHIFT, "Я", "Ч", "С", "М", "И", "Т", "Ь", "Б", "Ю", K_BACK, ""},
	{K_SYM, ".", ",", "?", "!", "'", "\"", "#", K_BACK, ""},
	{K_NUM, ".", ",", "?", "!", "*", "%", "&", K_BACK, ""},
};
/* The last row: where a message is written it has a key for the other language. */
static const char *const map_en[] = {K_NUM, K_UK, ",", K_SPACE, ".", K_ENTER, ""};
static const char *const map_uk[] = {K_NUM, K_EN, ",", K_SPACE, "'", ".", K_ENTER, ""};
static const char *const map_en_only[] = {K_NUM, ",", K_SPACE, ".", K_ENTER, ""};
static const char *const map_abc[] = {K_ABC, ",", K_SPACE, ".", K_ENTER, ""};

static struct {
	lv_obj_t *ta, *rows[4], *preview, *preview_label;
	int layer;
	bool caps_once;
	bool multiline;
	text_purpose_t purpose;
} kb;
static bool kb_uk; /* messages are written in Ukrainian (ui_kb_uk) */

static bool is_key(const char *k, const char *what) { return strcmp(k, what) == 0; }

/* The letters of the language in use; passwords and addresses are Latin. */
static int kb_letters(void) { return kb.multiline && kb_uk ? KB_UK_LOWER : KB_LOWER; }

static void kb_apply_layer(void)
{
	bool uk = kb.layer == KB_UK_LOWER || kb.layer == KB_UK_UPPER;
	const char *const *last = kb.layer >= KB_NUM ? map_abc : uk ? map_uk : kb.multiline ? map_en : map_en_only;
	const char *const *maps[4] = {map_r1[kb.layer], map_r2[kb.layer], map_r3[kb.layer], last};
	/* Caps keep the key sizes even: 10, 9, 9 and 5 or 6 keys; the Ukrainian rows (12, 12, 11, 7) take all there is. */
	static const int caps[4] = {430, 400, 430, 400};
	for (int r = 0; r < 4; r++) {
		lv_obj_t *row = kb.rows[r];
		lv_obj_set_width(row, min_i(uk ? 448 : caps[r], fit_w(KB_ROWS_Y + r * (KB_ROW_H + KB_ROW_GAP), KB_ROW_H, KB_MARGIN)));
		lv_obj_set_style_pad_column(row, uk && r < 3 ? 3 : 4, 0);
		lv_buttonmatrix_set_map(row, maps[r]);
		lv_buttonmatrix_clear_button_ctrl_all(row, LV_BUTTONMATRIX_CTRL_CHECKED); /* a map of the same size keeps it */
		lv_buttonmatrix_set_button_ctrl_all(row, LV_BUTTONMATRIX_CTRL_CLICK_TRIG | LV_BUTTONMATRIX_CTRL_NO_REPEAT);
		if (r < 2) continue;
		for (int i = 0; maps[r][i][0]; i++) {
			const char *k = maps[r][i];
			int w = is_key(k, K_SPACE) ? 6 : is_key(k, K_SHIFT) || is_key(k, K_BACK) || is_key(k, K_ENTER) || strlen(k) > 2 ? 3 : 2;
			lv_buttonmatrix_set_button_width(row, i, w);
			if (is_key(k, K_BACK)) lv_buttonmatrix_clear_button_ctrl(row, i, LV_BUTTONMATRIX_CTRL_NO_REPEAT);
		}
	}
	if (kb.layer == KB_UPPER || kb.layer == KB_UK_UPPER) lv_buttonmatrix_set_button_ctrl(kb.rows[2], 0, LV_BUTTONMATRIX_CTRL_CHECKED);
}

void ui_kb_uk(bool on)
{
	u_lock();
	kb_uk = on;
	u_unlock();
}

static void kb_done(void)
{
	const char *text = lv_textarea_get_text(kb.ta);
	app_post(EV_UI_TEXT_DONE, kb.purpose, app_strdup(text));
}

static void kb_key(const char *k)
{
	if (strcmp(k, K_SHIFT) == 0) {
		/* each lower layer is followed by its upper one */
		bool upper = kb.layer == KB_UPPER || kb.layer == KB_UK_UPPER;
		kb.layer += upper ? -1 : 1;
		kb.caps_once = !upper;
		kb_apply_layer();
	} else if (strcmp(k, K_NUM) == 0) {
		kb.layer = KB_NUM;
		kb_apply_layer();
	} else if (strcmp(k, K_ABC) == 0) {
		kb.layer = kb_letters();
		kb_apply_layer();
	} else if (strcmp(k, K_UK) == 0 || strcmp(k, K_EN) == 0) {
		kb_uk = !kb_uk;
		kb.caps_once = false;
		kb.layer = kb_letters();
		kb_apply_layer();
		app_post(EV_UI_KB_UK, kb_uk, NULL);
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
			kb.layer = kb_letters();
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

void u_kb_cancel(void) { app_post(EV_UI_TEXT_CANCEL, kb.purpose, NULL); }
static void kb_cancel_cb(lv_event_t *e) { u_kb_cancel(); }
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
	lv_obj_set_style_text_font(bm, u_f_key, LV_PART_ITEMS);
	lv_obj_set_style_radius(bm, 10, LV_PART_ITEMS);
	lv_obj_set_style_shadow_width(bm, 0, LV_PART_ITEMS);
	lv_obj_set_style_border_width(bm, 0, LV_PART_ITEMS);
	lv_obj_add_event_cb(bm, kb_row_cb, LV_EVENT_ALL, NULL);
	return bm;
}

void ui_text(text_purpose_t purpose, const char *title, const char *initial, bool password)
{
	u_lock();
	lv_obj_t *s = u_new_screen();
	kb.purpose = purpose;
	kb.multiline = purpose == TEXT_MESSAGE || purpose == TEXT_ANSWER;
	kb.layer = kb_letters();
	kb.caps_once = false;

	if (!kb.multiline) {
		lv_obj_t *t = u_label(s, title, u_f_small, C_DIM, 0);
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
	lv_obj_set_style_text_font(kb.ta, u_f_body, 0);
	lv_textarea_set_one_line(kb.ta, !kb.multiline);
	lv_textarea_set_max_length(kb.ta, kb.multiline ? 2000 : 128);
	lv_textarea_set_password_mode(kb.ta, password);
	lv_textarea_set_password_show_time(kb.ta, 900);
	lv_textarea_set_text(kb.ta, initial ? initial : "");
	if (kb.multiline) lv_textarea_set_placeholder_text(kb.ta, title);
	lv_obj_set_style_text_color(kb.ta, lv_color_hex(C_DIM), LV_PART_TEXTAREA_PLACEHOLDER);
	lv_obj_add_state(kb.ta, LV_STATE_FOCUSED);
	if (password) {
		lv_obj_t *eye = u_button(s, LV_SYMBOL_EYE_OPEN, eye_w, ta_h, C_FAINT, C_DIM);
		lv_obj_align_to(eye, kb.ta, LV_ALIGN_OUT_RIGHT_MID, 6, 0);
		lv_obj_add_event_cb(eye, kb_reveal_cb, LV_EVENT_CLICKED, NULL);
	}

	for (int r = 0; r < 4; r++) kb.rows[r] = kb_row(s, KB_ROWS_Y + r * (KB_ROW_H + KB_ROW_GAP), 400);
	kb_apply_layer();

	const int act_y = KB_ROWS_Y + 4 * (KB_ROW_H + KB_ROW_GAP) + 2;
	const int act_w = (fit_w(act_y, KB_ACT_H, KB_MARGIN + 4) - 10) / 2;
	lv_obj_t *cancel = u_button(s, "Cancel", act_w, KB_ACT_H, C_FAINT, C_TEXT);
	lv_obj_align(cancel, LV_ALIGN_TOP_MID, -(act_w + 10) / 2, act_y);
	lv_obj_add_event_cb(cancel, kb_cancel_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_t *ok = u_button(s, purpose == TEXT_MESSAGE ? "Send" : "OK", act_w, KB_ACT_H, C_ACCENT, C_BG);
	lv_obj_align(ok, LV_ALIGN_TOP_MID, (act_w + 10) / 2, act_y);
	lv_obj_add_event_cb(ok, kb_ok_cb, LV_EVENT_CLICKED, NULL);

	kb.preview = lv_obj_create(s);
	lv_obj_set_size(kb.preview, 96, 96);
	lv_obj_set_style_radius(kb.preview, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_bg_color(kb.preview, lv_color_hex(C_ACCENT), 0);
	lv_obj_set_style_border_width(kb.preview, 0, 0);
	lv_obj_remove_flag(kb.preview, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_align(kb.preview, LV_ALIGN_TOP_MID, 0, 50);
	kb.preview_label = u_label(kb.preview, "", u_f_big, C_BG, 0);
	lv_obj_center(kb.preview_label);
	lv_obj_add_flag(kb.preview, LV_OBJ_FLAG_HIDDEN);

	u_kb_scr = s;
	u_load(s, EYES_MINI);
	u_unlock();
}
