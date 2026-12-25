#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "src/core/lv_obj_private.h" /* a screen's flags (hide_under_home) */
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "esp_log.h"
#include "app.h"
#include "esp_heap_caps.h"
#include "ui.h"
#include "emoji.h"
#include "eyes.h"
#include "prop.h"
#include "perf.h"
#include "esp_timer.h"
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
static bool sleep_fade = false; /* how the pin falls asleep: the screen fades (else the character walks off) */
#define FADE_FULL 256
#define FADE_TURN_MS 260  /* a screen into the dark, before the eyes */
#define FADE_EYES_MS 600  /* the eyes out of the dark */
#define FADE_SLEEP_MS 1200 /* into the sleep */
static int32_t fade = FADE_FULL; /* the light of the screen now, of what is set */
static bool turning; /* the screen fades, the eyes come after it (turn_to_eyes) */
static bool lit = false; /* the first frame is on the panel: until then it stays dark (no flash of what it held) */

static lv_obj_t *chat_scr, *chat_list, *chat_live, *chat_act, *chat_title, *chat_dot, *chat_ring, *chat_stop;
static lv_obj_t *kb_scr;
static lv_obj_t *conn_scr; /* empty: nothing under the home while the pin connects (ui_connect) */
static eyes_layout_t screen_eyes = EYES_TOP;
static lv_style_t st_anim;

static lv_obj_t *home_obj; /* the home: big eyes over everything, until the button */
static bool home;
static bool voice_on; /* yena has voice: the chat is only the eyes, talked with by the lower key (ui_voice) */
static bool busy;     /* a talk is under way: the screen stays on */
static bool ota_on; /* an update runs: no input, nothing else drawn (ui_ota) */
static eyes_layout_t want_layout(void);
static bool waiting(void);

/* Content of a screen starts below the eyes. */
#define TOP (EYES_TOP_BOTTOM + 4)

/* The display lock, fairly. LVGL's task holds it through every pass of its timers and lets it go for a moment in
 * between: while something moved on every frame (the update box shaking) the app's task, waiting on the other core,
 * did not get in for 16 s (yena's answer reached the box after it had given up). A task waiting from the other core
 * counts itself here, and LVGL's task, between its timers (lock_yield), lets it have the lock first. */
static volatile int lock_waiters;

static void lock(void)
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
static void unlock(void) { bsp_display_unlock(); }

/* An LVGL timer, so between the others: nothing of LVGL is half done here. */
static void lock_yield(lv_timer_t *t)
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
	lv_obj_t *want = home ? lv_screen_active() : NULL;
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

static bool dive_waiting; /* the screen went dark for a screen to come (dive_into) */
static void dive_reveal(void);
static void set_home(bool on);
static void conn_left(bool chat);

/* Shows a screen at once: no fade (a screen fading in shows what is under it). */
static void load(lv_obj_t *scr, eyes_layout_t eyes)
{
	screen_eyes = eyes;
	eyes_layout(want_layout());
	lv_obj_t *old = lv_screen_active();
	lv_anim_delete(scr, NULL);
	lv_obj_set_style_translate_x(scr, 0, 0);
	lv_obj_set_style_opa(scr, LV_OPA_COVER, 0);
	if (old == scr) {
		if (voice_on && !home && scr == chat_scr) set_home(true);
		return;
	}
	lv_screen_load(scr);
	hide_under_home();
	if (old && old != chat_scr && old != conn_scr) lv_obj_delete_async(old);
	if (dive_waiting) dive_reveal();
	if (scr != conn_scr) conn_left(scr == chat_scr);
	if (voice_on && !home && scr == chat_scr) set_home(true);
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
static void apply_brightness(void)
{
	/* squared: even steps to the eye (light itself in even steps seems to jump near the dark) */
	int v = (bright * fade * fade + FADE_FULL * FADE_FULL - 1) / (FADE_FULL * FADE_FULL);
	bsp_display_brightness_set(dimmed || !lit ? 0 : v);
}

static void fade_exec(void *var, int32_t v)
{
	(void)var;
	fade = v;
	apply_brightness();
}

/* The whole screen glides to a level of light: 0 dark, FADE_FULL as bright as set; then done (may be NULL). */
static void fade_to(int level, int ms, lv_anim_completed_cb_t done)
{
	lv_anim_delete(&fade, fade_exec);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &fade);
	lv_anim_set_exec_cb(&a, fade_exec);
	lv_anim_set_values(&a, fade, level);
	lv_anim_set_duration(&a, ms);
	if (done) lv_anim_set_completed_cb(&a, done);
	lv_anim_start(&a);
}

/* Full light at once, nothing pending. */
static void fade_stop(void)
{
	lv_anim_delete(&fade, fade_exec);
	fade = FADE_FULL;
	turning = false;
}

/* ---------- the home: only the eyes ---------- */

/* The home's pages, one under the other: the eyes, Wi-Fi (a big logo; a tap opens the networks), the link to yena (a
 * paw; a tap opens the server's address), the battery, the settings (a gear; a tap opens them), the updates. A swipe up or down moves them all, the eyes with the page. pan: 0 on the eyes, -SCR * i on
 * page i. */
#define PAGES 6 /* the eyes, Wi-Fi, yena, the battery, the settings, the updates */
static lv_obj_t *wifi_page, *wifi_name, *bat_page, *set_page;
static lv_obj_t *upd_page, *yena_page, *yena_text;
static void box_reset(void);
static void bat_page_update(void);
static lv_timer_t *wifi_pulse, *yena_pulse;
static int conn_page = HOME_WIFI; /* the page of what the pin connects to now */
static bool conn_auto;            /* the home stands on it by itself (nobody turned the page): it moves on by itself too */
static lv_timer_t *conn_timer;
static int wifi_st = -1, wifi_step;
static int pan;

static int fps_lock = 30; /* ui_fps() */
static bool dragging;     /* a finger moves the home's pages */

/* The screen's refresh: held to the frame rate, at full speed while a page turns (a swipe must follow the finger). */
static void refr_fast(bool fast)
{
	static int set = -1;
	int ms = fast ? LV_DEF_REFR_PERIOD : LV_MAX(LV_DEF_REFR_PERIOD, 1000 / fps_lock);
	if (ms == set) return;
	lv_display_t *d = lv_display_get_default();
	lv_timer_t *rt = d ? lv_display_get_refr_timer(d) : NULL;
	if (!rt) return;
	lv_timer_set_period(rt, ms);
	set = ms;
}

static void set_pan(int v)
{
	pan = v;
	if (wifi_page) lv_obj_set_style_translate_y(wifi_page, SCR + v, 0);
	if (yena_page) lv_obj_set_style_translate_y(yena_page, 2 * SCR + v, 0);
	if (bat_page) lv_obj_set_style_translate_y(bat_page, 3 * SCR + v, 0);
	if (set_page) lv_obj_set_style_translate_y(set_page, 4 * SCR + v, 0);
	if (upd_page) lv_obj_set_style_translate_y(upd_page, 5 * SCR + v, 0);
	eyes_pan(v);
	/* between pages the props only move with them, and the screen keeps up with the finger whatever the frame rate */
	bool turning = v % SCR != 0 || dragging;
	prop_hold(turning);
	refr_fast(turning);
}

static void pan_exec(void *o, int32_t v)
{
	(void)o;
	set_pan(v);
}

static void pan_to(int to)
{
	if (!wifi_page) return;
	lv_anim_delete(wifi_page, pan_exec);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, wifi_page);
	lv_anim_set_exec_cb(&a, pan_exec);
	lv_anim_set_values(&a, pan, to);
	lv_anim_set_duration(&a, 280);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_start(&a);
}

/* Back on the eyes at once (the home closes or the screen goes dark). */
static void pan_reset(void)
{
	if (wifi_page) lv_anim_delete(wifi_page, pan_exec);
	conn_auto = false;
	set_pan(0);
}

static void set_home(bool on)
{
	/* something else came while the screen faded for the eyes: it stays, in full light */
	if (turning) {
		turning = false;
		fade_to(FADE_FULL, FADE_TURN_MS, NULL);
	}
	home = on;
	box_reset();
	pan_reset();
	if (home_obj) {
		if (on) lv_obj_remove_flag(home_obj, LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(home_obj, LV_OBJ_FLAG_HIDDEN);
	}
	hide_under_home();
	eyes_layout(want_layout());
}

void ui_home(bool on)
{
	lock();
	set_home(on);
	unlock();
}

bool ui_home_active(void) { return home; }

static void turn_dark_cb(lv_anim_t *a)
{
	(void)a;
	turning = false;
	set_home(true);
	eyes_show();
	fade_to(FADE_FULL, FADE_EYES_MS, NULL);
}

/* The key: what is on the screen fades into the dark and the eyes come out of it, already big and in their place. */
static void turn_to_eyes(void)
{
	turning = true;
	fade_to(0, FADE_TURN_MS, turn_dark_cb);
}

/* ---------- connecting: the home's own pages ---------- */

#define CONN_LINGER_MS 1200 /* the paw all lit is seen before the chat comes */

void ui_connect(home_page_t page, bool show)
{
	lock();
	if (conn_timer) lv_timer_delete(conn_timer);
	conn_timer = NULL;
	bool follow = show || !home || conn_auto, turn = home;
	load(conn_scr, EYES_TOP);
	if (!home) set_home(true);
	conn_page = page;
	if (follow) {
		if (turn) pan_to(-SCR * page);
		else set_pan(-SCR * page);
		conn_auto = true;
	}
	unlock();
}

static void conn_over_cb(lv_timer_t *t)
{
	(void)t;
	conn_timer = NULL;
	if (!home || !conn_auto) return;
	conn_auto = false;
	if (voice_on) pan_to(0);
	else set_home(false);
}

/* Another screen came while the home stood on the page of the connection: the chat in a moment, the rest at once. */
static void conn_left(bool chat)
{
	if (!home || !conn_auto) return;
	if (!chat) {
		set_home(false);
	} else if (!conn_timer) {
		conn_timer = lv_timer_create(conn_over_cb, CONN_LINGER_MS, NULL);
		lv_timer_set_repeat_count(conn_timer, 1);
	}
}

#define HOME_AFTER_MS 60000
static uint32_t dark_after_ms = SCREEN_OFF_DEFAULT * 1000;
#define PAIR_LIT_MS (10u * 60 * 1000) /* yena takes a code for 10 minutes */
static bool pairing; /* a pairing code shows under the paw */

/* The screen lights up and the character comes back (also when it was only on its way out). */
static void wake(void)
{
	bool was_dark = dimmed;
	dimmed = false;
	leaving = false;
	eyes_pause(false);
	if (sleep_fade) {
		if (was_dark) eyes_show();
		else eyes_arrive(); /* it may be on its way out: the choice was made meanwhile */
		if (was_dark) fade = 0;
		fade_to(FADE_FULL, FADE_EYES_MS, NULL);
		return;
	}
	fade_stop();
	if (was_dark) apply_brightness();
	eyes_arrive();
}

/* ---------- where the time goes ---------- */

perf_t perf_refr, perf_eyes, perf_prop;
static int64_t refr_t0;

static lv_indev_read_cb_t touch_read;
static struct {
	bool down, edge, engaged, pager;
	int x0, y0, dx, base;
	int p0;       /* the home's pan when the finger came down */
	int ly;       /* the last point seen and when (ms), */
	uint32_t lt;
	float vy;     /* and the finger's speed along the page turn (px/ms, smoothed) */
	lv_obj_t *target;
} sw;
static int64_t touch_max_us;

/* ---------- debug mode ---------- */

#define C_TERM 0x33FF66 /* everything of the debug mode: green like an old terminal */
static bool debug;
static uint32_t frames;   /* the panel's frames since the counter last looked */
static lv_obj_t *fps_lbl; /* on the system layer, over everything */
static lv_timer_t *fps_timer;

static void fps_tick(lv_timer_t *t)
{
	(void)t;
	static int64_t since;
	int64_t now = esp_timer_get_time();
	if (since && fps_lbl) {
		float f = frames * 1e6f / (float)(now - since);
		lv_label_set_text_fmt(fps_lbl, "FPS %d", (int)(f + 0.5f));
	}
	frames = 0;
	since = now;
}

void ui_debug(bool on)
{
	lock();
	debug = on;
	if (on && !fps_lbl) {
		fps_lbl = lv_label_create(lv_layer_sys());
		lv_obj_set_style_text_font(fps_lbl, &lv_font_unscii_16, 0);
		lv_obj_set_style_text_color(fps_lbl, lv_color_hex(C_TERM), 0);
		lv_obj_set_style_bg_color(fps_lbl, lv_color_black(), 0);
		lv_obj_set_style_bg_opa(fps_lbl, LV_OPA_COVER, 0);
		lv_obj_set_style_pad_hor(fps_lbl, 4, 0);
		lv_obj_set_style_pad_ver(fps_lbl, 2, 0);
		lv_obj_remove_flag(fps_lbl, LV_OBJ_FLAG_CLICKABLE);
		lv_obj_align(fps_lbl, LV_ALIGN_TOP_MID, 0, 10);
		lv_label_set_text(fps_lbl, "FPS --");
		fps_timer = lv_timer_create(fps_tick, 1000, NULL);
	} else if (!on && fps_lbl) {
		lv_timer_delete(fps_timer);
		lv_obj_delete(fps_lbl);
		fps_lbl = NULL;
		fps_timer = NULL;
	}
	bat_page_update();
	unlock();
}

/* debug mode: where a frame's time goes, in waiting for the panel (the SPI still sending the last piece), in the
 * flush calls themselves, and the pixels sent */
static int64_t wait_us, wait_t0, flush_us, flush_t0, flush_px, flush_n;

static void flush_ev(lv_event_t *e)
{
	int64_t now = esp_timer_get_time();
	switch (lv_event_get_code(e)) {
	case LV_EVENT_FLUSH_WAIT_START: wait_t0 = now; break;
	case LV_EVENT_FLUSH_WAIT_FINISH: if (wait_t0) wait_us += now - wait_t0; wait_t0 = 0; break;
	case LV_EVENT_FLUSH_START: {
		flush_t0 = now;
		const lv_area_t *a = lv_event_get_param(e);
		if (a) flush_px += lv_area_get_size(a);
		flush_n++;
		break;
	}
	case LV_EVENT_FLUSH_FINISH: if (flush_t0) flush_us += now - flush_t0; flush_t0 = 0; break;
	default: break;
	}
}

static void refr_cb(lv_event_t *e)
{
	/* RENDER_START only when something is to be drawn (REFR_START comes every period) */
	if (lv_event_get_code(e) == LV_EVENT_RENDER_START) {
		if (!refr_t0) {
			refr_t0 = esp_timer_get_time();
			wait_us = flush_us = flush_px = flush_n = 0;
		}
	} else if (refr_t0) {
		int64_t now = esp_timer_get_time();
		perf_add(&perf_refr, now - refr_t0);
		frames++;
		/* debug mode: frames of a page turn that come late, and where the time went (in the log) */
		static int64_t last_ready;
		static uint64_t eyes_us0, prop_us0;
		if (perf_eyes.us < eyes_us0) eyes_us0 = 0;
		if (perf_prop.us < prop_us0) prop_us0 = 0;
		bool turning = sw.engaged || (pan % SCR) != 0;
		/* only the late ones: a line per frame cost the core time of its own */
		if (debug && turning && last_ready && now - last_ready > 1000LL * (1000 / fps_lock + 12))
			ESP_LOGW("jank", "gap %d ms: frame %d ms (wait %d, flush calls %d, %d px in %d), eyes %d ms, prop %d ms, touch %d ms, pan %d",
				(int)((now - last_ready) / 1000), (int)((now - refr_t0) / 1000), (int)(wait_us / 1000), (int)(flush_us / 1000),
				(int)flush_px, (int)flush_n, (int)((perf_eyes.us - eyes_us0) / 1000),
				(int)((perf_prop.us - prop_us0) / 1000), (int)(touch_max_us / 1000), pan);
		touch_max_us = 0;
		eyes_us0 = perf_eyes.us;
		prop_us0 = perf_prop.us;
		last_ready = now;
		refr_t0 = 0;
	}
}

static void perf_line(char *buf, size_t len, const char *name, perf_t *p, float sec)
{
	size_t n = strlen(buf);
	if (p->n) snprintf(buf + n, len - n, " %s %.1f/s %.1f ms", name, p->n / sec, p->us / 1000.0 / p->n);
	*p = (perf_t){0};
}

static void perf_log(void)
{
	static int64_t since;
	int64_t now = esp_timer_get_time();
	if (now - since < 5000000) return;
	float sec = (now - since) / 1e6f;
	since = now;
	if (!perf_refr.n && !perf_eyes.n && !perf_prop.n) return;
	char buf[160] = "";
	/* in debug mode only: a line on the console costs time of its own (and the jank log reads the counts) */
	if (!debug) return;
	perf_line(buf, sizeof buf, "panel", &perf_refr, sec);
	perf_line(buf, sizeof buf, "eyes", &perf_eyes, sec);
	perf_line(buf, sizeof buf, "prop", &perf_prop, sec);
	ESP_LOGI("perf", "%s", buf);
}

static void go_dark(void)
{
	leaving = false;
	dimmed = true;
	pan_reset(); /* it comes back on the eyes */
	eyes_pause(true);
	bsp_display_brightness_set(0);
	/* The app puts the pin to sleep now, unless something must keep running. */
	app_post(EV_UI_DARK, 0, NULL);
}

static void sleep_dark_cb(lv_anim_t *a)
{
	(void)a;
	if (leaving) go_dark();
}

static void idle_timer_cb(lv_timer_t *t)
{
	perf_log();
	if (ota_on) return;
	if (busy) lv_display_trigger_activity(NULL);
	uint32_t idle = lv_display_get_inactive_time(NULL);
	/* Untouched for a minute: back to the eyes, unless something waits for an answer or text is being typed. */
	if (!home && idle > HOME_AFTER_MS && !waiting()) set_home(true);
	/* a page of the home stays as long as it is looked at (it went back to the eyes after a while: the battery or an
	 * update being waited for went away); only the screen going dark brings the eyes back */
	/* No dim step: full brightness until the character walks off into the pin, then dark (AMOLED burn-in). */
	/* A pairing code is read and typed elsewhere: it stays lit for as long as it lives. */
	if (!dimmed && !leaving && idle > (pairing ? LV_MAX(dark_after_ms, PAIR_LIT_MS) : dark_after_ms)) {
		leaving = true;
		if (sleep_fade) fade_to(0, FADE_SLEEP_MS, sleep_dark_cb);
		else eyes_leave();
	} else if (leaving && idle < 1000) {
		wake();
	} else if (leaving && !lv_anim_get(&fade, fade_exec) && (eyes_gone() || pan != 0)) {
		/* on another page of the home the eyes are held (eyes_pan) and nobody would see them walk: dark at once */
		go_dark();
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

void ui_fps(int fps)
{
	fps = LV_CLAMP(1, fps, 40);
	lock();
	eyes_fps(fps);
	prop_fps(fps);
	/* the screen is redrawn no more often either (but for the home's page turns) */
	fps_lock = fps;
	refr_fast(pan % SCR != 0);
	unlock();
}

void ui_sleep_fade(bool on)
{
	lock();
	sleep_fade = on;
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
	if (ota_on) {
		unlock();
		return;
	}
	if (dimmed || leaving) {
		/* The first press wakes a dark screen (or calls the character back on its way out). */
		lv_display_trigger_activity(NULL);
		wake();
	} else {
		lv_display_trigger_activity(NULL);
		bool eyes = home && pan == 0;
		if (turning) {
			/* pressed again before it was dark: stays where it was */
			turning = false;
			fade_to(FADE_FULL, FADE_TURN_MS, NULL);
		} else if (lv_screen_active() == conn_scr && eyes) {
			/* connecting: from the eyes to what it is at */
			pan_to(-SCR * conn_page);
			conn_auto = true;
		} else {
			/* with voice or while connecting there is nothing under the eyes: the key brings them back from any of the
			 * home's pages */
			bool on = !home || lv_screen_active() == conn_scr || (voice_on && lv_screen_active() == chat_scr);
			if (on && !eyes) turn_to_eyes();
			else set_home(on);
		}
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

/* The battery is empty: a small dim sad face and the battery with its percent on black, nothing else, the panel
 * nearly off. */
void ui_empty(int percent)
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
	/* the top of a circle low in the face: a frown */
	lv_obj_t *frown = lv_arc_create(face);
	lv_obj_remove_style_all(frown);
	lv_obj_set_size(frown, 30, 30);
	lv_arc_set_bg_angles(frown, 215, 325);
	lv_obj_set_style_arc_width(frown, 3, LV_PART_MAIN);
	lv_obj_set_style_arc_color(frown, dim, LV_PART_MAIN);
	lv_obj_set_style_arc_rounded(frown, true, LV_PART_MAIN);
	lv_obj_remove_flag(frown, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_align(frown, LV_ALIGN_CENTER, 0, 21);
	lv_obj_t *bat_l = lv_label_create(o);
	lv_label_set_text_fmt(bat_l, LV_SYMBOL_BATTERY_EMPTY " %d%%", percent);
	lv_obj_set_style_text_font(bat_l, &lv_font_montserrat_28, 0);
	lv_obj_set_style_text_color(bat_l, lv_color_hex(0x6A2427), 0);
	lv_obj_align(bat_l, LV_ALIGN_CENTER, 0, 40);
	dimmed = false;
	leaving = false;
	fade_stop();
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
	lock();
	kb_uk = on;
	unlock();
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
	kb.layer = kb_letters();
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

	for (int r = 0; r < 4; r++) kb.rows[r] = kb_row(s, KB_ROWS_Y + r * (KB_ROW_H + KB_ROW_GAP), 400);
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

/* ---------- menu ---------- */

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
	label(list, title, f_small, C_DIM, 0);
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
		lv_obj_t *b = button(row, OFF_LABEL[i], 56, 48, i == pick ? C_USER : C_FAINT, C_TEXT);
		lv_obj_add_event_cb(b, off_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
	}
}

static void debug_cb(lv_event_t *e)
{
	lv_obj_t *b = lv_event_get_target_obj(e);
	bool on = !debug;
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
static void sleep_cb(lv_event_t *e)
{
	light_pick(lv_event_get_target_obj(e));
	app_post(EV_UI_SLEEP_FADE, (int)(intptr_t)lv_event_get_user_data(e), NULL);
}

/* How it falls asleep: the character walks off and back in, or the screen fades and the eyes come out of the dark. */
static void sleep_row(lv_obj_t *list)
{
	static const char *const NAMES[] = {"Walk", "Fade"};
	lv_obj_t *row = choice_row(list, "Sleep animation");
	for (int i = 0; i < 2; i++) {
		lv_obj_t *b = button(row, NAMES[i], 140, 48, i == sleep_fade ? C_USER : C_FAINT, C_TEXT);
		lv_obj_add_event_cb(b, sleep_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
	}
}

static void fps_row(lv_obj_t *list, int fps)
{
	lv_obj_t *row = choice_row(list, "Frame rate");
	int pick = FPS_N - 1;
	for (int i = FPS_N - 1; i >= 0; i--)
		if (fps <= FPS_S[i]) pick = i;
	char t[4];
	for (int i = 0; i < FPS_N; i++) {
		snprintf(t, sizeof(t), "%d", FPS_S[i]);
		lv_obj_t *b = button(row, t, 40, 48, i == pick ? C_USER : C_FAINT, C_TEXT);
		lv_obj_add_event_cb(b, fps_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
	}
}

static void slider_row(lv_obj_t *list, const char *title, int min, int value, lv_event_cb_t cb)
{
	label(list, title, f_small, C_DIM, 0);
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
	lock();
	lv_obj_t *s = new_screen();
	lv_obj_t *list = round_list(s);
	label(list, "Settings", f_small, C_DIM, 0);
	menu_button(list, LV_SYMBOL_EDIT "  New chat", MENU_NEW_CHAT, 300, C_FAINT, C_TEXT);
	menu_button(list, LV_SYMBOL_EYE_OPEN "  Emotions", MENU_EMOTIONS, 300, C_FAINT, C_TEXT);
	slider_row(list, "Brightness", 5, brightness, bright_cb);
	if (voice_on) slider_row(list, "Volume", 0, volume, volume_cb);
	screen_off_row(list, screen_off);
	sleep_row(list);
	fps_row(list, fps);
	lv_obj_t *db = button(list, debug ? "Debug mode: on" : "Debug mode: off", 300, 60, debug ? 0x0B2A14 : C_FAINT, debug ? C_TERM : C_TEXT);
	lv_obj_add_event_cb(db, debug_cb, LV_EVENT_CLICKED, NULL);
	menu_button(list, LV_SYMBOL_REFRESH "  Pair again", MENU_PAIR, 300, C_FAINT, C_TEXT);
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

/* ---------- OTA: a slice of pizza eaten bite by bite ----------
 * The slice is a sector from its tip (cheese, crust, pepperoni), drawn with arcs and circles only; the bites are black
 * circles with tooth marks on their rim, from the tip to the crust, one per OTA_BITES of the download, the newest
 * growing in. The object is the slice's box, redrawn only when a bite comes or grows. At 100 % the last bite takes the
 * crust and the screen fades to dark; ota.c restarts the pin after that. */
#define OTA_BITES 10
#define OTA_BITE_MS 260
#define OTA_LAST_BITE_MS 400
#define OTA_FADE_MS 1400
#define SL_R 230    /* from the tip to the crust's edge */
#define SL_HALF 30  /* degrees each side of straight up */
#define SL_CRUST 26
#define SL_W (SL_R + 8) /* 2 * SL_R * sin(SL_HALF) and a margin */
#define SL_H (SL_R + 8)
#define SL_TOOTH 5

static lv_obj_t *ota_scr, *ota_slice;
static int ota_bites = -1;
static int32_t ota_grow = 256; /* the newest bite, 0..256 */

static void ota_circle(lv_layer_t *layer, int32_t x, int32_t y, int32_t r, uint32_t color, uint32_t border)
{
	lv_draw_rect_dsc_t d;
	lv_draw_rect_dsc_init(&d);
	d.radius = LV_RADIUS_CIRCLE;
	d.bg_color = lv_color_hex(color);
	d.bg_opa = LV_OPA_COVER;
	if (border != color) {
		d.border_color = lv_color_hex(border);
		d.border_width = 3;
		d.border_opa = LV_OPA_COVER;
	}
	lv_area_t a = {x - r, y - r, x + r, y + r};
	lv_draw_rect(layer, &d, &a);
}

static void ota_arc_part(lv_layer_t *layer, int32_t x, int32_t y, int32_t r, int32_t w, int32_t a0, int32_t a1,
		uint32_t color, bool rounded)
{
	lv_draw_arc_dsc_t d;
	lv_draw_arc_dsc_init(&d);
	d.center.x = x;
	d.center.y = y;
	d.radius = (uint16_t)r;
	d.width = w;
	d.start_angle = a0;
	d.end_angle = a1;
	d.color = lv_color_hex(color);
	d.opa = LV_OPA_COVER;
	d.rounded = rounded;
	lv_draw_arc(layer, &d);
}

/* A point d from the tip, deg degrees off straight up (to the right when positive). */
static void ota_polar(int32_t tx, int32_t ty, float d, float deg, int32_t *x, int32_t *y)
{
	float a = deg * (float)M_PI / 180;
	*x = tx + (int32_t)lroundf(d * sinf(a));
	*y = ty - (int32_t)lroundf(d * cosf(a));
}

/* Bite k: d from the tip, to one side and the other in turn, as wide as the slice there and a half more, so that it
 * and the eaten part under it cover the slice's whole width. */
static void ota_bite(int k, int32_t tx, int32_t ty, int32_t *x, int32_t *y, int32_t *r)
{
	float d = (k + 0.7f) * SL_R / OTA_BITES;
	float w = 2 * d * sinf(SL_HALF * (float)M_PI / 180);
	*x = tx + (int32_t)lroundf((k % 2 ? 1 : -1) * w / 4);
	*y = ty - (int32_t)lroundf(d);
	*r = (int32_t)lroundf(w * 0.75f) + 4;
}

static void ota_draw(lv_event_t *e)
{
	if (ota_bites >= OTA_BITES && ota_grow >= 256) return;
	lv_layer_t *layer = lv_event_get_layer(e);
	lv_area_t c;
	lv_obj_get_coords(lv_event_get_target_obj(e), &c);
	const int32_t tx = c.x1 + SL_W / 2, ty = c.y2 - 4;
	const int32_t a0 = 270 - SL_HALF, a1 = 270 + SL_HALF;
	ota_arc_part(layer, tx, ty, SL_R - SL_CRUST + 4, SL_R - SL_CRUST + 4, a0, a1, 0xFFD54A, false);
	ota_arc_part(layer, tx, ty, SL_R - SL_CRUST + 6, 5, a0 + 2, a1 - 2, 0xE8B020, true);
	ota_arc_part(layer, tx, ty, SL_R, SL_CRUST, a0, a1, 0xE8A54B, true);
	ota_arc_part(layer, tx, ty, SL_R - 8, 5, a0 + 4, a1 - 4, 0xFFE0A8, true);
	static const float pep[][3] = {{62, -4, 13}, {112, 12, 16}, {120, -14, 15}, {168, 2, 17}, {172, -20, 13}, {160, 20, 12}};
	for (size_t i = 0; i < sizeof(pep) / sizeof(pep[0]); i++) {
		int32_t x, y;
		ota_polar(tx, ty, pep[i][0], pep[i][1], &x, &y);
		ota_circle(layer, x, y, (int32_t)pep[i][2], 0xD8332A, 0xA82018);
	}
	/* the bites, in the screen's black */
	int n = ota_bites < OTA_BITES ? ota_bites : OTA_BITES;
	int32_t eaten_y = LV_COORD_MAX;
	for (int k = 0; k < n; k++) {
		int32_t x, y, r;
		ota_bite(k, tx, ty, &x, &y, &r);
		bool newest = k == n - 1;
		if (newest) r = r * ota_grow / 256;
		else eaten_y = y;
		if (newest && ota_grow >= 256) eaten_y = y;
		if (r <= 0) continue;
		ota_circle(layer, x, y, r, C_BG, C_BG);
		for (int t = 0; t < SL_TOOTH; t++) {
			float a = (200 + t * 140.0f / (SL_TOOTH - 1)) * (float)M_PI / 180;
			int32_t tr = LV_MAX(r / 8, 3);
			ota_circle(layer, x + (int32_t)lroundf(r * cosf(a)), y + (int32_t)lroundf(r * sinf(a)), tr, C_BG, C_BG);
		}
	}
	if (eaten_y != LV_COORD_MAX) {
		lv_draw_rect_dsc_t d;
		lv_draw_rect_dsc_init(&d);
		d.bg_color = lv_color_hex(C_BG);
		d.bg_opa = LV_OPA_COVER;
		lv_area_t a = {c.x1, eaten_y, c.x2, c.y2};
		lv_draw_rect(layer, &d, &a);
	}
}

static void ota_grow_cb(void *o, int32_t v)
{
	ota_grow = v;
	lv_obj_invalidate(o);
}

static void ota_fade_cb(void *o, int32_t v)
{
	(void)o;
	bsp_display_brightness_set(v);
}

/* Nothing else is drawn or taken in from here on: the eyes and the props stop, touch and the button are off, the
 * screen stays lit; the update ends in a restart. */
static void ota_enter(void)
{
	ota_on = true;
	for (lv_indev_t *in = lv_indev_get_next(NULL); in; in = lv_indev_get_next(in)) lv_indev_enable(in, false);
	if (confirm_obj) {
		lv_obj_delete_async(confirm_obj);
		confirm_obj = NULL;
	}
	if (wifi_pulse) {
		lv_timer_delete(wifi_pulse);
		wifi_pulse = NULL;
	}
	if (yena_pulse) {
		lv_timer_delete(yena_pulse);
		yena_pulse = NULL;
	}
	set_home(false);
	eyes_hide();
	eyes_pause(true);
	prop_hold(true);
	dimmed = false;
	leaving = false;
	fade_stop();
	apply_brightness();
	ota_scr = new_screen();
	ota_slice = lv_obj_create(ota_scr);
	lv_obj_remove_style_all(ota_slice);
	lv_obj_set_size(ota_slice, SL_W, SL_H);
	lv_obj_align(ota_slice, LV_ALIGN_CENTER, 0, SL_R / 3 - 20);
	lv_obj_remove_flag(ota_slice, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_event_cb(ota_slice, ota_draw, LV_EVENT_DRAW_MAIN, NULL);
	load(ota_scr, EYES_CENTER);
}

void ui_ota(int pct)
{
	lock();
	if (!ota_on) ota_enter();
	int bites = LV_CLAMP(0, pct, 100) * OTA_BITES / 100;
	if (bites > ota_bites) {
		bool first = ota_bites < 0;
		ota_bites = bites;
		if (!first && bites > 0) {
			bool last = bites >= OTA_BITES;
			lv_anim_t a;
			lv_anim_init(&a);
			lv_anim_set_var(&a, ota_slice);
			lv_anim_set_exec_cb(&a, ota_grow_cb);
			lv_anim_set_values(&a, 0, 256);
			lv_anim_set_duration(&a, last ? OTA_LAST_BITE_MS : OTA_BITE_MS);
			lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
			lv_anim_start(&a);
			if (last) {
				lv_anim_t f;
				lv_anim_init(&f);
				lv_anim_set_var(&f, ota_scr);
				lv_anim_set_exec_cb(&f, ota_fade_cb);
				lv_anim_set_values(&f, dimmed || !lit ? 0 : bright, 0);
				lv_anim_set_delay(&f, OTA_LAST_BITE_MS);
				lv_anim_set_duration(&f, OTA_FADE_MS);
				lv_anim_set_path_cb(&f, lv_anim_path_ease_in_out);
				lv_anim_start(&f);
			}
		} else {
			ota_grow = 256;
			lv_obj_invalidate(ota_slice);
		}
	}
	unlock();
}

void ui_ota_fail(const char *why)
{
	lock();
	if (!ota_on) ota_enter();
	lv_anim_delete(ota_scr, NULL);
	apply_brightness();
	lv_obj_add_flag(ota_slice, LV_OBJ_FLAG_HIDDEN);
	lv_obj_t *t = label(ota_scr, "Update failed", f_title, C_TEXT, 360);
	lv_obj_align(t, LV_ALIGN_CENTER, 0, -40);
	lv_obj_t *w = label(ota_scr, why ? why : "", f_small, C_DIM, 340);
	lv_obj_align(w, LV_ALIGN_CENTER, 0, 20);
	lv_obj_t *r = label(ota_scr, "Restarting", f_small, C_DIM, 0);
	lv_obj_align(r, LV_ALIGN_CENTER, 0, 80);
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
	bat_page_update();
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
	return ask.id[0] || confirm_obj || act == kb_scr || ota_on;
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
	if (voice_on) {
		label(col, "Or hold the lower key and say it", f_small, C_DIM, 300);
	} else {
		lv_obj_t *other = button(col, LV_SYMBOL_KEYBOARD "  Other", 200, 52, C_BG, C_DIM);
		lv_obj_add_event_cb(other, other_cb, LV_EVENT_CLICKED, NULL);
	}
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
bool ui_ask_is_question(void) { return ask.id[0] != 0 && ask.qs != NULL; }

/* ---------- talking ---------- */

static lv_obj_t *toast;
static lv_timer_t *toast_timer;
static const char *mood; /* what the talk is doing, as an emotion; NULL nothing */

/* With voice the eyes tell a trouble too, for as long as its words stay. */
static void show_mood(void) { eyes_mood(voice_on && toast ? "oops" : mood); }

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
	lock();
	if (ota_on) {
		unlock();
		return;
	}
	if (toast_timer) lv_timer_delete(toast_timer);
	if (toast) lv_obj_delete(toast);
	toast = lv_label_create(lv_layer_top());
	lv_label_set_text(toast, text);
	lv_label_set_long_mode(toast, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_width(toast, 290);
	lv_obj_set_style_max_height(toast, 3 * lv_font_get_line_height(f_small) + 20, 0);
	lv_obj_set_style_text_font(toast, f_small, 0);
	lv_obj_set_style_text_color(toast, lv_color_hex(C_TEXT), 0);
	lv_obj_set_style_text_align(toast, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_bg_color(toast, lv_color_hex(C_FAINT), 0);
	lv_obj_set_style_bg_opa(toast, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(toast, 18, 0);
	lv_obj_set_style_pad_hor(toast, 14, 0);
	lv_obj_set_style_pad_ver(toast, 10, 0);
	lv_obj_remove_flag(toast, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_align(toast, LV_ALIGN_BOTTOM_MID, 0, ask.id[0] ? -150 : -42); /* over the ask's buttons, not on them */
	toast_timer = lv_timer_create(toast_gone, 2500 + 40 * (uint32_t)strlen(text), NULL);
	lv_timer_set_repeat_count(toast_timer, 1);
	show_mood();
	unlock();
}

void ui_mood(const char *name)
{
	lock();
	mood = name;
	show_mood();
	unlock();
}

void ui_busy(bool on)
{
	lock();
	busy = on;
	unlock();
}

void ui_voice(bool on)
{
	lock();
	if (on != voice_on) {
		voice_on = on;
		if (on && lv_screen_active() == chat_scr) set_home(true);
		show_mood();
	}
	unlock();
}

/* ---------- swipe from the left edge: back ---------- */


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
	if (a == chat_scr || ota_on) return NULL;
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
	int64_t tt = esp_timer_get_time();
	touch_read(indev, data);
	tt = esp_timer_get_time() - tt;
	if (tt > touch_max_us) touch_max_us = tt;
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
		/* on the home a swipe up or down anywhere turns its page */
		sw.pager = home && !ask.id[0] && !confirm_obj && wifi_page;
		sw.base = pan;
		sw.p0 = pan;
		sw.ly = y;
		sw.lt = lv_tick_get();
		sw.vy = 0;
		if (pan == 0) eyes_look(x, y);
	} else if (pressed && sw.pager) {
		int dx = x - sw.x0, dy = y - sw.y0;
		uint32_t now = lv_tick_get(), dt = now - sw.lt;
		if (dt > 0) {
			sw.vy = 0.5f * sw.vy + 0.5f * (float)(y - sw.ly) / (float)dt;
			sw.ly = y;
			sw.lt = now;
		}
		if (!sw.engaged && abs(dy) > 16 && abs(dy) > 2 * abs(dx)) {
			sw.engaged = true;
			conn_auto = false;
			lv_indev_wait_release(indev);
			lv_anim_delete(wifi_page, pan_exec);
			/* the whole way from the touch counts (it was all one swipe): the page catches up with the finger */
			sw.base = pan - dy;
			dragging = true;
		}
		if (sw.engaged) {
			sw.dx = dy; /* along the swipe */
			int v = sw.base + dy;
			/* a little give past either end */
			const int last = -(PAGES - 1) * SCR;
			if (v > 0) v /= 4;
			if (v < last) v = last + (v - last) / 4;
			set_pan(v);
		}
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
		/* a flick so quick that the touch saw only its start and its end is a page turn too */
		int dx = x - sw.x0, dy = y - sw.y0;
		if (sw.pager && !sw.engaged && abs(dy) > 40 && abs(dy) > 2 * abs(dx)) {
			sw.engaged = true;
			conn_auto = false;
			sw.dx = dy;
			sw.vy = dy < 0 ? -1 : 1;
		}
		if (sw.engaged && sw.pager) {
			sw.engaged = false;
			dragging = false;
			/* 40 px, or a finger still moving at release, turns one page; a slow drag ends on the nearer one */
			int from = (-sw.p0 + SCR / 2) / SCR;
			bool next = sw.dx < -40 || sw.vy < -0.3f, prev = sw.dx > 40 || sw.vy > 0.3f;
			int page = next && !prev ? from + 1 : prev && !next ? from - 1 : (-pan + SCR / 2) / SCR;
			pan_to(-SCR * LV_CLAMP(0, page, PAGES - 1));
		} else if (sw.engaged) {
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

/* ---------- the home's Wi-Fi page ---------- */

/* The logo is a prop (prop.c): three thick waves over a dot in blue cartoon plastic, on show. Part 0 is the dot,
 * part i + 1 wave i. */
static const prop_paint_t WIFI_LIT = {0x081A42, 0x3FA2FF, 0x1E63D6, 0x123C8A, 0xCFEBFF};
static const prop_paint_t WIFI_UNLIT = {0x10141D, 0x4A566E, 0x313A4D, 0x222836, 0x8792A8};
/* the pictures of the props: as big as the most they cover (measured, with a margin), no bigger */
#define WIFI_W 264
#define WIFI_H 216
#define WIFI_STROKE 28.0f
#define WIFI_OUTLINE 5.0f
#define WIFI_DOT_Y 58.0f /* the waves' centre and the dot, below the middle of the logo */
static prop_t *wifi_prop;
static int wifi_lit = -2; /* waves lit: 0..3; -1 not even the dot */

static void wifi_light(int lit)
{
	if (lit == wifi_lit) return;
	wifi_lit = lit;
	for (int i = 0; i < 4; i++) prop_paint(wifi_prop, i, i - 1 < lit ? &WIFI_LIT : &WIFI_UNLIT);
}

/* Three shapes to build parts in, shared by everything that makes or changes a prop (all in LVGL's task; a part
 * keeps its own copy): in PSRAM, not in the internal RAM the panel's transfers and Wi-Fi need. */
static prop_poly_t *shapes3(void)
{
	static prop_poly_t *s;
	if (!s) s = heap_caps_calloc(3, sizeof(prop_poly_t), MALLOC_CAP_SPIRAM);
	return s;
}

static void wifi_build_prop(lv_obj_t *parent)
{
	static const float R[3] = {52, 94, 136};
	const float h = WIFI_STROKE / 2;
	wifi_prop = prop_create(parent, WIFI_W, WIFI_H, 26);
	if (!wifi_prop) return;
	prop_poly_t *sh = shapes3();
	if (!sh) return;
	prop_poly_t *line = &sh[0], *body = &sh[1], *glint = &sh[2];
	(void)glint;
	prop_disc(line, 0, WIFI_DOT_Y, 19 + WIFI_OUTLINE);
	prop_disc(body, 0, WIFI_DOT_Y, 19);
	prop_disc(glint, -6, WIFI_DOT_Y - 7, 5);
	prop_add_part(wifi_prop, line, body, glint, &WIFI_UNLIT);
	for (int i = 0; i < 3; i++) {
		prop_band(line, 0, WIFI_DOT_Y, R[i], h + WIFI_OUTLINE, 225, 315);
		prop_band(body, 0, WIFI_DOT_Y, R[i], h, 225, 315);
		/* a short streak along the upper side of the wave, towards the light (top left) */
		prop_band(glint, 0, WIFI_DOT_Y, R[i] + h * 0.4f, WIFI_STROKE / 8, 234, 260);
		prop_add_part(wifi_prop, line, body, glint, &WIFI_UNLIT);
	}
	wifi_light(-1);
}

/* Looking for a network: the waves light up from the dot outwards, one after the other. */
static void wifi_pulse_cb(lv_timer_t *t)
{
	(void)t;
	wifi_step = (wifi_step + 1) % 5;
	wifi_light(wifi_step > 3 ? 3 : wifi_step);
}

/* ---------- from an icon of the home into its screen ----------
 * The screen goes dark quickly; the new screen comes out of the dark without the eyes; then the eyes come down from
 * the top edge onto their place. */
#define DIVE_IN_MS 140
#define DIVE_OUT_MS 260
#define DIVE_EYES_MS 120 /* after the dark starts to lift */
static lv_obj_t *dive;
static int dive_menu;
static lv_timer_t *dive_timer;

static void dive_opa(void *o, int32_t v) { lv_obj_set_style_bg_opa(o, (lv_opa_t)v, 0); }

static void dive_gone(lv_anim_t *a)
{
	lv_obj_delete(a->var);
	if (dive == a->var) dive = NULL;
}

static void dive_reveal(void)
{
	dive_waiting = false;
	if (dive_timer) {
		lv_timer_delete(dive_timer);
		dive_timer = NULL;
	}
	eyes_drop_in(DIVE_EYES_MS);
	if (!dive) return;
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, dive);
	lv_anim_set_exec_cb(&a, dive_opa);
	lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
	lv_anim_set_duration(&a, DIVE_OUT_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_set_completed_cb(&a, dive_gone);
	lv_anim_start(&a);
}

/* the screen never came (the app had nothing to show): out of the dark anyway */
static void dive_late(lv_timer_t *t)
{
	(void)t;
	dive_timer = NULL;
	if (lv_screen_active() == conn_scr) set_home(true); /* nothing under the home to show */
	if (dive_waiting) dive_reveal();
}

static void dive_dark(lv_anim_t *a)
{
	(void)a;
	set_home(false);
	dive_waiting = true;
	dive_timer = lv_timer_create(dive_late, 1500, NULL);
	lv_timer_set_repeat_count(dive_timer, 1);
	app_post(EV_UI_MENU, dive_menu, NULL);
}

static void dive_into(int menu)
{
	if (dive) return;
	dive_menu = menu;
	eyes_hide();
	dive = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(dive);
	lv_obj_set_size(dive, SCR, SCR);
	lv_obj_set_style_bg_color(dive, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(dive, LV_OPA_TRANSP, 0);
	lv_obj_add_flag(dive, LV_OBJ_FLAG_CLICKABLE); /* no touch gets through meanwhile */
	lv_obj_move_foreground(dive);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, dive);
	lv_anim_set_exec_cb(&a, dive_opa);
	lv_anim_set_values(&a, LV_OPA_TRANSP, LV_OPA_COVER);
	lv_anim_set_duration(&a, DIVE_IN_MS);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_in);
	lv_anim_set_completed_cb(&a, dive_dark);
	lv_anim_start(&a);
}

static void wifi_open_cb(lv_event_t *e)
{
	(void)e;
	dive_into(MENU_WIFI);
}

static void build_wifi_page(void)
{
	wifi_page = lv_obj_create(home_obj);
	lv_obj_remove_style_all(wifi_page);
	lv_obj_set_size(wifi_page, SCR, SCR);
	lv_obj_remove_flag(wifi_page, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	wifi_build_prop(wifi_page);
	lv_obj_t *logo = prop_obj(wifi_prop);
	if (logo) {
		/* in the middle of the pin: the logo's own middle (the waves' top to the dot's bottom) is 8 px above its centre */
		lv_obj_align(logo, LV_ALIGN_CENTER, 0, 8);
		lv_obj_add_event_cb(logo, wifi_open_cb, LV_EVENT_CLICKED, NULL);
	}
	wifi_name = label(wifi_page, "", f_title, C_TEXT, 320);
	lv_label_set_long_mode(wifi_name, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_align(wifi_name, LV_ALIGN_TOP_MID, 0, 350);
	lv_obj_t *hint = label(wifi_page, "Tap for networks", f_small, C_DIM, 0);
	lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 390);
	set_pan(0);
}

/* ---------- the home's yena page ---------- */

/* A chunky yellow paw, on show like the Wi-Fi logo: its pads stand out of it on both sides, so the state reads
 * whichever way it has turned. Parts 0..4 are the paw (the palm, the toes), 5 the big pad, 6 + i the pad of toe i,
 * from left to right. */
static const prop_paint_t PAW_FUR = {0x3A1E00, 0xFFC233, 0xE58A10, 0x9A5006, 0xFFF6CF};
/* lit: dark pads; unlit: only a trace of them in the fur. No outline of their own: on a pad this small,
 * turned, it ran as one more line between the face and the side. */
static const prop_paint_t PAD_LIT = {0x3A2318, 0x3A2318, 0x331E15, 0x2A1811, 0xC9A58C};
static const prop_paint_t PAD_UNLIT = {0xE09A22, 0xE09A22, 0xD28C18, 0xB87410, 0xFFDC85};
#define PAW_W 264
#define PAW_H 252
#define PAW_DEPTH 24
#define PAW_BULGE 4 /* the pads stand out this far */
#define PAW_PAD 5   /* the part of the big pad; the toes' after it */
static prop_t *paw_prop;
static int yena_lit = -2, yena_shown = -2;
static bool yena_busy;
static lv_obj_t *yena_hint;
static bool pair_cancel; /* a tap on the paw gives the new pairing up */
static lv_obj_t *pair_box, *pair_cmd, *pair_code, *pair_server; /* the pairing code under a smaller paw */
#define PAW_Y (-14)
#define PAW_PAIR_Y (-118)
#define PAW_PAIR_SCALE 0.6f

static void paw_light(int lit)
{
	if (lit == yena_shown) return;
	yena_shown = lit;
	for (int i = 0; i < 5; i++) prop_paint(paw_prop, PAW_PAD + i, i <= lit ? &PAD_LIT : &PAD_UNLIT);
}

static void paw_build_prop(lv_obj_t *parent)
{
	/* the palm, then the toes: centre, radii, turn */
	static const float P[5][5] = {
		{0, 42, 68, 54, 0}, {-83, -8, 25, 33, -24}, {-33, -58, 27, 38, -8}, {33, -58, 27, 38, 8}, {83, -8, 25, 33, 24},
	};
	const float O = 5, PO = 2; /* the paw's outline; the pads a little bigger than k */
	paw_prop = prop_create(parent, PAW_W, PAW_H, PAW_DEPTH);
	if (!paw_prop) return;
	prop_poly_t *sh = shapes3();
	if (!sh) return;
	prop_poly_t *line = &sh[0], *body = &sh[1], *glint = &sh[2];
	for (int i = 0; i < 5; i++) {
		const float *p = P[i], lobes = i ? 0 : 0.07f;
		prop_oval(line, p[0], p[1], p[2] + O, p[3] + O, p[4], lobes);
		prop_oval(body, p[0], p[1], p[2], p[3], p[4], lobes);
		prop_add_part(paw_prop, line, body, NULL, &PAW_FUR);
	}
	for (int i = 0; i < 5; i++) {
		const float *p = P[i], k = 0.64f, lobes = i ? 0 : 0.12f, rx = p[2] * k, ry = p[3] * k;
		line->n = line->nc = 0; /* no outline: the paw's own goes round them (they stand out less than it does) */
		prop_oval(body, p[0], p[1], rx + PO, ry + PO, p[4], lobes);
		/* a spot towards the light (top left) */
		prop_oval(glint, p[0] - rx * 0.3f, p[1] - ry * 0.42f, rx * 0.24f, ry * 0.16f, -25, 0);
		int part = prop_add_part(paw_prop, line, body, glint, &PAD_UNLIT);
		prop_part_place(paw_prop, part, 0, 0, 0, 0, PAW_BULGE);
		prop_part_depth(paw_prop, part, PAW_DEPTH + 2 * PAW_BULGE);
	}
	paw_light(-1);
}

/* The pin is working on the next step: its toe blinks. */
static void yena_pulse_cb(lv_timer_t *t)
{
	(void)t;
	paw_light(yena_shown == yena_lit ? yena_lit + 1 : yena_lit);
}

static void yena_open_cb(lv_event_t *e)
{
	(void)e;
	if (pair_cancel) app_post(EV_UI_MENU, MENU_PAIR_CANCEL, NULL);
	else dive_into(MENU_SERVER);
}

static void build_yena_page(void)
{
	yena_page = lv_obj_create(home_obj);
	lv_obj_remove_style_all(yena_page);
	lv_obj_set_size(yena_page, SCR, SCR);
	lv_obj_remove_flag(yena_page, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	paw_build_prop(yena_page);
	lv_obj_t *paw = prop_obj(paw_prop);
	if (paw) {
		lv_obj_align(paw, LV_ALIGN_CENTER, 0, PAW_Y);
		lv_obj_add_event_cb(paw, yena_open_cb, LV_EVENT_CLICKED, NULL);
	}
	yena_text = label(yena_page, "", f_title, C_TEXT, 320);
	lv_obj_align(yena_text, LV_ALIGN_TOP_MID, 0, 350);
	lv_obj_t *hint = yena_hint = label(yena_page, "Tap for the server", f_small, C_DIM, 0);
	lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 390);
	pair_box = lv_obj_create(yena_page);
	lv_obj_remove_style_all(pair_box);
	lv_obj_set_size(pair_box, 400, LV_SIZE_CONTENT);
	lv_obj_remove_flag(pair_box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_flex_flow(pair_box, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(pair_box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(pair_box, 8, 0);
	lv_obj_align(pair_box, LV_ALIGN_TOP_MID, 0, 214);
	label(pair_box, "To pair, run in Yena", f_small, C_DIM, 320);
	pair_cmd = label(pair_box, "", f_body, C_TEXT, 400);
	pair_code = label(pair_box, "", f_big, C_ACCENT, 400);
	pair_server = label(pair_box, "", f_small, C_DIM, 300);
	lv_label_set_long_mode(pair_server, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_height(pair_server, 24); /* one line: DOTS wraps first */
	lv_obj_add_flag(pair_box, LV_OBJ_FLAG_HIDDEN);
	set_pan(pan);
}

void ui_pairing(const char *code, const char *server, bool cancel)
{
	lock();
	cancel = cancel && code && code[0];
	if (yena_hint && cancel != pair_cancel) {
		pair_cancel = cancel;
		lv_label_set_text(yena_hint, cancel ? "Tap to cancel" : "Tap for the server");
	}
	bool on = code && code[0], was = pair_box && !lv_obj_has_flag(pair_box, LV_OBJ_FLAG_HIDDEN);
	if (pair_box && on) {
		char shown[20], cmd[48];
		snprintf(shown, sizeof(shown), "%.4s %.4s %.4s", code, code + 4, code + 8);
		snprintf(cmd, sizeof(cmd), "pin pair %.4s-%.4s-%.4s", code, code + 4, code + 8);
		if (strcmp(lv_label_get_text(pair_code), shown) != 0) {
			lv_label_set_text(pair_code, shown);
			lv_label_set_text(pair_cmd, cmd);
		}
		if (!was) lv_label_set_text(pair_server, server);
	}
	if (pair_box && on != was) {
		pairing = on;
		if (on) lv_display_trigger_activity(NULL); /* its time starts now */
		lv_obj_t *paw = prop_obj(paw_prop);
		prop_scale(paw_prop, on ? PAW_PAIR_SCALE : 1);
		if (paw) lv_obj_align(paw, LV_ALIGN_CENTER, 0, on ? PAW_PAIR_Y : PAW_Y);
		if (on) {
			lv_obj_remove_flag(pair_box, LV_OBJ_FLAG_HIDDEN);
			lv_obj_add_flag(yena_text, LV_OBJ_FLAG_HIDDEN);
		} else {
			lv_obj_add_flag(pair_box, LV_OBJ_FLAG_HIDDEN);
			lv_obj_remove_flag(yena_text, LV_OBJ_FLAG_HIDDEN);
		}
	}
	unlock();
}

void ui_yena_state(int lit, bool busy, const char *text)
{
	lock();
	if (yena_page && !ota_on && (lit != yena_lit || busy != yena_busy)) {
		yena_lit = lit;
		yena_busy = busy;
		paw_light(lit);
		if (busy && !yena_pulse) yena_pulse = lv_timer_create(yena_pulse_cb, 400, NULL);
		if (!busy && yena_pulse) {
			lv_timer_delete(yena_pulse);
			yena_pulse = NULL;
		}
	}
	if (yena_text && strcmp(lv_label_get_text(yena_text), text) != 0) lv_label_set_text(yena_text, text);
	unlock();
}

/* ---------- the home's battery page ---------- */

/* A small cartoon battery lying on its side on the left: a white plastic shell with a cap, the charge inside it as a
 * bar of green, yellow or red as long as the percent. Under it the percent; on its right how long it lasts awake and asleep. */
static const prop_paint_t BAT_SHELL = {0x101820, 0xEEF2F7, 0xB9C3D0, 0x7D8796, 0xFFFFFF};
static const prop_paint_t BAT_GREEN = {0x06280F, 0x4CD964, 0x2FA84A, 0x1D6B30, 0xDBFFE3};
static const prop_paint_t BAT_YELLOW = {0x3A1E00, 0xFFC233, 0xE58A10, 0x9A5006, 0xFFF6CF};
static const prop_paint_t BAT_BLUE = {0x081A42, 0x3FA2FF, 0x1E63D6, 0x123C8A, 0xCFEBFF}; /* on USB power */
static const prop_paint_t BAT_RED = {0x3A0608, 0xFF5A5F, 0xD8363C, 0x8E1D22, 0xFFE0E1};
#define BAT_PIC_W 196
#define BAT_PIC_H 150
#define BAT_BL 140 /* the shell, lying: its length */
#define BAT_BH 80  /* and its height */
#define BAT_WALL 11
#define BAT_GAP 6  /* between the shell and the charge */
#define BAT_O 5    /* the outline */
#define BAT_X (-8) /* the shell's centre: with the cap on its right, the whole is in the middle */
static prop_t *bat_prop;
static int bat_fill_part = -1, bat_shown = -2;
static lv_obj_t *bat_pct, *bat_k1, *bat_l1, *bat_k2, *bat_l2; /* the percent under it; on its right key and value twice */
static lv_obj_t *bat_dbg;                                   /* the voltage, in debug mode */
static lv_obj_t *bat_chg, *bat_page_bolt;                   /* on USB power: a word and a yellow bolt, low in the middle */
static battery_est_t bat_est = {-1, -1};

/* The charge bar for a percent: it grows from the left of the inside towards the cap. */
static void bat_charge(int pct)
{
	prop_poly_t *sh = shapes3();
	if (!sh) return;
	prop_poly_t *line = &sh[0], *body = &sh[1], *glint = &sh[2];
	(void)glint;
	const float iw = BAT_BL - 2 * (BAT_WALL + BAT_GAP), ih = BAT_BH - 2 * (BAT_WALL + BAT_GAP);
	float w = iw * LV_CLAMP(0, pct, 100) / 100.0f;
	if (pct > 0 && w < 8) w = 8;
	const float mid = BAT_X - iw / 2 + w / 2;
	prop_rrect(body, mid, 0, w, ih, 6);
	prop_rrect(line, mid, 0, w + 2 * BAT_O, ih + 2 * BAT_O, 6 + BAT_O);
	/* a streak along its top, towards the light */
	prop_rrect(glint, mid, -ih / 2 + 7, LV_MAX(0, w - 16), 4, 2);
	prop_shape(bat_prop, bat_fill_part, line, body, w > 24 ? glint : NULL);
	prop_paint(bat_prop, bat_fill_part, bat.power ? &BAT_BLUE : pct <= 15 ? &BAT_RED : pct <= 35 ? &BAT_YELLOW : &BAT_GREEN);
}

static void bat_build_prop(lv_obj_t *parent)
{
	bat_prop = prop_create(parent, BAT_PIC_W, BAT_PIC_H, 26);
	if (!bat_prop) return;
	prop_poly_t *sh = shapes3();
	if (!sh) return;
	prop_poly_t *line = &sh[0], *body = &sh[1], *glint = &sh[2];
	(void)glint;
	const float O = BAT_O, x = BAT_X;
	/* the shell: a rounded box with the inside cut out */
	prop_rrect(line, x, 0, BAT_BL + 2 * O, BAT_BH + 2 * O, 20 + O);
	prop_rrect_hole(line, x, 0, BAT_BL - 2 * BAT_WALL - 2 * O, BAT_BH - 2 * BAT_WALL - 2 * O, 12 - O);
	prop_rrect(body, x, 0, BAT_BL, BAT_BH, 20);
	prop_rrect_hole(body, x, 0, BAT_BL - 2 * BAT_WALL, BAT_BH - 2 * BAT_WALL, 12);
	prop_rrect(glint, x - 20, -BAT_BH / 2 + BAT_WALL / 2, 60, 4, 2);
	prop_add_part(bat_prop, line, body, glint, &BAT_SHELL);
	/* the cap on the right, touching it */
	const float capx = x + BAT_BL / 2 + 7;
	prop_rrect(line, capx, 0, 14 + 2 * O, 36 + 2 * O, 6 + O);
	prop_rrect(body, capx, 0, 14, 36, 6);
	prop_add_part(bat_prop, line, body, NULL, &BAT_SHELL);
	/* the charge: shaped by bat_charge */
	prop_rrect(body, 0, 0, 0, 0, 0);
	bat_fill_part = prop_add_part(bat_prop, body, body, NULL, &BAT_GREEN);
	bat_charge(0);
	prop_spin(bat_prop, 0.5f);
}

/* "5 h 20 min", "3 d 4 h" */
static void fmt_time(char *buf, size_t n, int min)
{
	if (min < 60) snprintf(buf, n, "%d min", LV_MAX(min, 1));
	else if (min < 10 * 60) snprintf(buf, n, "%d h %d min", min / 60, min % 60);
	else if (min < 48 * 60) snprintf(buf, n, "%d h", (min + 30) / 60);
	else snprintf(buf, n, "%d d %d h", min / (24 * 60), (min % (24 * 60) + 30) / 60);
}

static void bat_page_update(void)
{
	if (!bat_page) return;
	char buf[24];
	if (debug && bat.known && bat.mv > 0) {
		lv_label_set_text_fmt(bat_dbg, "%d mV", bat.mv);
		lv_obj_remove_flag(bat_dbg, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_obj_add_flag(bat_dbg, LV_OBJ_FLAG_HIDDEN);
	}
	if (!bat.known) {
		lv_obj_add_flag(bat_chg, LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(bat_page_bolt, LV_OBJ_FLAG_HIDDEN);
		lv_label_set_text(bat_pct, "--");
		lv_label_set_text(bat_k1, "No battery");
		lv_label_set_text(bat_l1, "");
		lv_label_set_text(bat_k2, "");
		lv_label_set_text(bat_l2, "");
		if (bat_shown != -1) bat_charge(0);
		bat_shown = -1;
		return;
	}
	lv_label_set_text_fmt(bat_pct, "%d%%", bat.percent);
	if (bat.power) {
		lv_label_set_text(bat_chg, bat.charging ? "Charging" : "On USB power");
		lv_obj_remove_flag(bat_chg, LV_OBJ_FLAG_HIDDEN);
		lv_obj_remove_flag(bat_page_bolt, LV_OBJ_FLAG_HIDDEN);
		lv_label_set_text(bat_k1, "");
		lv_label_set_text(bat_l1, "");
		lv_label_set_text(bat_k2, "");
		lv_label_set_text(bat_l2, "");
	} else {
		lv_obj_add_flag(bat_chg, LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(bat_page_bolt, LV_OBJ_FLAG_HIDDEN);
		lv_label_set_text(bat_k1, "Active");
		if (bat_est.active_min >= 0) {
			fmt_time(buf, sizeof(buf), bat_est.active_min);
			lv_label_set_text_fmt(bat_l1, "~%s", buf);
		} else {
			lv_label_set_text(bat_l1, "learning...");
		}
		lv_label_set_text(bat_k2, "Sleep");
		if (bat_est.sleep_min >= 0) {
			fmt_time(buf, sizeof(buf), bat_est.sleep_min);
			lv_label_set_text_fmt(bat_l2, "~%s", buf);
		} else {
			lv_label_set_text(bat_l2, "learning...");
		}
	}
	/* repainted when the percent or the power changes (blue on USB power) */
	int shown = bat.percent | (bat.power ? 0x100 : 0);
	if (bat_shown != shown) bat_charge(bat.percent);
	bat_shown = shown;
}

void ui_battery_est(battery_est_t e)
{
	lock();
	bat_est = e;
	bat_page_update();
	unlock();
}

static void build_battery_page(void)
{
	bat_page = lv_obj_create(home_obj);
	lv_obj_remove_style_all(bat_page);
	lv_obj_set_size(bat_page, SCR, SCR);
	lv_obj_remove_flag(bat_page, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	bat_build_prop(bat_page);
	/* the battery on the left with its percent (the one thing that stands out) under it; the rest on its right */
	if (bat_prop) lv_obj_align(prop_obj(bat_prop), LV_ALIGN_CENTER, -100, -26);
	bat_pct = label(bat_page, "", f_big, C_TEXT, 0);
	lv_obj_align(bat_pct, LV_ALIGN_TOP_MID, -100, 288);
	const int x = 252;
	bat_k1 = label(bat_page, "", f_small, C_DIM, 0);
	lv_obj_align(bat_k1, LV_ALIGN_TOP_LEFT, x, 172);
	bat_l1 = label(bat_page, "", f_small, C_DIM, 0);
	lv_obj_align(bat_l1, LV_ALIGN_TOP_LEFT, x, 196);
	bat_k2 = label(bat_page, "", f_small, C_DIM, 0);
	lv_obj_align(bat_k2, LV_ALIGN_TOP_LEFT, x, 234);
	bat_l2 = label(bat_page, "", f_small, C_DIM, 0);
	lv_obj_align(bat_l2, LV_ALIGN_TOP_LEFT, x, 258);
	bat_chg = label(bat_page, "", f_small, C_DIM, 0);
	lv_obj_align(bat_chg, LV_ALIGN_TOP_MID, 0, 394);
	bat_page_bolt = label(bat_page, LV_SYMBOL_CHARGE, &lv_font_montserrat_28, 0xFFD43B, 0);
	lv_obj_align(bat_page_bolt, LV_ALIGN_TOP_MID, 0, 420);
	bat_dbg = label(bat_page, "", &lv_font_unscii_16, C_TERM, 0);
	lv_obj_align(bat_dbg, LV_ALIGN_TOP_MID, 0, 364);
	bat_page_update();
	set_pan(pan);
}

/* ---------- the home's settings page ---------- */

/* A chunky cartoon gear in warm yellow plastic (the accent's colour), with a hole. */
static const prop_paint_t GEAR_PAINT = {0x3A1E00, 0xFFC233, 0xE58A10, 0x9A5006, 0xFFF6CF};
#define GEAR_SIZE 264

static void set_open_cb(lv_event_t *e)
{
	(void)e;
	dive_into(MENU_OPEN);
}

static void build_settings_page(void)
{
	set_page = lv_obj_create(home_obj);
	lv_obj_remove_style_all(set_page);
	lv_obj_set_size(set_page, SCR, SCR);
	lv_obj_remove_flag(set_page, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	prop_t *gear = prop_create(set_page, GEAR_SIZE, GEAR_SIZE, 34);
	if (gear) {
		prop_poly_t *sh = shapes3();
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
	lv_obj_t *t = label(set_page, "Settings", f_title, C_TEXT, 0);
	lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 350);
	lv_obj_t *hint = label(set_page, "Tap to open", f_small, C_DIM, 0);
	lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 390);
	set_pan(pan);
}

/* ---------- the home's update page: a pizza box ----------
 * A closed cardboard pizza box turning slowly. A tap asks yena for an update and the box rattles, harder and harder,
 * like a loot box about to open; then its lid flips up: a pizza inside when there is an update (a tap on it installs
 * it), an empty box with a cobweb in a corner when there is none. Without an answer it stays shut. */
static const prop_paint_t BOX_CARD = {0x3A2410, 0xE0AA6C, 0xB97D42, 0x6E4520, 0xF6D6A6};
static const prop_paint_t BOX_INSIDE = {0x3A2410, 0xC99159, 0xA36B36, 0x6E4520, 0xE9C08E};
static const prop_paint_t BOX_PRINT = {0xB8281E, 0xB8281E, 0xB8281E, 0xB8281E, 0xB8281E};
static const prop_paint_t PIZZA_CRUST = {0x4A2508, 0xE8A54B, 0xC77F2A, 0x8A5214, 0xFFE0A8};
static const prop_paint_t PIZZA_CHEESE = {0x8A5200, 0xFFD54A, 0xE8B020, 0xA87810, 0xFFF6C0};
static const prop_paint_t PIZZA_PEP = {0x4A0A08, 0xD8332A, 0xA82018, 0x6E120E, 0xFF9A90};
static const prop_paint_t BOX_WEB = {0xC8D0DA, 0xEEF2F6, 0xC8D0DA, 0x9098A4, 0xFFFFFF};
/* the box at 0.85, its picture from the screen's top edge (the lid open reaches past it) to under the tray, from
 * left of the box to the lid's far corner on the right: (0, 0) of the box at (BOX_OX, BOX_OY) of it */
#define BOX_SCALE 0.85f
#define BOX_PROP_W 316
#define BOX_PROP_H 341
#define BOX_OX 137
#define BOX_OY 219
#define BOX_S 200     /* the tray, square */
#define BOX_WALL 9
#define BOX_H 34      /* the tray's height */
#define BOX_TOP (-8)  /* its rim (y down) */
#define BOX_LID 7     /* the lid's thickness */
#define BOX_FLOOR 5
#define BOX_O 5       /* outlines */
#define BOX_TILT (-0.72f)
#define BOX_YAW (-0.5f)
#define BOX_OPEN (1.95f) /* the lid open: up and a little back (radians) */
#define BOX_MIN_SHAKE 1.4f
#define BOX_WAIT 15.0f   /* no answer by then: it stays shut */
#define BOX_ASK_AGAIN 6.0f /* no answer by then: asked once more (a message lost on a link going down) */
enum { BOX_SHUT, BOX_SHAKING, BOX_OPENING, BOX_OPENED, BOX_CLOSING };
/* parts: the pepperoni and the cobweb are never in the box together, they take turns in one (P_TOPPING); a line
 * of the lettering each */
enum { P_TRAY, P_FLOOR, P_CRUST, P_CHEESE, P_TOPPING, P_LID, P_PRINT1, P_PRINT2 };
static prop_t *box_prop;
static lv_obj_t *box_title, *box_hint;
static lv_timer_t *box_timer;
static int box_state = BOX_SHUT;
static int box_result = -1; /* update_box_t once yena answered */
static char box_ver[24];
static float box_t;          /* seconds in this state */
static float box_lid;        /* the lid's angle, open from shut */
static int64_t box_last_us;
static bool box_asked_again; /* this check asked twice already */
/* the shapes of the contents, shown or taken out (in PSRAM) */
static struct {
	prop_poly_t crust[2], cheese[2], pep[2], web;
} *bx;
static const prop_poly_t box_none;
static float box_floor_y;

static void box_text(const char *title, const char *hint)
{
	if (box_title && strcmp(lv_label_get_text(box_title), title) != 0) lv_label_set_text(box_title, title);
	if (box_hint && strcmp(lv_label_get_text(box_hint), hint) != 0) lv_label_set_text(box_hint, hint);
}

/* the lid, its hinge at the back of the rim, and the words printed on it, a hair above its face */
static void box_place_lid(float open)
{
	float a = (float)M_PI / 2 + open;
	const float hy = BOX_TOP - BOX_LID, hz = -(BOX_S / 2 + 2);
	prop_part_place(box_prop, P_LID, a, 0, 0, hy, hz);
	prop_part_place(box_prop, P_PRINT1, a, 0, 0, hy - 1.2f * sinf(a), hz + 1.2f * cosf(a));
	prop_part_place(box_prop, P_PRINT2, a, 0, 0, hy - 1.2f * sinf(a), hz + 1.2f * cosf(a));
}

static void box_contents(int what)
{
	if (!bx) return;
	bool pizza = what == UPDATE_FOUND, web = what == UPDATE_NONE;
	prop_shape(box_prop, P_CRUST, pizza ? &bx->crust[0] : &box_none, pizza ? &bx->crust[1] : &box_none, NULL);
	prop_shape(box_prop, P_CHEESE, pizza ? &bx->cheese[0] : &box_none, pizza ? &bx->cheese[1] : &box_none, NULL);
	if (web) {
		prop_shape(box_prop, P_TOPPING, &bx->web, &bx->web, NULL);
		prop_paint(box_prop, P_TOPPING, &BOX_WEB);
		prop_part_place(box_prop, P_TOPPING, (float)M_PI / 2, 0, 0, box_floor_y - 1.5f, 0);
		prop_part_depth(box_prop, P_TOPPING, 1.5f);
	} else {
		prop_shape(box_prop, P_TOPPING, pizza ? &bx->pep[0] : &box_none, pizza ? &bx->pep[1] : &box_none, NULL);
		prop_paint(box_prop, P_TOPPING, &PIZZA_PEP);
		prop_part_place(box_prop, P_TOPPING, (float)M_PI / 2, 0, 0, box_floor_y - 11, 0);
		prop_part_depth(box_prop, P_TOPPING, 2);
	}
}

static void box_stop_timer(void)
{
	if (box_timer) lv_timer_delete(box_timer);
	box_timer = NULL;
}

static void box_shut_now(void)
{
	box_stop_timer();
	box_state = BOX_SHUT;
	box_lid = 0;
	if (!box_prop) return;
	box_place_lid(0);
	box_contents(-1);
	prop_wobble(box_prop, 0, 0);
	prop_aim(box_prop, false, 0);
}

/* out of the eased path: past the end a little and back (a lid flung open) */
static float ease_back(float k)
{
	float u = k - 1;
	return 1 + 2.6f * u * u * u + 1.6f * u * u;
}

/* The box's animation, a frame at a time; the timer only runs while something moves. */
static void box_frame(lv_timer_t *t)
{
	(void)t;
	int64_t now = esp_timer_get_time();
	float dt = LV_CLAMP(0.0f, (now - box_last_us) / 1e6f, 0.1f);
	box_last_us = now;
	box_t += dt;
	switch (box_state) {
	case BOX_SHAKING: {
		/* a slow sway, and every so often a hop with the lid lifting off the rim, both growing: smooth curves only (a
		 * shake at 9 a second was three frames a swing, a jerk) */
		float e = box_t, k = LV_MIN(1.0f, e / 2.0f);
		k = k * k * (3 - 2 * k);
		float sway = (0.02f + 0.045f * k) * sinf(e * 2 * (float)M_PI * 1.6f);
		const float HOP = 0.8f, UP = 0.34f; /* a hop each HOP seconds, in the air UP of them */
		float u = fmodf(e + 0.25f, HOP) / UP;
		float hop = u < 1 ? sinf((float)M_PI * u) : 0;
		prop_wobble(box_prop, sway * (1 - 0.5f * hop), -hop * (5 + 11 * k));
		box_lid = hop * hop * (0.05f + 0.16f * k);
		box_place_lid(box_lid);
		if (box_result < 0 && !box_asked_again && e > BOX_ASK_AGAIN) {
			box_asked_again = true;
			app_post(EV_UI_UPDATE_CHECK, 0, NULL);
		}
		if (box_result < 0 && e > BOX_WAIT) box_result = UPDATE_OFFLINE;
		if (box_result >= 0 && e >= BOX_MIN_SHAKE) {
			if (box_result == UPDATE_OFFLINE) {
				box_shut_now();
				box_text("No answer from Yena", "Tap to try again");
				return;
			}
			box_contents(box_result);
			if (box_result == UPDATE_FOUND) {
				char tt[48];
				snprintf(tt, sizeof(tt), "Update %s", box_ver);
				box_text(tt, "Tap the pizza to install");
			} else {
				box_text("Up to date", "Nothing new inside");
			}
			box_state = BOX_OPENING;
			box_t = 0;
		}
		break;
	}
	case BOX_OPENING: {
		float k = LV_MIN(1.0f, box_t / 0.55f);
		box_lid = BOX_OPEN * ease_back(k);
		box_place_lid(box_lid);
		/* a hop as it bursts open, settling */
		prop_wobble(box_prop, 0, -18 * sinf((float)M_PI * LV_MIN(1.0f, box_t / 0.3f)));
		if (k >= 1) {
			prop_wobble(box_prop, 0, 0);
			box_state = BOX_OPENED;
			box_stop_timer();
		}
		break;
	}
	case BOX_CLOSING: {
		float k = LV_MIN(1.0f, box_t / 0.3f);
		box_lid = BOX_OPEN * (1 - k * k);
		box_place_lid(box_lid);
		if (k >= 1) {
			box_shut_now();
			box_text("Updates", "Tap to check");
		}
		break;
	}
	default:
		box_stop_timer();
	}
}

/* the home opens or closes: the box shut again, nothing moving */
static void box_reset(void)
{
	if (box_state != BOX_SHUT) {
		box_shut_now();
		box_text("Updates", "Tap to check");
	}
}

static void box_go(int state)
{
	box_state = state;
	box_t = 0;
	box_last_us = esp_timer_get_time();
	if (!box_timer) box_timer = lv_timer_create(box_frame, 1000 / 60, NULL);
}

static void box_cb(lv_event_t *e)
{
	(void)e;
	switch (box_state) {
	case BOX_SHUT:
		box_result = -1;
		box_asked_again = false;
		prop_aim(box_prop, true, BOX_YAW);
		box_text("Checking", "");
		box_go(BOX_SHAKING);
		app_post(EV_UI_UPDATE_CHECK, 0, NULL);
		break;
	case BOX_OPENED:
		if (box_result == UPDATE_FOUND) {
			app_post(EV_UI_UPDATE_GO, 0, NULL);
		} else {
			box_contents(box_result); /* stays as it is while it shuts */
			box_go(BOX_CLOSING);
		}
		break;
	default:
		break;
	}
}

void ui_update_box(update_box_t what, const char *ver)
{
	lock();
	ESP_LOGI("ui", "box: answer %d in state %d (result %d)", what, box_state, box_result);
	if (box_state == BOX_SHAKING && box_result < 0) {
		box_result = what;
		strlcpy(box_ver, ver ? ver : "", sizeof(box_ver));
	}
	unlock();
}

/* The cobweb lying in the back left corner of the floor: threads fanning out of the corner, crossed by three rings;
 * the holes between them are the cells. */
static void box_make_web(prop_poly_t *o)
{
	const float c = -(BOX_S / 2 - BOX_WALL) + 1, R[4] = {0, 28, 50, 74}, w = 2.0f;
	const int NA = 4; /* threads, the walls' two included */
	memset(o, 0, sizeof(*o));
	/* the outside: the corner and the outer ring */
	o->p[o->n++] = (prop_pt_t){c, c};
	for (int i = 0; i < NA; i++) {
		float a = (float)M_PI / 2 * i / (NA - 1);
		o->p[o->n++] = (prop_pt_t){c + R[3] * cosf(a), c + R[3] * sinf(a)};
	}
	o->ends[o->nc++] = o->n;
	/* the cells, each drawn in towards its middle by the thread's width */
	for (int r = 0; r < 3; r++)
		for (int i = 0; i < NA - 1; i++) {
			float a0 = (float)M_PI / 2 * i / (NA - 1), a1 = (float)M_PI / 2 * (i + 1) / (NA - 1);
			prop_pt_t q[4] = {{c + R[r] * cosf(a0), c + R[r] * sinf(a0)}, {c + R[r] * cosf(a1), c + R[r] * sinf(a1)},
				{c + R[r + 1] * cosf(a1), c + R[r + 1] * sinf(a1)}, {c + R[r + 1] * cosf(a0), c + R[r + 1] * sinf(a0)}};
			int n = r == 0 ? 3 : 4;
			prop_pt_t m = {0, 0};
			prop_pt_t pts[4];
			if (r == 0) {
				pts[0] = q[0];
				pts[1] = q[2];
				pts[2] = q[3];
			} else {
				memcpy(pts, q, sizeof(q));
			}
			for (int k = 0; k < n; k++) {
				m.x += pts[k].x / n;
				m.y += pts[k].y / n;
			}
			for (int k = 0; k < n; k++) {
				float dx = m.x - pts[k].x, dy = m.y - pts[k].y, l = sqrtf(dx * dx + dy * dy);
				float s = l > w * 1.5f ? w * 1.5f / l : 0.5f;
				o->p[o->n++] = (prop_pt_t){pts[k].x + dx * s, pts[k].y + dy * s};
			}
			o->ends[o->nc++] = o->n;
		}
}

/* Blocky letters on a 5 x 7 grid, strokes a unit wide, each an outline with its holes (fewer points than a
 * rectangle per stroke): only those the lid needs. Contours end at a NAN x. */
#define LETTER_END {NAN, 0}
static const struct {
	char c;
	prop_pt_t p[16];
} BOX_FONT[] = {
	{'U', {{0, 0}, {1, 0}, {1, 6}, {4, 6}, {4, 0}, {5, 0}, {5, 6}, {4, 7}, {1, 7}, {0, 6}, LETTER_END}},
	{'P', {{0, 0}, {4, 0}, {5, 1}, {5, 3}, {4, 4}, {1, 4}, {1, 7}, {0, 7}, LETTER_END, {1, 1}, {4, 1}, {4, 3}, {1, 3}, LETTER_END}},
	{'D', {{0, 0}, {4, 0}, {5, 1}, {5, 6}, {4, 7}, {0, 7}, LETTER_END, {1, 1}, {4, 1}, {4, 6}, {1, 6}, LETTER_END}},
	{'A', {{0, 1}, {1, 0}, {4, 0}, {5, 1}, {5, 7}, {4, 7}, {4, 4.5f}, {1, 4.5f}, {1, 7}, {0, 7}, LETTER_END, {1, 1}, {4, 1}, {4, 3.5f}, {1, 3.5f}, LETTER_END}},
	{'T', {{0, 0}, {5, 0}, {5, 1}, {3, 1}, {3, 7}, {2, 7}, {2, 1}, {0, 1}, LETTER_END}},
	{'E', {{0, 0}, {5, 0}, {5, 1}, {1, 1}, {1, 3}, {4, 3}, {4, 4}, {1, 4}, {1, 6}, {5, 6}, {5, 7}, {0, 7}, LETTER_END}},
	{'I', {{0, 0}, {5, 0}, {5, 1}, {3, 1}, {3, 6}, {5, 6}, {5, 7}, {0, 7}, {0, 6}, {2, 6}, {2, 1}, {0, 1}, LETTER_END}},
	{'Z', {{0, 0}, {5, 0}, {5, 1}, {1.4f, 6}, {5, 6}, {5, 7}, {0, 7}, {0, 6}, {3.6f, 1}, {0, 1}, LETTER_END}},
};

/* A line of them into o (anew), centred on (cx, top y), a grid unit px wide. */
static void box_line(prop_poly_t *o, const char *text, float cx, float y, float px)
{
	memset(o, 0, sizeof(*o));
	int n = (int)strlen(text);
	float x0 = cx - (n * 6 - 1) * px / 2;
	for (int i = 0; i < n; i++)
		for (size_t f = 0; f < sizeof(BOX_FONT) / sizeof(BOX_FONT[0]); f++) {
			if (BOX_FONT[f].c != text[i]) continue;
			const prop_pt_t *q = BOX_FONT[f].p;
			for (int k = 0; k < 16; k++) {
				if (isnan(q[k].x)) {
					if (o->nc >= PROP_CONTOURS) return;
					o->ends[o->nc++] = o->n;
					/* the letter ends where no contour follows (the rest of the table is zeros) */
					if (k + 1 >= 16 || (q[k + 1].x == 0 && q[k + 1].y == 0)) break;
					continue;
				}
				if (o->n >= PROP_PTS) return;
				o->p[o->n++] = (prop_pt_t){x0 + (i * 6 + q[k].x) * px, y + q[k].y * px};
			}
		}
}

static void build_update_page(void)
{
	upd_page = lv_obj_create(home_obj);
	lv_obj_remove_style_all(upd_page);
	lv_obj_set_size(upd_page, SCR, SCR);
	lv_obj_remove_flag(upd_page, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	prop_poly_t *sh = shapes3();
	bx = heap_caps_calloc(1, sizeof(*bx), MALLOC_CAP_SPIRAM);
	box_prop = sh && bx ? prop_create(upd_page, BOX_PROP_W, BOX_PROP_H, BOX_H) : NULL;
	if (box_prop) {
		/* the shapes: in each part's own plane, laid flat by prop_part_place (their y towards the viewer) */
		prop_poly_t *line = &sh[0], *body = &sh[1], *glint = &sh[2];
		const float S = BOX_S, I = BOX_S - 2 * BOX_WALL, O = BOX_O;
		const float flat = (float)M_PI / 2;
		const float floor_y = BOX_TOP + BOX_H - BOX_FLOOR;
		box_floor_y = floor_y;
		/* the tray: a square ring, as high as the box */
		prop_rrect(line, 0, 0, S + 2 * O, S + 2 * O, 8 + O);
		prop_rrect_hole(line, 0, 0, I - 2 * O, I - 2 * O, 2);
		prop_rrect(body, 0, 0, S, S, 8);
		prop_rrect_hole(body, 0, 0, I, I, 4);
		prop_add_part(box_prop, line, body, NULL, &BOX_CARD);
		prop_part_place(box_prop, P_TRAY, flat, 0, 0, BOX_TOP, 0);
		/* its floor */
		prop_rrect(body, 0, 0, I + 2, I + 2, 4);
		prop_add_part(box_prop, body, body, NULL, &BOX_INSIDE);
		prop_part_place(box_prop, P_FLOOR, flat, 0, 0, floor_y, 0);
		prop_part_depth(box_prop, P_FLOOR, BOX_FLOOR);
		/* the pizza: a crust, the cheese on it, four slices of pepperoni (empty until there is an update) */
		prop_disc(&bx->crust[0], 0, 0, 78 + O);
		prop_disc(&bx->crust[1], 0, 0, 78);
		prop_disc(&bx->cheese[0], 0, 0, 66 + 3);
		prop_disc(&bx->cheese[1], 0, 0, 66);
		/* one more contour each (prop_disc starts a shape over; the slices are apart, so even-odd fills them all) */
		const float px[4] = {-30, 30, -26, 28}, py[4] = {-28, -24, 30, 28};
		for (int i = 0; i < 4; i++) {
			if (!i) {
				prop_disc(&bx->pep[0], px[i], py[i], 13 + 3);
				prop_disc(&bx->pep[1], px[i], py[i], 13);
			} else {
				prop_hole(&bx->pep[0], px[i], py[i], 13 + 3);
				prop_hole(&bx->pep[1], px[i], py[i], 13);
			}
		}
		box_make_web(&bx->web);
		prop_add_part(box_prop, &box_none, &box_none, NULL, &PIZZA_CRUST);
		prop_part_place(box_prop, P_CRUST, flat, 0, 0, floor_y - 7, 0);
		prop_part_depth(box_prop, P_CRUST, 7);
		prop_add_part(box_prop, &box_none, &box_none, NULL, &PIZZA_CHEESE);
		prop_part_place(box_prop, P_CHEESE, flat, 0, 0, floor_y - 9, 0);
		prop_part_depth(box_prop, P_CHEESE, 2);
		prop_add_part(box_prop, &box_none, &box_none, NULL, &PIZZA_PEP); /* the pepperoni or the cobweb */
		/* the lid, from its hinge (y = 0 here) to the front, a little over the tray */
		const float L = S + 4;
		prop_rrect(line, 0, L / 2, L + 2 * O, L + 2 * O, 8 + O);
		prop_rrect(body, 0, L / 2, L, L, 8);
		prop_rrect(glint, -30, 20, 100, 7, 3.5f); /* along the back, clear of the words */
		prop_add_part(box_prop, line, body, glint, &BOX_CARD);
		prop_part_depth(box_prop, P_LID, BOX_LID);
		/* printed on it, reading from the hinge towards the front: a line a part */
		const float U = 4.6f, GAP = 10, top = L / 2 + 4 - (14 * U + GAP) / 2;
		box_line(body, "UPDATE", 0, top, U);
		prop_add_part(box_prop, body, body, NULL, &BOX_PRINT);
		prop_part_depth(box_prop, P_PRINT1, 1);
		box_line(body, "PIZZA", 0, top + 7 * U + GAP, U);
		prop_add_part(box_prop, body, body, NULL, &BOX_PRINT);
		prop_part_depth(box_prop, P_PRINT2, 1);
		box_contents(-1);
		box_place_lid(0);
		prop_tilt(box_prop, BOX_TILT);
		prop_scale(box_prop, BOX_SCALE);
		prop_origin(box_prop, BOX_OX, BOX_OY);
		prop_spin(box_prop, 0.55f);
		lv_obj_t *o = prop_obj(box_prop);
		lv_obj_set_pos(o, SCR / 2 - BOX_OX, (SCR / 2 - 14) - BOX_OY);
		lv_obj_add_event_cb(o, box_cb, LV_EVENT_CLICKED, NULL);
	}
	box_title = label(upd_page, "Updates", f_title, C_TEXT, 0);
	lv_obj_align(box_title, LV_ALIGN_TOP_MID, 0, 350);
	box_hint = label(upd_page, "Tap to check", f_small, C_DIM, 0);
	lv_obj_align(box_hint, LV_ALIGN_TOP_MID, 0, 390);
	set_pan(pan);
}

void ui_wifi_state(wifi_ui_t st, const char *ssid)
{
	lock();
	if (wifi_page && (int)st != wifi_st) {
		wifi_st = st;
		if (wifi_pulse) lv_timer_delete(wifi_pulse);
		wifi_pulse = NULL;
		if (st == WIFI_UI_UP) {
			wifi_light(3);
		} else if (st == WIFI_UI_JOINING) {
			wifi_step = 0;
			wifi_light(0);
			wifi_pulse = lv_timer_create(wifi_pulse_cb, 320, NULL);
		} else {
			wifi_light(-1);
		}
	}
	if (wifi_name) {
		char joining[48];
		snprintf(joining, sizeof(joining), "Joining %s", ssid ? ssid : "");
		const char *t = st == WIFI_UI_UP ? (ssid && ssid[0] ? ssid : "Connected")
				: st == WIFI_UI_OFF ? "No Wi-Fi" : ssid && ssid[0] ? joining : "Looking for Wi-Fi";
		if (strcmp(lv_label_get_text(wifi_name), t) != 0) lv_label_set_text(wifi_name, t);
	}
	unlock();
}

/* ---------- init ---------- */

void ui_init(int brightness)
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
	conn_scr = new_screen();
	lv_screen_load(conn_scr);
	/* Under every screen: black, so nothing light shows through while a screen slides away. */
	lv_obj_set_style_bg_color(lv_layer_bottom(), lv_color_black(), 0);
	lv_obj_set_style_bg_opa(lv_layer_bottom(), LV_OPA_COVER, 0);
	home_obj = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(home_obj);
	lv_obj_set_size(home_obj, SCR, SCR);
	/* no background of its own: the screen under it is hidden meanwhile (hide_under_home), the bottom layer is black */
	lv_obj_add_flag(home_obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(home_obj, LV_OBJ_FLAG_SCROLLABLE);
	build_wifi_page();
	build_yena_page();
	build_battery_page();
	build_settings_page();
	build_update_page();
	eyes_init();
	set_home(true);
	eyes_mark_font(f_big);
	hook_touch();
	lv_timer_create(idle_timer_cb, 500, NULL);
	lv_timer_create(lock_yield, 5, NULL);
	lv_display_add_event_cb(lv_display_get_default(), refr_cb, LV_EVENT_RENDER_START, NULL);
	lv_display_add_event_cb(lv_display_get_default(), refr_cb, LV_EVENT_REFR_READY, NULL);
	lv_display_add_event_cb(lv_display_get_default(), flush_ev, LV_EVENT_FLUSH_START, NULL);
	lv_display_add_event_cb(lv_display_get_default(), flush_ev, LV_EVENT_FLUSH_FINISH, NULL);
	lv_display_add_event_cb(lv_display_get_default(), flush_ev, LV_EVENT_FLUSH_WAIT_START, NULL);
	lv_display_add_event_cb(lv_display_get_default(), flush_ev, LV_EVENT_FLUSH_WAIT_FINISH, NULL);
	unlock();
}

/* Called by LVGL's task once a whole frame is drawn: the panel lights up on it and the character walks in. */
static void first_frame_cb(lv_event_t *e)
{
	lv_display_remove_event_cb_with_user_data(lv_event_get_target(e), first_frame_cb, NULL);
	lit = true;
	if (sleep_fade) {
		fade = 0;
		eyes_show();
		fade_to(FADE_FULL, FADE_EYES_MS, NULL);
		return;
	}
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
	bool r = lit && eyes_here() && fade == FADE_FULL;
	unlock();
	return r;
}
