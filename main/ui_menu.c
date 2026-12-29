/* The settings, their page on the home, the emotions' test page, the confirmation. */
#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "ui_int.h"

static void bright_cb(lv_event_t *e)
{
	lv_obj_t *sl = lv_event_get_target_obj(e);
	app_post(EV_UI_BRIGHTNESS, lv_slider_get_value(sl), NULL);
}

static void volume_cb(lv_event_t *e)
{
	lv_obj_t *sl = lv_event_get_target_obj(e);
	app_post(EV_UI_VOLUME, lv_slider_get_value(sl), NULL);
}

static const int OFF_S[] = {30, 60, 90, 180, 600};
static const char *const OFF_LABEL[] = {"30s", "1m", "90s", "3m", "10m"};
#define OFF_N ((int)(sizeof(OFF_S) / sizeof(OFF_S[0])))

static void light_pick(lv_obj_t *b)
{
	lv_obj_t *row = lv_obj_get_parent(b);
	for (uint32_t i = 0; i < lv_obj_get_child_count(row); i++) {
		lv_obj_t *c = lv_obj_get_child(row, i);
		lv_obj_set_style_bg_color(c, lv_color_hex(c == b ? C_USER : C_FAINT), 0);
	}
}

static void off_cb(lv_event_t *e)
{
	light_pick(lv_event_get_target_obj(e));
	app_post(EV_UI_SCREEN_OFF, OFF_S[(intptr_t)lv_event_get_user_data(e)], NULL);
}

/* A row of choice buttons under a title (light_pick lights the tapped one). */
static lv_obj_t *choice_row(lv_obj_t *list, const char *title)
{
	u_label(list, title, u_f_small, C_DIM, 0);
	lv_obj_t *row = lv_obj_create(list);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(row, 6, 0);
	lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
	return row;
}

/* "Screen off after": one button per time. */
static void screen_off_row(lv_obj_t *list, int screen_off)
{
	lv_obj_t *row = choice_row(list, "Screen off after");
	int pick = OFF_N - 1;
	for (int i = OFF_N - 1; i >= 0; i--)
		if (screen_off <= OFF_S[i]) pick = i;
	for (int i = 0; i < OFF_N; i++) {
		lv_obj_t *b = u_button(row, OFF_LABEL[i], 56, 48, i == pick ? C_USER : C_FAINT, C_TEXT);
		lv_obj_add_event_cb(b, off_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
	}
}

static void debug_cb(lv_event_t *e)
{
	lv_obj_t *b = lv_event_get_target_obj(e);
	bool on = !u_debug;
	lv_obj_set_style_bg_color(b, lv_color_hex(on ? 0x0B2A14 : C_FAINT), 0);
	lv_obj_t *l = lv_obj_get_child(b, 0);
	lv_label_set_text(l, on ? "Debug mode: on" : "Debug mode: off");
	lv_obj_set_style_text_color(l, lv_color_hex(on ? C_TERM : C_TEXT), 0);
	app_post(EV_UI_DEBUG, on, NULL);
}

static const int FPS_S[] = {4, 12, 16, 20, 24, 30, 40};
#define FPS_N ((int)(sizeof(FPS_S) / sizeof(FPS_S[0])))

static void fps_cb(lv_event_t *e)
{
	light_pick(lv_event_get_target_obj(e));
	app_post(EV_UI_FPS, FPS_S[(intptr_t)lv_event_get_user_data(e)], NULL);
}

/* "Frame rate": the fewer frames, the less the battery spends on the eyes and the props. */
static void fps_row(lv_obj_t *list, int fps)
{
	lv_obj_t *row = choice_row(list, "Frame rate");
	int pick = FPS_N - 1;
	for (int i = FPS_N - 1; i >= 0; i--)
		if (fps <= FPS_S[i]) pick = i;
	char t[4];
	for (int i = 0; i < FPS_N; i++) {
		snprintf(t, sizeof(t), "%d", FPS_S[i]);
		lv_obj_t *b = u_button(row, t, 40, 48, i == pick ? C_USER : C_FAINT, C_TEXT);
		lv_obj_add_event_cb(b, fps_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
	}
}

static void slider_row(lv_obj_t *list, const char *title, int min, int value, lv_event_cb_t cb)
{
	u_label(list, title, u_f_small, C_DIM, 0);
	lv_obj_t *sl = lv_slider_create(list);
	lv_obj_set_size(sl, 260, 18);
	lv_slider_set_range(sl, min, 100);
	lv_slider_set_value(sl, value, LV_ANIM_OFF);
	lv_obj_set_style_bg_color(sl, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(sl, lv_color_hex(C_ACCENT), LV_PART_KNOB);
	lv_obj_add_event_cb(sl, cb, LV_EVENT_RELEASED, NULL);
}

void ui_menu(const char *fw, int brightness, int volume, int screen_off, int fps)
{
	char buf[64];
	u_lock();
	lv_obj_t *s = u_new_screen();
	lv_obj_t *list = u_round_list(s);
	u_label(list, "Settings", u_f_small, C_DIM, 0);
	u_menu_button(list, LV_SYMBOL_EDIT "  New chat", MENU_NEW_CHAT, 300, C_FAINT, C_TEXT);
	u_menu_button(list, LV_SYMBOL_EYE_OPEN "  Emotions", MENU_EMOTIONS, 300, C_FAINT, C_TEXT);
	slider_row(list, "Brightness", 5, brightness, bright_cb);
	if (u_voice_on) slider_row(list, "Volume", 0, volume, volume_cb);
	screen_off_row(list, screen_off);
	fps_row(list, fps);
	lv_obj_t *db = u_button(list, u_debug ? "Debug mode: on" : "Debug mode: off", 300, 60, u_debug ? 0x0B2A14 : C_FAINT, u_debug ? C_TERM : C_TEXT);
	lv_obj_add_event_cb(db, debug_cb, LV_EVENT_CLICKED, NULL);
	u_menu_button(list, LV_SYMBOL_REFRESH "  Pair again", MENU_PAIR, 300, C_FAINT, C_TEXT);
	u_menu_button(list, LV_SYMBOL_TRASH "  Forget pairing", MENU_FORGET, 300, C_FAINT, C_BAD);
	if (u_bat.known) {
		snprintf(buf, sizeof(buf), "Battery %d%%%s", u_bat.percent, u_bat.charging ? ", charging" : u_bat.power ? ", on power" : "");
		u_label(list, buf, u_f_small, C_DIM, 0);
	}
	snprintf(buf, sizeof(buf), "yenapin %s", fw);
	u_label(list, buf, u_f_small, C_DIM, 0);
	u_load(s, EYES_TOP);
	u_unlock();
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
	u_lock();
	lv_obj_t *s = u_new_screen();
	lv_obj_t *list = u_round_list(s);
	u_label(list, "Emotions", u_f_small, C_DIM, 0);
	const char *names[EYES_MAX];
	int n = eyes_names(names, EYES_MAX);
	const char *now = eyes_current();
	for (int i = 0; i < n; i++) {
		lv_obj_t *b = u_button(list, names[i], 260, 56, strcmp(names[i], now) == 0 ? C_USER : C_FAINT, C_TEXT);
		lv_obj_add_event_cb(b, emotion_cb, LV_EVENT_CLICKED, NULL);
	}
	u_label(list, "Edit them in Yena: /pin/eyes", u_f_small, C_DIM, 280);
	u_load(s, EYES_TOP);
	u_unlock();
}

bool ui_eyes_play(const char *name)
{
	u_lock();
	bool ok = eyes_play(name);
	u_unlock();
	return ok;
}

bool ui_eyes_define(const cJSON *json)
{
	u_lock();
	bool ok = eyes_define(json);
	u_unlock();
	return ok;
}

void ui_eyes_keep(const cJSON *names)
{
	u_lock();
	eyes_keep_only(names);
	u_unlock();
}

/* ---------- confirm ---------- */

lv_obj_t *u_confirm_obj;

static void confirm_cb(lv_event_t *e)
{
	int v = (int)(intptr_t)lv_event_get_user_data(e);
	if (u_confirm_obj) {
		lv_obj_delete_async(u_confirm_obj);
		u_confirm_obj = NULL;
	}
	if (v >= 0) app_post(EV_UI_CONFIRM, v, NULL);
}

void ui_confirm(confirm_t what, const char *question, const char *yes)
{
	u_lock();
	if (u_confirm_obj) lv_obj_delete(u_confirm_obj);
	u_confirm_obj = lv_obj_create(lv_layer_top());
	lv_obj_set_size(u_confirm_obj, SCR, SCR);
	lv_obj_set_style_radius(u_confirm_obj, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_bg_color(u_confirm_obj, lv_color_hex(C_BG), 0);
	lv_obj_set_style_bg_opa(u_confirm_obj, LV_OPA_COVER, 0);
	lv_obj_set_style_border_width(u_confirm_obj, 0, 0);
	lv_obj_remove_flag(u_confirm_obj, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_t *q = u_label(u_confirm_obj, question, u_f_title, C_TEXT, 320);
	lv_obj_align(q, LV_ALIGN_TOP_MID, 0, TOP + 10);
	lv_obj_t *no = u_button(u_confirm_obj, "Cancel", 140, 64, C_FAINT, C_TEXT);
	lv_obj_align(no, LV_ALIGN_CENTER, -78, 100);
	lv_obj_add_event_cb(no, confirm_cb, LV_EVENT_CLICKED, (void *)(intptr_t)-1);
	lv_obj_t *ok = u_button(u_confirm_obj, yes, 140, 64, C_ACCENT, C_BG);
	lv_obj_align(ok, LV_ALIGN_CENTER, 78, 100);
	lv_obj_add_event_cb(ok, confirm_cb, LV_EVENT_CLICKED, (void *)(intptr_t)what);
	u_unlock();
}

/* ---------- the home's settings page ---------- */

/* A chunky cartoon gear in warm yellow plastic (the accent's colour), with a hole. */
static const prop_paint_t GEAR_PAINT = {0x3A1E00, 0xFFC233, 0xE58A10, 0x9A5006, 0xFFF6CF};
#define GEAR_SIZE 264

static void set_open_cb(lv_event_t *e)
{
	(void)e;
	u_dive_into(MENU_OPEN);
}

void u_build_settings_page(void)
{
	u_set_page = lv_obj_create(u_home_obj);
	lv_obj_remove_style_all(u_set_page);
	lv_obj_set_size(u_set_page, SCR, SCR);
	lv_obj_remove_flag(u_set_page, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	prop_t *gear = prop_create(u_set_page, GEAR_SIZE, GEAR_SIZE, 34);
	if (gear) {
		prop_poly_t *sh = u_shapes3();
	if (!sh) return;
	prop_poly_t *line = &sh[0], *body = &sh[1], *glint = &sh[2];
	(void)glint;
		const float O = 6; /* outline */
		prop_gear(line, 0, 0, 112 + O, 80 + O, 6, 0.5f);
		prop_hole(line, 0, 0, 32 - O);
		prop_gear(body, 0, 0, 112, 80, 6, 0.5f);
		prop_hole(body, 0, 0, 32);
		/* a streak on the rim towards the light (top left) */
		prop_band(glint, 0, 0, 58, 6, 200, 250);
		prop_add_part(gear, line, body, glint, &GEAR_PAINT);
		prop_spin(gear, -0.6f);
		lv_obj_t *o = prop_obj(gear);
		lv_obj_align(o, LV_ALIGN_CENTER, 0, -10);
		lv_obj_add_event_cb(o, set_open_cb, LV_EVENT_CLICKED, NULL);
	}
	lv_obj_t *t = u_label(u_set_page, "Settings", u_f_title, C_TEXT, 0);
	lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 350);
	lv_obj_t *hint = u_label(u_set_page, "Tap to open", u_f_small, C_DIM, 0);
	lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 390);
	u_set_pan(u_pan);
}
