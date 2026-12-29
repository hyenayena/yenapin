/* Wi-Fi: the list of networks and the home's page. */
#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "ui_int.h"

static void wifi_pick_cb(lv_event_t *e)
{
	lv_obj_t *b = lv_event_get_target_obj(e);
	const char *ssid = lv_label_get_text(lv_obj_get_child(b, 0));
	app_post(EV_UI_WIFI_PICK, (int)(intptr_t)lv_event_get_user_data(e), app_strdup(ssid));
}

static void rescan_cb(lv_event_t *e) { app_post(EV_UI_WIFI_RESCAN, 0, NULL); }

void ui_wifi_list(const wifi_scan_t *scan)
{
	u_lock();
	lv_obj_t *s = u_new_screen();
	lv_obj_t *list = u_round_list(s);
	u_label(list, "Wi-Fi", u_f_small, C_DIM, 0);
	if (!scan) {
		u_label(list, "Looking for networks", u_f_body, C_DIM, 300);
	} else {
		if (scan->count == 0) u_label(list, "No networks found", u_f_body, C_DIM, 300);
		for (int i = 0; i < scan->count; i++) {
			const wifi_ap_t *ap = &scan->aps[i];
			lv_obj_t *b = u_button(list, ap->ssid, 320, 60, ap->saved ? C_USER : C_FAINT, C_TEXT);
			lv_obj_t *l = lv_obj_get_child(b, 0);
			lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
			lv_obj_set_width(l, 220);
			lv_obj_align(l, LV_ALIGN_LEFT_MID, 8, 0);
			const char *bars = ap->rssi > -60 ? LV_SYMBOL_WIFI : ap->rssi > -75 ? LV_SYMBOL_WIFI : LV_SYMBOL_WARNING;
			lv_obj_t *icon = u_label(b, ap->secure ? LV_SYMBOL_EYE_CLOSE : bars, &lv_font_montserrat_20, C_DIM, 0);
			lv_obj_align(icon, LV_ALIGN_RIGHT_MID, -8, 0);
			lv_obj_add_event_cb(b, wifi_pick_cb, LV_EVENT_CLICKED, (void *)(intptr_t)(ap->secure && !ap->saved ? 1 : 0));
		}
		lv_obj_t *r = u_button(list, LV_SYMBOL_REFRESH "  Rescan", 220, 60, C_BG, C_ACCENT);
		lv_obj_add_event_cb(r, rescan_cb, LV_EVENT_CLICKED, NULL);
	}
	u_load(s, EYES_TOP);
	u_unlock();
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

static void wifi_build_prop(lv_obj_t *parent)
{
	static const float R[3] = {52, 94, 136};
	const float h = WIFI_STROKE / 2;
	wifi_prop = prop_create(parent, WIFI_W, WIFI_H, 26);
	if (!wifi_prop) return;
	prop_poly_t *sh = u_shapes3();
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
	u_wifi_step = (u_wifi_step + 1) % 5;
	wifi_light(u_wifi_step > 3 ? 3 : u_wifi_step);
}

static void wifi_open_cb(lv_event_t *e)
{
	(void)e;
	u_dive_into(MENU_WIFI);
}

void u_build_wifi_page(void)
{
	u_wifi_page = lv_obj_create(u_home_obj);
	lv_obj_remove_style_all(u_wifi_page);
	lv_obj_set_size(u_wifi_page, SCR, SCR);
	lv_obj_remove_flag(u_wifi_page, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	wifi_build_prop(u_wifi_page);
	lv_obj_t *logo = prop_obj(wifi_prop);
	if (logo) {
		/* in the middle of the pin: the logo's own middle (the waves' top to the dot's bottom) is 8 px above its centre */
		lv_obj_align(logo, LV_ALIGN_CENTER, 0, 8);
		lv_obj_add_event_cb(logo, wifi_open_cb, LV_EVENT_CLICKED, NULL);
	}
	u_wifi_name = u_label(u_wifi_page, "", u_f_title, C_TEXT, 320);
	lv_label_set_long_mode(u_wifi_name, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_align(u_wifi_name, LV_ALIGN_TOP_MID, 0, 350);
	lv_obj_t *hint = u_label(u_wifi_page, "Tap for networks", u_f_small, C_DIM, 0);
	lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 390);
	u_set_pan(0);
}

void ui_wifi_state(wifi_ui_t st, const char *ssid)
{
	u_lock();
	if (u_wifi_page && (int)st != u_wifi_st) {
		u_wifi_st = st;
		if (u_wifi_pulse) lv_timer_delete(u_wifi_pulse);
		u_wifi_pulse = NULL;
		if (st == WIFI_UI_UP) {
			wifi_light(3);
		} else if (st == WIFI_UI_JOINING) {
			u_wifi_step = 0;
			wifi_light(0);
			u_wifi_pulse = lv_timer_create(wifi_pulse_cb, 320, NULL);
		} else {
			wifi_light(-1);
		}
	}
	if (u_wifi_name) {
		char joining[48];
		snprintf(joining, sizeof(joining), "Joining %s", ssid ? ssid : "");
		const char *t = st == WIFI_UI_UP ? (ssid && ssid[0] ? ssid : "Connected")
				: st == WIFI_UI_OFF ? "No Wi-Fi" : ssid && ssid[0] ? joining : "Looking for Wi-Fi";
		if (strcmp(lv_label_get_text(u_wifi_name), t) != 0) lv_label_set_text(u_wifi_name, t);
	}
	u_unlock();
}
