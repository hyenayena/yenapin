/* From an icon of the home into its screen, through the dark. */
#include "lvgl.h"
#include "ui_int.h"

bool u_dive_waiting; /* the screen went dark for a screen to come (u_dive_into) */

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

void u_dive_reveal(void)
{
	u_dive_waiting = false;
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
	if (lv_screen_active() == u_conn_scr) u_set_home(true); /* nothing under the home to show */
	if (u_dive_waiting) u_dive_reveal();
}

static void dive_dark(lv_anim_t *a)
{
	(void)a;
	u_set_home(false);
	u_dive_waiting = true;
	dive_timer = lv_timer_create(dive_late, 1500, NULL);
	lv_timer_set_repeat_count(dive_timer, 1);
	app_post(EV_UI_MENU, dive_menu, NULL);
}

void u_dive_into(int menu)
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
