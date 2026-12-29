/* The home: the eyes and its pages one under the other, what lies under them, connecting. */
#include "lvgl.h"
#include "src/core/lv_obj_private.h" /* a screen's flags (hide_under_home) */
#include "ui_int.h"

lv_obj_t *u_conn_scr; /* empty: nothing under the home while the pin connects (ui_connect) */
static eyes_layout_t screen_eyes = EYES_TOP;

lv_obj_t *u_home_obj; /* the home: big eyes over everything, until the button */
bool u_home;

/* While the home is up, the screen under it (the chat, a menu) is hidden: LVGL drew all of it in every frame, under
 * the home's own black, which made each frame of a page turn paint the whole screen twice and more. The black is the
 * bottom layer's, once. */
static lv_obj_t *hidden_scr;

static void hidden_gone(lv_event_t *e)
{
	if (lv_event_get_target_obj(e) == hidden_scr) hidden_scr = NULL;
}

static void hide_under_home(void)
{
	lv_obj_t *want = u_home ? lv_screen_active() : NULL;
	if (hidden_scr == want) return;
	/* HIDDEN: not drawn, and nothing on it (the chat's spinning ring, a spinner) asks for a redraw meanwhile (an
	 * opacity of 0 skipped the drawing, but a moving thing on it still made LVGL draw its area, the whole screen
	 * for the ring, every frame). lv_obj_remove_flag cannot take it off a screen (it marks the parent's layout, and
	 * a screen has none): it comes off by hand. */
	if (hidden_scr) {
		lv_obj_remove_event_cb(hidden_scr, hidden_gone);
		hidden_scr->flags &= ~LV_OBJ_FLAG_HIDDEN;
		lv_obj_mark_layout_as_dirty(hidden_scr);
		lv_obj_invalidate(hidden_scr);
	}
	hidden_scr = want;
	if (want) {
		lv_obj_add_flag(want, LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_event_cb(want, hidden_gone, LV_EVENT_DELETE, NULL);
	}
}

static void conn_left(bool chat);

/* Shows a screen at once: no fade (a screen fading in shows what is under it). */
void u_load(lv_obj_t *scr, eyes_layout_t eyes)
{
	screen_eyes = eyes;
	eyes_layout(u_want_layout());
	lv_obj_t *old = lv_screen_active();
	lv_anim_delete(scr, NULL);
	lv_obj_set_style_translate_x(scr, 0, 0);
	lv_obj_set_style_opa(scr, LV_OPA_COVER, 0);
	if (old == scr) {
		if (u_voice_on && !u_home && scr == u_chat_scr) u_set_home(true);
		return;
	}
	lv_screen_load(scr);
	hide_under_home();
	if (old && old != u_chat_scr && old != u_conn_scr) lv_obj_delete_async(old);
	if (u_dive_waiting) u_dive_reveal();
	if (scr != u_conn_scr) conn_left(scr == u_chat_scr);
	if (u_voice_on && !u_home && scr == u_chat_scr) u_set_home(true);
}

/* ---------- the home: only the eyes ---------- */

/* The home's pages, one under the other: the eyes, Wi-Fi (a big logo; a tap opens the networks), the link to yena (a
 * paw; a tap opens the server's address), the battery, the settings (a gear; a tap opens them), the updates. A swipe up or down moves them all, the eyes with the page. pan: 0 on the eyes, -SCR * i on
 * page i. */
lv_obj_t *u_wifi_page, *u_wifi_name, *u_bat_page, *u_set_page;
lv_obj_t *u_upd_page, *u_yena_page, *u_yena_text;
lv_timer_t *u_wifi_pulse, *u_yena_pulse;
int u_conn_page = HOME_WIFI; /* the page of what the pin connects to now */
bool u_conn_auto;            /* the home stands on it by itself (nobody turned the page): it moves on by itself too */
static lv_timer_t *conn_timer;
int u_wifi_st = -1, u_wifi_step;
int u_pan;

int u_fps_lock = 30; /* ui_fps() */
bool u_dragging;     /* a finger moves the home's pages */

/* The screen's refresh: held to the frame rate, at full speed while a page turns (a swipe must follow the finger). */
static void refr_fast(bool fast)
{
	static int set = -1;
	int ms = fast ? LV_DEF_REFR_PERIOD : LV_MAX(LV_DEF_REFR_PERIOD, 1000 / u_fps_lock);
	if (ms == set) return;
	lv_display_t *d = lv_display_get_default();
	lv_timer_t *rt = d ? lv_display_get_refr_timer(d) : NULL;
	if (!rt) return;
	lv_timer_set_period(rt, ms);
	set = ms;
}

void u_set_pan(int v)
{
	u_pan = v;
	if (u_wifi_page) lv_obj_set_style_translate_y(u_wifi_page, SCR + v, 0);
	if (u_yena_page) lv_obj_set_style_translate_y(u_yena_page, 2 * SCR + v, 0);
	if (u_bat_page) lv_obj_set_style_translate_y(u_bat_page, 3 * SCR + v, 0);
	if (u_set_page) lv_obj_set_style_translate_y(u_set_page, 4 * SCR + v, 0);
	if (u_upd_page) lv_obj_set_style_translate_y(u_upd_page, 5 * SCR + v, 0);
	eyes_pan(v);
	/* between pages the props only move with them, and the screen keeps up with the finger whatever the frame rate */
	bool turning = v % SCR != 0 || u_dragging;
	prop_hold(turning);
	refr_fast(turning);
}

void u_pan_exec(void *o, int32_t v)
{
	(void)o;
	u_set_pan(v);
}

void u_pan_to(int to)
{
	if (!u_wifi_page) return;
	lv_anim_delete(u_wifi_page, u_pan_exec);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, u_wifi_page);
	lv_anim_set_exec_cb(&a, u_pan_exec);
	lv_anim_set_values(&a, u_pan, to);
	lv_anim_set_duration(&a, 280);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_start(&a);
}

/* Back on the eyes at once (the home closes or the screen goes dark). */
void u_pan_reset(void)
{
	if (u_wifi_page) lv_anim_delete(u_wifi_page, u_pan_exec);
	u_conn_auto = false;
	u_set_pan(0);
}

void u_set_home(bool on)
{
	/* something else came while the screen faded for the eyes: it stays, in full light */
	if (u_turning) {
		u_turning = false;
		u_fade_to(FADE_FULL, FADE_TURN_MS, NULL);
	}
	u_home = on;
	u_box_reset();
	u_pan_reset();
	if (u_home_obj) {
		if (on) lv_obj_remove_flag(u_home_obj, LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(u_home_obj, LV_OBJ_FLAG_HIDDEN);
	}
	hide_under_home();
	eyes_layout(u_want_layout());
}

void ui_home(bool on)
{
	u_lock();
	u_set_home(on);
	u_unlock();
}

bool ui_home_active(void) { return u_home; }

static void turn_dark_cb(lv_anim_t *a)
{
	(void)a;
	u_turning = false;
	u_set_home(true);
	eyes_show();
	u_fade_to(FADE_FULL, FADE_EYES_MS, NULL);
}

/* The key: what is on the screen fades into the dark and the eyes come out of it, already big and in their place. */
void u_turn_to_eyes(void)
{
	u_turning = true;
	u_fade_to(0, FADE_TURN_MS, turn_dark_cb);
}

/* ---------- connecting: the home's own pages ---------- */

#define CONN_LINGER_MS 1200 /* the paw all lit is seen before the chat comes */

void ui_connect(home_page_t page, bool show)
{
	u_lock();
	if (conn_timer) lv_timer_delete(conn_timer);
	conn_timer = NULL;
	bool follow = show || !u_home || u_conn_auto, turn = u_home;
	u_load(u_conn_scr, EYES_TOP);
	if (!u_home) u_set_home(true);
	u_conn_page = page;
	if (follow) {
		if (turn) u_pan_to(-SCR * page);
		else u_set_pan(-SCR * page);
		u_conn_auto = true;
	}
	u_unlock();
}

static void conn_over_cb(lv_timer_t *t)
{
	(void)t;
	conn_timer = NULL;
	if (!u_home || !u_conn_auto) return;
	u_conn_auto = false;
	if (u_voice_on) u_pan_to(0);
	else u_set_home(false);
}

/* Another screen came while the home stood on the page of the connection: the chat in a moment, the rest at once. */
static void conn_left(bool chat)
{
	if (!u_home || !u_conn_auto) return;
	if (!chat) {
		u_set_home(false);
	} else if (!conn_timer) {
		conn_timer = lv_timer_create(conn_over_cb, CONN_LINGER_MS, NULL);
		lv_timer_set_repeat_count(conn_timer, 1);
	}
}

void ui_fps(int fps)
{
	fps = LV_CLAMP(1, fps, 40);
	u_lock();
	eyes_fps(fps);
	prop_fps(fps);
	/* the screen is redrawn no more often either (but for the home's page turns) */
	u_fps_lock = fps;
	refr_fast(u_pan % SCR != 0);
	u_unlock();
}

/* Where the eyes go now: small over an open ask, big on the home, else where the screen wants them. */
eyes_layout_t u_want_layout(void)
{
	if (u_ask_shown()) return EYES_MINI;
	if (u_home) return EYES_FULL;
	return screen_eyes;
}

/* Something on screen waits for the user: an ask, a confirmation, the keyboard or an update. */
bool u_waiting(void)
{
	lv_obj_t *act = lv_screen_active();
	return ui_ask_open() || u_confirm_obj || act == u_kb_scr || u_ota_on;
}
