/* Where the time goes: the debug mode's frame counter and its log. */
#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "perf.h"
#include "ui_int.h"

perf_t perf_refr, perf_eyes, perf_prop;
static int64_t refr_t0;

/* ---------- debug mode ---------- */

bool u_debug;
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
	u_lock();
	u_debug = on;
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
	u_bat_page_update();
	u_unlock();
}

/* debug mode: where a frame's time goes, in waiting for the panel (the SPI still sending the last piece), in the
 * flush calls themselves, and the pixels sent */
static int64_t wait_us, wait_t0, flush_us, flush_t0, flush_px, flush_n;

void u_flush_ev(lv_event_t *e)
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

void u_refr_cb(lv_event_t *e)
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
		bool turning = u_swiping() || (u_pan % SCR) != 0;
		/* only the late ones: a line per frame cost the core time of its own */
		if (u_debug && turning && last_ready && now - last_ready > 1000LL * (1000 / u_fps_lock + 12))
			ESP_LOGW("jank", "gap %d ms: frame %d ms (wait %d, flush calls %d, %d px in %d), eyes %d ms, prop %d ms, touch %d ms, u_pan %d",
				(int)((now - last_ready) / 1000), (int)((now - refr_t0) / 1000), (int)(wait_us / 1000), (int)(flush_us / 1000),
				(int)flush_px, (int)flush_n, (int)((perf_eyes.us - eyes_us0) / 1000),
				(int)((perf_prop.us - prop_us0) / 1000), (int)(u_touch_max_us / 1000), u_pan);
		u_touch_max_us = 0;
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

void u_perf_log(void)
{
	static int64_t since;
	int64_t now = esp_timer_get_time();
	if (now - since < 5000000) return;
	float sec = (now - since) / 1e6f;
	since = now;
	if (!perf_refr.n && !perf_eyes.n && !perf_prop.n) return;
	char buf[160] = "";
	/* in debug mode only: a line on the console costs time of its own (and the jank log reads the counts) */
	if (!u_debug) return;
	perf_line(buf, sizeof buf, "panel", &perf_refr, sec);
	perf_line(buf, sizeof buf, "eyes", &perf_eyes, sec);
	perf_line(buf, sizeof buf, "prop", &perf_prop, sec);
	ESP_LOGI("perf", "%s", buf);
}
