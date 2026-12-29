/* The home's page of the link to yena: a paw, the pairing code. */
#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "ui_int.h"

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
	prop_poly_t *sh = u_shapes3();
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
	else u_dive_into(MENU_SERVER);
}

void u_build_yena_page(void)
{
	u_yena_page = lv_obj_create(u_home_obj);
	lv_obj_remove_style_all(u_yena_page);
	lv_obj_set_size(u_yena_page, SCR, SCR);
	lv_obj_remove_flag(u_yena_page, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	paw_build_prop(u_yena_page);
	lv_obj_t *paw = prop_obj(paw_prop);
	if (paw) {
		lv_obj_align(paw, LV_ALIGN_CENTER, 0, PAW_Y);
		lv_obj_add_event_cb(paw, yena_open_cb, LV_EVENT_CLICKED, NULL);
	}
	u_yena_text = u_label(u_yena_page, "", u_f_title, C_TEXT, 320);
	lv_obj_align(u_yena_text, LV_ALIGN_TOP_MID, 0, 350);
	lv_obj_t *hint = yena_hint = u_label(u_yena_page, "Tap for the server", u_f_small, C_DIM, 0);
	lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 390);
	pair_box = lv_obj_create(u_yena_page);
	lv_obj_remove_style_all(pair_box);
	lv_obj_set_size(pair_box, 400, LV_SIZE_CONTENT);
	lv_obj_remove_flag(pair_box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_flex_flow(pair_box, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(pair_box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(pair_box, 8, 0);
	lv_obj_align(pair_box, LV_ALIGN_TOP_MID, 0, 214);
	u_label(pair_box, "To pair, run in Yena", u_f_small, C_DIM, 320);
	pair_cmd = u_label(pair_box, "", u_f_body, C_TEXT, 400);
	pair_code = u_label(pair_box, "", u_f_big, C_ACCENT, 400);
	pair_server = u_label(pair_box, "", u_f_small, C_DIM, 300);
	lv_label_set_long_mode(pair_server, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_height(pair_server, 24); /* one line: DOTS wraps first */
	lv_obj_add_flag(pair_box, LV_OBJ_FLAG_HIDDEN);
	u_set_pan(u_pan);
}

void ui_pairing(const char *code, const char *server, bool cancel)
{
	u_lock();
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
		u_pairing = on;
		if (on) lv_display_trigger_activity(NULL); /* its time starts now */
		lv_obj_t *paw = prop_obj(paw_prop);
		prop_scale(paw_prop, on ? PAW_PAIR_SCALE : 1);
		if (paw) lv_obj_align(paw, LV_ALIGN_CENTER, 0, on ? PAW_PAIR_Y : PAW_Y);
		if (on) {
			lv_obj_remove_flag(pair_box, LV_OBJ_FLAG_HIDDEN);
			lv_obj_add_flag(u_yena_text, LV_OBJ_FLAG_HIDDEN);
		} else {
			lv_obj_add_flag(pair_box, LV_OBJ_FLAG_HIDDEN);
			lv_obj_remove_flag(u_yena_text, LV_OBJ_FLAG_HIDDEN);
		}
	}
	u_unlock();
}

void ui_yena_state(int lit, bool busy, const char *text)
{
	u_lock();
	if (u_yena_page && !u_ota_on && (lit != yena_lit || busy != yena_busy)) {
		yena_lit = lit;
		yena_busy = busy;
		paw_light(lit);
		if (busy && !u_yena_pulse) u_yena_pulse = lv_timer_create(yena_pulse_cb, 400, NULL);
		if (!busy && u_yena_pulse) {
			lv_timer_delete(u_yena_pulse);
			u_yena_pulse = NULL;
		}
	}
	if (u_yena_text && strcmp(lv_label_get_text(u_yena_text), text) != 0) lv_label_set_text(u_yena_text, text);
	u_unlock();
}
