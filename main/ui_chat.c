/* The chat screen. */
#include "lvgl.h"
#include "ui_int.h"

lv_obj_t *u_chat_scr;
static lv_obj_t *chat_list, *chat_live, *chat_act, *chat_title, *chat_dot, *chat_ring, *chat_stop;

/* ---------- chat ---------- */

static void compose_cb(lv_event_t *e) { app_post(EV_UI_COMPOSE, 0, NULL); }
static void stop_cb(lv_event_t *e) { app_post(EV_UI_STOP, 0, NULL); }

static lv_obj_t *round_button(lv_obj_t *parent, const char *sym, int d, uint32_t bg, uint32_t fg, const lv_font_t *font)
{
	lv_obj_t *b = u_button(parent, sym, d, d, bg, fg);
	lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_text_font(lv_obj_get_child(b, 0), font, 0);
	return b;
}

/* The opaque band at the bottom of the chat, behind the buttons. */
#define CHAT_BAND 136

void u_build_chat(void)
{
	u_chat_scr = u_new_screen();

	/* The list ends where the opaque band with the buttons starts: what scrolls under the band is never seen, and a
	 * list over the whole screen made every scroll frame draw and send those rows too. */
	chat_list = lv_obj_create(u_chat_scr);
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

	chat_live = u_label(chat_list, "", u_f_body, C_DIM, 0);
	lv_obj_set_width(chat_live, lv_pct(100));
	lv_label_set_long_mode(chat_live, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_add_flag(chat_live, LV_OBJ_FLAG_HIDDEN);

	chat_title = u_label(u_chat_scr, "Yena", u_f_small, C_DIM, 0);
	lv_obj_set_width(chat_title, 220);
	lv_label_set_long_mode(chat_title, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_style_text_align(chat_title, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_align(chat_title, LV_ALIGN_TOP_MID, 0, TOP);

	chat_dot = lv_obj_create(u_chat_scr);
	lv_obj_set_size(chat_dot, 10, 10);
	lv_obj_set_style_radius(chat_dot, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_border_width(chat_dot, 0, 0);
	lv_obj_set_style_bg_color(chat_dot, lv_color_hex(C_BAD), 0);
	lv_obj_align(chat_dot, LV_ALIGN_TOP_MID, -(BAT_W / 2 + 18), 21);
	u_build_battery(u_chat_scr);

	lv_obj_t *fade = lv_obj_create(u_chat_scr);
	lv_obj_remove_style_all(fade);
	lv_obj_set_size(fade, SCR, CHAT_BAND);
	lv_obj_align(fade, LV_ALIGN_BOTTOM_MID, 0, 0);
	lv_obj_set_style_bg_color(fade, lv_color_hex(C_BG), 0);
	lv_obj_set_style_bg_opa(fade, LV_OPA_COVER, 0);
	lv_obj_remove_flag(fade, LV_OBJ_FLAG_CLICKABLE);

	chat_act = u_label(u_chat_scr, "", u_f_small, C_DIM, 0);
	lv_obj_set_width(chat_act, 300);
	lv_label_set_long_mode(chat_act, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_style_text_align(chat_act, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_align(chat_act, LV_ALIGN_BOTTOM_MID, 0, -124);

	lv_obj_t *compose = round_button(u_chat_scr, LV_SYMBOL_EDIT, 88, C_ACCENT, C_BG, &lv_font_montserrat_28);
	lv_obj_align(compose, LV_ALIGN_BOTTOM_MID, 0, -24);
	lv_obj_add_event_cb(compose, compose_cb, LV_EVENT_CLICKED, NULL);

	chat_stop = round_button(u_chat_scr, LV_SYMBOL_STOP, 58, C_FAINT, C_BAD, &lv_font_montserrat_20);
	lv_obj_align(chat_stop, LV_ALIGN_BOTTOM_MID, 104, -36);
	lv_obj_add_event_cb(chat_stop, stop_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_add_flag(chat_stop, LV_OBJ_FLAG_HIDDEN);

	chat_ring = lv_spinner_create(u_chat_scr);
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
	u_lock();
	u_load(u_chat_scr, EYES_TOP);
	u_unlock();
}

bool ui_chat_visible(void) { return lv_screen_active() == u_chat_scr; }

void ui_chat_clear(void)
{
	u_lock();
	while (lv_obj_get_child_count(chat_list) > 1) lv_obj_delete(lv_obj_get_child(chat_list, 0));
	lv_obj_add_flag(chat_live, LV_OBJ_FLAG_HIDDEN);
	lv_label_set_text(chat_act, "");
	u_unlock();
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
	u_lock();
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
	u_unlock();
}

void ui_chat_delta(const char *text)
{
	u_lock();
	if (text && text[0]) {
		bool follow = at_end();
		lv_label_set_text(chat_live, text);
		lv_obj_remove_flag(chat_live, LV_OBJ_FLAG_HIDDEN);
		if (follow) scroll_end(LV_ANIM_OFF);
	} else {
		lv_obj_add_flag(chat_live, LV_OBJ_FLAG_HIDDEN);
	}
	u_unlock();
}

void ui_chat_activity(const char *text)
{
	u_lock();
	lv_label_set_text(chat_act, text ? text : "");
	u_unlock();
}

void ui_chat_state(chat_state_t state, const char *title, bool online)
{
	u_lock();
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
	u_unlock();
}
