/* The battery: on the chat screen, on the home's page, and the sips for the cable. */
#include <stdio.h>
#include "lvgl.h"
#include "ui_int.h"

battery_t u_bat;
/* The cable came: a few sips for it, still to be had (since plugged_at) or under way (since sips_at). */
static enum { SIPS_NO, SIPS_DUE, SIPS_ON } sips;
static uint32_t plugged_at, sips_at;

/* ---------- battery ---------- */

#define BAT_H 28

static lv_obj_t *bat_box, *bat_fill, *bat_text, *bat_bolt;

static uint32_t bat_color(battery_t b)
{
	if (b.power) return C_OK;
	if (b.percent <= 15) return C_BAD;
	if (b.percent <= 30) return C_ACCENT;
	return C_OK;
}

void u_build_battery(lv_obj_t *parent)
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

	bat_text = u_label(body, "", u_f_small, C_TEXT, 0);
	lv_obj_align(bat_text, LV_ALIGN_CENTER, 0, 0);

	bat_bolt = u_label(body, LV_SYMBOL_CHARGE, &lv_font_montserrat_14, C_TEXT, 0);
	lv_obj_align(bat_bolt, LV_ALIGN_LEFT_MID, -1, 0);
	lv_obj_add_flag(bat_bolt, LV_OBJ_FLAG_HIDDEN);
}

void ui_battery(battery_t b)
{
	u_lock();
	u_bat = b;
	if (b.plugged) {
		sips = SIPS_DUE;
		plugged_at = lv_tick_get();
		lv_display_trigger_activity(NULL); /* and out of the dark, to be seen */
	} else if (!b.power) sips = SIPS_NO;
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
	u_bat_page_update();
	u_unlock();
}

#define SIPS_MS 7000       /* two drinks */
#define SIPS_WAIT_MS 20000 /* later nobody would know what they are for */
/* What the character does with the straw now (sip.h). */
sip_t u_sip_want(void)
{
	if (!u_home || u_pan != 0 || u_dimmed || u_leaving || u_turning || !u_lit || !eyes_here() || eyes_mooded() || u_waiting()) return SIP_NO;
	if (!u_bat.known || !u_bat.power) return SIP_UNPLUGGED;
	sip_cup(100 - u_bat.percent);
	/* The cable is always drunk to, on a full battery and before the charging has begun too: a few sips from when the
	 * eyes are first there to do it. */
	if (sips == SIPS_DUE) {
		sips = lv_tick_elaps(plugged_at) < SIPS_WAIT_MS ? SIPS_ON : SIPS_NO;
		sips_at = lv_tick_get();
	}
	if (sips == SIPS_ON && lv_tick_elaps(sips_at) > SIPS_MS) sips = SIPS_NO;
	return u_bat.charging || sips == SIPS_ON ? SIP_DRINK : SIP_FULL;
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
	prop_poly_t *sh = u_shapes3();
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
	prop_paint(bat_prop, bat_fill_part, u_bat.power ? &BAT_BLUE : pct <= 15 ? &BAT_RED : pct <= 35 ? &BAT_YELLOW : &BAT_GREEN);
}

static void bat_build_prop(lv_obj_t *parent)
{
	bat_prop = prop_create(parent, BAT_PIC_W, BAT_PIC_H, 26);
	if (!bat_prop) return;
	prop_poly_t *sh = u_shapes3();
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

void u_bat_page_update(void)
{
	if (!u_bat_page) return;
	char buf[24];
	if (u_debug && u_bat.known && u_bat.mv > 0) {
		lv_label_set_text_fmt(bat_dbg, "%d mV", u_bat.mv);
		lv_obj_remove_flag(bat_dbg, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_obj_add_flag(bat_dbg, LV_OBJ_FLAG_HIDDEN);
	}
	if (!u_bat.known) {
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
	lv_label_set_text_fmt(bat_pct, "%d%%", u_bat.percent);
	if (u_bat.power) {
		lv_label_set_text(bat_chg, u_bat.charging ? "Charging" : "On USB power");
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
	int shown = u_bat.percent | (u_bat.power ? 0x100 : 0);
	if (bat_shown != shown) bat_charge(u_bat.percent);
	bat_shown = shown;
}

void ui_battery_est(battery_est_t e)
{
	u_lock();
	bat_est = e;
	u_bat_page_update();
	u_unlock();
}

void u_build_battery_page(void)
{
	u_bat_page = lv_obj_create(u_home_obj);
	lv_obj_remove_style_all(u_bat_page);
	lv_obj_set_size(u_bat_page, SCR, SCR);
	lv_obj_remove_flag(u_bat_page, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	bat_build_prop(u_bat_page);
	/* the battery on the left with its percent (the one thing that stands out) under it; the rest on its right */
	if (bat_prop) lv_obj_align(prop_obj(bat_prop), LV_ALIGN_CENTER, -100, -26);
	bat_pct = u_label(u_bat_page, "", u_f_big, C_TEXT, 0);
	lv_obj_align(bat_pct, LV_ALIGN_TOP_MID, -100, 288);
	const int x = 252;
	bat_k1 = u_label(u_bat_page, "", u_f_small, C_DIM, 0);
	lv_obj_align(bat_k1, LV_ALIGN_TOP_LEFT, x, 172);
	bat_l1 = u_label(u_bat_page, "", u_f_small, C_DIM, 0);
	lv_obj_align(bat_l1, LV_ALIGN_TOP_LEFT, x, 196);
	bat_k2 = u_label(u_bat_page, "", u_f_small, C_DIM, 0);
	lv_obj_align(bat_k2, LV_ALIGN_TOP_LEFT, x, 234);
	bat_l2 = u_label(u_bat_page, "", u_f_small, C_DIM, 0);
	lv_obj_align(bat_l2, LV_ALIGN_TOP_LEFT, x, 258);
	bat_chg = u_label(u_bat_page, "", u_f_small, C_DIM, 0);
	lv_obj_align(bat_chg, LV_ALIGN_TOP_MID, 0, 394);
	bat_page_bolt = u_label(u_bat_page, LV_SYMBOL_CHARGE, &lv_font_montserrat_28, 0xFFD43B, 0);
	lv_obj_align(bat_page_bolt, LV_ALIGN_TOP_MID, 0, 420);
	bat_dbg = u_label(u_bat_page, "", &lv_font_unscii_16, C_TERM, 0);
	lv_obj_align(bat_dbg, LV_ALIGN_TOP_MID, 0, 364);
	u_bat_page_update();
	u_set_pan(u_pan);
}
