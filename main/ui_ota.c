/* The update under way: a slice of pizza eaten bite by bite. */
#include "lvgl.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "slice.h"
#include "ui_int.h"

bool u_ota_on; /* an update runs: no input, nothing else drawn (ui_ota) */

/* ---------- OTA: a slice of pizza eaten bite by bite ----------
 * The slice (slice.c) goes bite by bite from the tip to the crust as the download goes, the percent under it. At 100 %
 * the last bite takes the crust and the screen fades to dark; ota.c restarts the pin after that. */
#define OTA_LAST_BITE_MS 400
#define OTA_FADE_MS 1400

static lv_obj_t *ota_scr, *ota_slice, *ota_pct;
static int ota_shown = -1;

static void ota_fade_cb(void *o, int32_t v)
{
	(void)o;
	bsp_display_brightness_set(v);
}

/* Nothing else is drawn or taken in from here on: the eyes and the props stop, touch and the button are off, the
 * screen stays lit; the update ends in a restart. */
static void ota_enter(void)
{
	u_ota_on = true;
	for (lv_indev_t *in = lv_indev_get_next(NULL); in; in = lv_indev_get_next(in)) lv_indev_enable(in, false);
	if (u_confirm_obj) {
		lv_obj_delete_async(u_confirm_obj);
		u_confirm_obj = NULL;
	}
	if (u_wifi_pulse) {
		lv_timer_delete(u_wifi_pulse);
		u_wifi_pulse = NULL;
	}
	if (u_yena_pulse) {
		lv_timer_delete(u_yena_pulse);
		u_yena_pulse = NULL;
	}
	u_set_home(false);
	eyes_hide();
	eyes_pause(true);
	u_dimmed = false;
	u_leaving = false;
	u_fade_stop();
	u_apply_brightness();
	ota_scr = u_new_screen();
	prop_drop_all(); /* the slice and the download need the memory; whatever comes of it, the pin restarts */
	ota_slice = slice_create(ota_scr);
	if (ota_slice) lv_obj_align(ota_slice, LV_ALIGN_TOP_MID, 0, 52);
	ota_pct = u_label(ota_scr, "0%", u_f_big, C_TEXT, 0);
	lv_obj_align(ota_pct, LV_ALIGN_BOTTOM_MID, 0, -44);
	u_load(ota_scr, EYES_CENTER);
}

void ui_ota(int pct)
{
	u_lock();
	if (!u_ota_on) ota_enter();
	pct = LV_CLAMP(0, pct, 100);
	if (pct > ota_shown) {
		bool first = ota_shown < 0;
		ota_shown = pct;
		lv_label_set_text_fmt(ota_pct, "%d%%", pct);
		slice_bites(pct * SLICE_BITES / 100, !first);
		if (pct == 100) {
			lv_anim_t f;
			lv_anim_init(&f);
			lv_anim_set_var(&f, ota_scr);
			lv_anim_set_exec_cb(&f, ota_fade_cb);
			lv_anim_set_values(&f, u_dimmed || !u_lit ? 0 : u_bright, 0);
			lv_anim_set_delay(&f, OTA_LAST_BITE_MS);
			lv_anim_set_duration(&f, OTA_FADE_MS);
			lv_anim_set_path_cb(&f, lv_anim_path_ease_in_out);
			lv_anim_start(&f);
		}
	}
	u_unlock();
}

void ui_ota_fail(const char *why)
{
	u_lock();
	if (!u_ota_on) ota_enter();
	lv_anim_delete(ota_scr, NULL);
	u_apply_brightness();
	if (ota_slice) lv_obj_add_flag(ota_slice, LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_flag(ota_pct, LV_OBJ_FLAG_HIDDEN);
	lv_obj_t *t = u_label(ota_scr, "Update failed", u_f_title, C_TEXT, 360);
	lv_obj_align(t, LV_ALIGN_CENTER, 0, -40);
	lv_obj_t *w = u_label(ota_scr, why ? why : "", u_f_small, C_DIM, 340);
	lv_obj_align(w, LV_ALIGN_CENTER, 0, 20);
	lv_obj_t *r = u_label(ota_scr, "Restarting", u_f_small, C_DIM, 0);
	lv_obj_align(r, LV_ALIGN_CENTER, 0, 80);
	u_unlock();
}
