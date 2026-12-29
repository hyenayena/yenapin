#pragma once
/* What the files of the UI (ui*.c) share among themselves; ui.h is what the rest of the pin calls. The names begin with
 * u_, for the linker shows them to the whole firmware. Every u_* function is called with the display lock held (u_lock). */
#include "lvgl.h"
#include "app.h"
#include "eyes.h"
#include "prop.h"
#include "sip.h"
#include "ui.h"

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

/* Content of a screen starts below the eyes. */
#define TOP (EYES_TOP_BOTTOM + 4)

/* ui_kit.c */
extern lv_font_t *u_f_small, *u_f_body, *u_f_title, *u_f_big, *u_f_key;
extern lv_style_t u_st_anim;
void u_lock(void);
void u_unlock(void);
void u_lock_yield(lv_timer_t *t);
lv_font_t *u_ttf(bool semibold, int size, const lv_font_t *fallback);
lv_obj_t *u_new_screen(void);
lv_obj_t *u_label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color, int width);
lv_obj_t *u_button(lv_obj_t *parent, const char *text, int w, int h, uint32_t bg, uint32_t fg);
lv_obj_t *u_menu_button(lv_obj_t *parent, const char *text, menu_item_t item, int w, uint32_t bg, uint32_t fg);
lv_obj_t *u_round_list(lv_obj_t *parent);
prop_poly_t *u_shapes3(void);

/* ui_light.c */
#define FADE_FULL 256
#define FADE_TURN_MS 260  /* a screen into the dark, before the eyes */
#define FADE_EYES_MS 600  /* the eyes out of the dark */
extern int u_bright;
extern bool u_dimmed; /* the screen is dark */
extern bool u_leaving; /* the character is on its way out; the screen goes dark when it is gone */
extern bool u_sleep_fade; /* how the pin falls asleep and wakes this time: the screen fades (else the character walks off and back in) */
extern int32_t u_fade; /* the light of the screen now, of what is set */
extern bool u_turning; /* the screen fades, the eyes come after it (u_turn_to_eyes) */
extern bool u_lit; /* the first frame is on the panel: until then it stays dark (no flash of what it held) */
void u_apply_brightness(void);
void u_fade_to(int level, int ms, lv_anim_completed_cb_t done);
void u_fade_stop(void);
extern bool u_pairing; /* a pairing code shows under the paw */
void u_wake(void);
void u_idle_timer_cb(lv_timer_t *t);

/* ui_home.c */
#define PAGES 6 /* the eyes, Wi-Fi, yena, the battery, the settings, the updates */
extern lv_obj_t *u_conn_scr; /* empty: nothing under the home while the pin connects (ui_connect) */
extern lv_obj_t *u_home_obj; /* the home: big eyes over everything, until the button */
extern bool u_home;
void u_load(lv_obj_t *scr, eyes_layout_t eyes);
extern lv_obj_t *u_wifi_page, *u_wifi_name, *u_bat_page, *u_set_page;
extern lv_obj_t *u_upd_page, *u_yena_page, *u_yena_text;
extern lv_timer_t *u_wifi_pulse, *u_yena_pulse;
extern int u_conn_page; /* the page of what the pin connects to now */
extern bool u_conn_auto;            /* the home stands on it by itself (nobody turned the page): it moves on by itself too */
extern int u_wifi_st, u_wifi_step;
extern int u_pan;
extern int u_fps_lock; /* ui_fps() */
extern bool u_dragging;     /* a finger moves the home's pages */
void u_set_pan(int v);
void u_pan_exec(void *o, int32_t v);
void u_pan_to(int to);
void u_pan_reset(void);
void u_set_home(bool on);
void u_turn_to_eyes(void);
eyes_layout_t u_want_layout(void);
bool u_waiting(void);

/* ui_dive.c */
extern bool u_dive_waiting; /* the screen went dark for a screen to come (u_dive_into) */
void u_dive_reveal(void);
void u_dive_into(int menu);

/* ui_talk.c */
extern bool u_voice_on; /* yena has voice: the chat is only the eyes, talked with by the lower key (ui_voice) */
extern bool u_busy;     /* a talk is under way: the screen stays on */

/* ui_perf.c */
#define C_TERM 0x33FF66 /* everything of the debug mode: green like an old terminal */
extern bool u_debug;
void u_flush_ev(lv_event_t *e);
void u_refr_cb(lv_event_t *e);
void u_perf_log(void);

/* ui_swipe.c */
extern int64_t u_touch_max_us;
bool u_swiping(void);
void u_hook_touch(void);

/* ui_wifi.c */
void u_build_wifi_page(void);

/* ui_keyboard.c */
extern lv_obj_t *u_kb_scr;
void u_kb_cancel(void);

/* ui_menu.c */
extern lv_obj_t *u_confirm_obj;
void u_build_settings_page(void);

/* ui_ota.c */
extern bool u_ota_on; /* an update runs: no input, nothing else drawn (ui_ota) */

/* ui_chat.c */
extern lv_obj_t *u_chat_scr;
void u_build_chat(void);

/* ui_battery.c */
#define BAT_W 64
extern battery_t u_bat;
void u_build_battery(lv_obj_t *parent);
sip_t u_sip_want(void);
void u_bat_page_update(void);
void u_build_battery_page(void);

/* ui_ask.c */
bool u_ask_shown(void);

/* ui_yena.c */
void u_build_yena_page(void);

/* ui_box.c */
void u_box_reset(void);
void u_build_update_page(void);
