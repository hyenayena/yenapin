/* The light of the screen: its fades, falling asleep and waking, the empty battery. */
#include "lvgl.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "esp_random.h"
#include "ui_int.h"

int u_bright = 80;
bool u_dimmed = false; /* the screen is dark */
bool u_leaving = false; /* the character is on its way out; the screen goes dark when it is gone */
bool u_sleep_fade; /* how the pin falls asleep and wakes this time: the screen fades (else the character walks off and back in) */
#define FADE_SLEEP_MS 1200 /* into the sleep */
int32_t u_fade = FADE_FULL; /* the light of the screen now, of what is set */
bool u_turning; /* the screen fades, the eyes come after it (u_turn_to_eyes) */
bool u_lit = false; /* the first frame is on the panel: until then it stays dark (no flash of what it held) */

/* ---------- backlight ---------- */

/* Brightness is a panel command on the display's SPI bus, which LVGL's task uses for every frame: call this only with
 * the display lock held (two tasks on the panel at once wait for each other forever). */
void u_apply_brightness(void)
{
	/* squared: even steps to the eye (light itself in even steps seems to jump near the dark) */
	int v = (u_bright * u_fade * u_fade + FADE_FULL * FADE_FULL - 1) / (FADE_FULL * FADE_FULL);
	bsp_display_brightness_set(u_dimmed || !u_lit ? 0 : v);
}

static void fade_exec(void *var, int32_t v)
{
	(void)var;
	u_fade = v;
	u_apply_brightness();
}

/* The whole screen glides to a level of light: 0 dark, FADE_FULL as bright as set; then done (may be NULL). */
void u_fade_to(int level, int ms, lv_anim_completed_cb_t done)
{
	lv_anim_delete(&u_fade, fade_exec);
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, &u_fade);
	lv_anim_set_exec_cb(&a, fade_exec);
	lv_anim_set_values(&a, u_fade, level);
	lv_anim_set_duration(&a, ms);
	if (done) lv_anim_set_completed_cb(&a, done);
	lv_anim_start(&a);
}

/* Full light at once, nothing pending. */
void u_fade_stop(void)
{
	lv_anim_delete(&u_fade, fade_exec);
	u_fade = FADE_FULL;
	u_turning = false;
}

#define HOME_AFTER_MS 60000
static uint32_t dark_after_ms = SCREEN_OFF_DEFAULT * 1000;
#define PAIR_LIT_MS (10u * 60 * 1000) /* yena takes a code for 10 minutes */
bool u_pairing; /* a pairing code shows under the paw */

/* The screen lights up and the character comes back (also when it was only on its way out). */
void u_wake(void)
{
	bool was_dark = u_dimmed;
	u_dimmed = false;
	u_leaving = false;
	eyes_pause(false);
	if (u_sleep_fade) {
		if (was_dark) eyes_show();
		if (was_dark) u_fade = 0;
		u_fade_to(FADE_FULL, FADE_EYES_MS, NULL);
		return;
	}
	u_fade_stop();
	if (was_dark) u_apply_brightness();
	eyes_arrive();
}

static void go_dark(void)
{
	u_leaving = false;
	u_dimmed = true;
	u_pan_reset(); /* it comes back on the eyes */
	eyes_pause(true);
	bsp_display_brightness_set(0);
	/* The app puts the pin to sleep now, unless something must keep running. */
	app_post(EV_UI_DARK, 0, NULL);
}

static void sleep_dark_cb(lv_anim_t *a)
{
	(void)a;
	if (u_leaving) go_dark();
}

void u_idle_timer_cb(lv_timer_t *t)
{
	u_perf_log();
	if (u_ota_on) return;
	if (u_busy) lv_display_trigger_activity(NULL);
	uint32_t idle = lv_display_get_inactive_time(NULL);
	/* Untouched for a minute: back to the eyes, unless something waits for an answer or text is being typed. */
	if (!u_home && idle > HOME_AFTER_MS && !u_waiting()) u_set_home(true);
	/* a page of the home stays as long as it is looked at (it went back to the eyes after a while: the battery or an
	 * update being waited for went away); only the screen going dark brings the eyes back */
	/* No dim step: full brightness until the character walks off into the pin, then dark (AMOLED burn-in). */
	/* A pairing code is read and typed elsewhere: it stays lit for as long as it lives. */
	/* Debug mode: it never falls asleep (asleep it is gone from USB too). */
	if (!u_debug && !u_dimmed && !u_leaving && idle > (u_pairing ? LV_MAX(dark_after_ms, PAIR_LIT_MS) : dark_after_ms)) {
		u_leaving = true;
		u_sleep_fade = esp_random() & 1; /* one or the other, by chance */
		if (u_sleep_fade) u_fade_to(0, FADE_SLEEP_MS, sleep_dark_cb);
		else eyes_leave();
	} else if (u_leaving && idle < 1000) {
		u_wake();
	} else if (u_leaving && !lv_anim_get(&u_fade, fade_exec) && (eyes_gone() || u_pan != 0)) {
		/* on another page of the home the eyes are held (eyes_pan) and nobody would see them walk: dark at once */
		go_dark();
	} else if (u_dimmed && idle < 1000) {
		u_wake();
	}
}

void ui_brightness(int pct)
{
	u_lock();
	u_bright = pct < 5 ? 5 : pct > 100 ? 100 : pct;
	u_apply_brightness();
	u_unlock();
}

void ui_wake_fade(bool on)
{
	u_lock();
	u_sleep_fade = on;
	u_unlock();
}

bool ui_slept_fade(void) { return u_sleep_fade; }

void ui_screen_off(int sec)
{
	u_lock();
	dark_after_ms = (uint32_t)(sec < 15 ? 15 : sec > 3600 ? 3600 : sec) * 1000;
	u_unlock();
}

void ui_button(void)
{
	u_lock();
	if (u_ota_on) {
		u_unlock();
		return;
	}
	if (u_dimmed || u_leaving) {
		/* The first press wakes a dark screen (or calls the character back on its way out). */
		lv_display_trigger_activity(NULL);
		u_wake();
	} else {
		lv_display_trigger_activity(NULL);
		bool eyes = u_home && u_pan == 0;
		if (u_turning) {
			/* pressed again before it was dark: stays where it was */
			u_turning = false;
			u_fade_to(FADE_FULL, FADE_TURN_MS, NULL);
		} else if (lv_screen_active() == u_conn_scr && eyes) {
			/* connecting: from the eyes to what it is at */
			u_pan_to(-SCR * u_conn_page);
			u_conn_auto = true;
		} else {
			/* with voice or while connecting there is nothing under the eyes: the key brings them back from any of the
			 * home's pages */
			bool on = !u_home || lv_screen_active() == u_conn_scr || (u_voice_on && lv_screen_active() == u_chat_scr);
			if (on && !eyes) u_turn_to_eyes();
			else u_set_home(on);
		}
	}
	u_unlock();
}

bool ui_dark(void)
{
	u_lock();
	bool d = u_dimmed;
	u_unlock();
	return d;
}

/* The battery is empty: a small dim sad face and the battery with its percent on black, nothing else, the panel
 * nearly off. */
void ui_empty(int percent)
{
	u_lock();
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
	u_dimmed = false;
	u_leaving = false;
	u_fade_stop();
	bsp_display_brightness_set(20);
	u_unlock();
}

void ui_wake(void)
{
	u_lock();
	lv_display_trigger_activity(NULL);
	if (u_dimmed || u_leaving) u_wake();
	u_unlock();
}
