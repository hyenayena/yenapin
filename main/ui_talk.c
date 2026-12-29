/* Talking: the mood of the eyes, the short lines over everything. */
#include <string.h>
#include "lvgl.h"
#include "ui_int.h"

bool u_voice_on; /* yena has voice: the chat is only the eyes, talked with by the lower key (ui_voice) */
bool u_busy;     /* a talk is under way: the screen stays on */

/* ---------- talking ---------- */

static lv_obj_t *toast;
static lv_timer_t *toast_timer;
static const char *mood; /* what the talk is doing, as an emotion; NULL nothing */

/* With voice the eyes tell a trouble too, for as long as its words stay. */
static void show_mood(void) { eyes_mood(u_voice_on && toast ? "oops" : mood); }

static void toast_gone(lv_timer_t *t)
{
	(void)t;
	if (toast) lv_obj_delete(toast);
	toast = NULL;
	toast_timer = NULL; /* a timer of one run: LVGL deletes it */
	show_mood();
}

void ui_toast(const char *text)
{
	if (!text || !text[0]) return;
	u_lock();
	if (u_ota_on) {
		u_unlock();
		return;
	}
	if (toast_timer) lv_timer_delete(toast_timer);
	if (toast) lv_obj_delete(toast);
	toast = lv_label_create(lv_layer_top());
	lv_label_set_text(toast, text);
	lv_label_set_long_mode(toast, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_width(toast, 290);
	lv_obj_set_style_max_height(toast, 3 * lv_font_get_line_height(u_f_small) + 20, 0);
	lv_obj_set_style_text_font(toast, u_f_small, 0);
	lv_obj_set_style_text_color(toast, lv_color_hex(C_TEXT), 0);
	lv_obj_set_style_text_align(toast, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_bg_color(toast, lv_color_hex(C_FAINT), 0);
	lv_obj_set_style_bg_opa(toast, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(toast, 18, 0);
	lv_obj_set_style_pad_hor(toast, 14, 0);
	lv_obj_set_style_pad_ver(toast, 10, 0);
	lv_obj_remove_flag(toast, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_align(toast, LV_ALIGN_BOTTOM_MID, 0, ui_ask_open() ? -150 : -42); /* over the ask's buttons, not on them */
	toast_timer = lv_timer_create(toast_gone, 2500 + 40 * (uint32_t)strlen(text), NULL);
	lv_timer_set_repeat_count(toast_timer, 1);
	show_mood();
	u_unlock();
}

void ui_mood(const char *name)
{
	u_lock();
	mood = name;
	show_mood();
	u_unlock();
}

void ui_busy(bool on)
{
	u_lock();
	u_busy = on;
	u_unlock();
}

void ui_voice(bool on)
{
	u_lock();
	if (on != u_voice_on) {
		u_voice_on = on;
		if (on && lv_screen_active() == u_chat_scr) u_set_home(true);
		show_mood();
	}
	u_unlock();
}
