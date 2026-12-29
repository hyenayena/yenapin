/* The UI: how it starts. The screens and the rest are in the ui_*.c files, what they share in ui_int.h. */
#include "lvgl.h"
#include "bsp/esp-bsp.h"
#include "power.h"
#include "ui_int.h"

/* ---------- init ---------- */

void ui_init(int brightness)
{
	power_display_start();
	u_bright = brightness;
	u_lock();
	static const lv_style_prop_t props[] = {LV_STYLE_TRANSFORM_WIDTH, LV_STYLE_TRANSFORM_HEIGHT, LV_STYLE_BG_COLOR, 0};
	static lv_style_transition_dsc_t tr;
	lv_style_transition_dsc_init(&tr, props, lv_anim_path_ease_out, 140, 0, NULL);
	lv_style_init(&u_st_anim);
	lv_style_set_transition(&u_st_anim, &tr);
	u_f_small = u_ttf(false, 18, &lv_font_montserrat_20);
	u_f_body = u_ttf(false, 22, &lv_font_montserrat_20);
	u_f_key = u_ttf(false, 24, &lv_font_montserrat_20);
	u_f_title = u_ttf(true, 28, &lv_font_montserrat_28);
	u_f_big = u_ttf(true, 40, &lv_font_montserrat_40);
	u_build_chat();
	u_conn_scr = u_new_screen();
	lv_screen_load(u_conn_scr);
	/* Under every screen: black, so nothing light shows through while a screen slides away. */
	lv_obj_set_style_bg_color(lv_layer_bottom(), lv_color_black(), 0);
	lv_obj_set_style_bg_opa(lv_layer_bottom(), LV_OPA_COVER, 0);
	u_home_obj = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(u_home_obj);
	lv_obj_set_size(u_home_obj, SCR, SCR);
	/* no background of its own: the screen under it is hidden meanwhile (hide_under_home), the bottom layer is black */
	lv_obj_add_flag(u_home_obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(u_home_obj, LV_OBJ_FLAG_SCROLLABLE);
	u_build_wifi_page();
	u_build_yena_page();
	u_build_battery_page();
	u_build_settings_page();
	u_build_update_page();
	sip_init(u_home_obj, u_sip_want);
	eyes_init();
	u_set_home(true);
	eyes_mark_font(u_f_big);
	u_hook_touch();
	lv_timer_create(u_idle_timer_cb, 500, NULL);
	lv_timer_create(u_lock_yield, 5, NULL);
	lv_display_add_event_cb(lv_display_get_default(), u_refr_cb, LV_EVENT_RENDER_START, NULL);
	lv_display_add_event_cb(lv_display_get_default(), u_refr_cb, LV_EVENT_REFR_READY, NULL);
	lv_display_add_event_cb(lv_display_get_default(), u_flush_ev, LV_EVENT_FLUSH_START, NULL);
	lv_display_add_event_cb(lv_display_get_default(), u_flush_ev, LV_EVENT_FLUSH_FINISH, NULL);
	lv_display_add_event_cb(lv_display_get_default(), u_flush_ev, LV_EVENT_FLUSH_WAIT_START, NULL);
	lv_display_add_event_cb(lv_display_get_default(), u_flush_ev, LV_EVENT_FLUSH_WAIT_FINISH, NULL);
	u_unlock();
}

/* Called by LVGL's task once a whole frame is drawn: the panel lights up on it and the character walks in. */
static void first_frame_cb(lv_event_t *e)
{
	lv_display_remove_event_cb_with_user_data(lv_event_get_target(e), first_frame_cb, NULL);
	u_lit = true;
	if (u_sleep_fade) {
		u_fade = 0;
		eyes_show();
		u_fade_to(FADE_FULL, FADE_EYES_MS, NULL);
		return;
	}
	u_apply_brightness();
	eyes_arrive();
}

void ui_start(void)
{
	u_lock();
	eyes_settle();
	lv_display_t *d = lv_display_get_default();
	lv_display_add_event_cb(d, first_frame_cb, LV_EVENT_REFR_READY, NULL);
	lv_obj_invalidate(lv_screen_active());
	u_unlock();
}

bool ui_arrived(void)
{
	u_lock();
	bool r = u_lit && eyes_here() && u_fade == FADE_FULL;
	u_unlock();
	return r;
}
