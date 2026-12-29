/* Touches: the swipe that turns the home's pages and the one from the left edge back. */
#include <math.h>
#include <stdlib.h>
#include "lvgl.h"
#include "esp_timer.h"
#include "ui_int.h"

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
int64_t u_touch_max_us;

/* ---------- swipe from the left edge: back ---------- */

/* The left edge of the round panel at height y. */
static int edge_x(int y)
{
	float r = SCR / 2.0f, d = (float)(y - CX);
	float half = r * r > d * d ? sqrtf(r * r - d * d) : 0;
	return CX - (int)half;
}

bool u_swiping(void) { return sw.engaged; }

/* What a swipe moves: the confirmation when one is open, else the screen, unless the screen has nowhere to go back. */
static lv_obj_t *swipe_target(void)
{
	if (u_home || ui_ask_open()) return NULL;
	if (u_confirm_obj) return u_confirm_obj;
	lv_obj_t *a = lv_screen_active();
	if (a == u_chat_scr || u_ota_on) return NULL;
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
	if (o == u_confirm_obj) {
		lv_obj_delete_async(u_confirm_obj);
		u_confirm_obj = NULL;
		return;
	}
	if (o == u_kb_scr) u_kb_cancel();
	else app_post(EV_UI_BACK, 0, NULL);
	/* If nothing replaces the screen, bring it back. */
	lv_timer_create(settle_cb, 700, NULL);
}

static void swipe_read(lv_indev_t *indev, lv_indev_data_t *data)
{
	int64_t tt = esp_timer_get_time();
	touch_read(indev, data);
	tt = esp_timer_get_time() - tt;
	if (tt > u_touch_max_us) u_touch_max_us = tt;
	int x = data->point.x, y = data->point.y;
	bool pressed = data->state == LV_INDEV_STATE_PRESSED;
	/* A touch wakes the screen at once; on a dark screen it does nothing else (nothing under the finger fires). */
	if (pressed && !sw.down && (u_dimmed || u_leaving)) {
		bool dark = u_dimmed;
		u_wake();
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
		sw.pager = u_home && !ui_ask_open() && !u_confirm_obj && u_wifi_page;
		sw.base = u_pan;
		sw.p0 = u_pan;
		sw.ly = y;
		sw.lt = lv_tick_get();
		sw.vy = 0;
		if (u_pan == 0) eyes_look(x, y);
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
			u_conn_auto = false;
			lv_indev_wait_release(indev);
			lv_anim_delete(u_wifi_page, u_pan_exec);
			/* the whole way from the touch counts (it was all one swipe): the page catches up with the finger */
			sw.base = u_pan - dy;
			u_dragging = true;
		}
		if (sw.engaged) {
			sw.dx = dy; /* along the swipe */
			int v = sw.base + dy;
			/* a little give past either end */
			const int last = -(PAGES - 1) * SCR;
			if (v > 0) v /= 4;
			if (v < last) v = last + (v - last) / 4;
			u_set_pan(v);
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
			u_conn_auto = false;
			sw.dx = dy;
			sw.vy = dy < 0 ? -1 : 1;
		}
		if (sw.engaged && sw.pager) {
			sw.engaged = false;
			u_dragging = false;
			/* 40 px, or a finger still moving at release, turns one page; a slow drag ends on the nearer one */
			int from = (-sw.p0 + SCR / 2) / SCR;
			bool next = sw.dx < -40 || sw.vy < -0.3f, prev = sw.dx > 40 || sw.vy > 0.3f;
			int page = next && !prev ? from + 1 : prev && !next ? from - 1 : (-u_pan + SCR / 2) / SCR;
			u_pan_to(-SCR * LV_CLAMP(0, page, PAGES - 1));
		} else if (sw.engaged) {
			sw.engaged = false;
			if (sw.dx > 110) slide(sw.target, SCR, 160, back_done);
			else slide(sw.target, 0, 220, NULL);
		}
	}
}

/* The touches go through swipe_read from now on. */
void u_hook_touch(void)
{
	for (lv_indev_t *in = lv_indev_get_next(NULL); in; in = lv_indev_get_next(in)) {
		if (lv_indev_get_type(in) != LV_INDEV_TYPE_POINTER) continue;
		touch_read = lv_indev_get_read_cb(in);
		if (touch_read) lv_indev_set_read_cb(in, swipe_read);
		return;
	}
}
