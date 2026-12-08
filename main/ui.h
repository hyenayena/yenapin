#pragma once
#include "battery.h"
#include <stdbool.h>
#include "cJSON.h"
#include "wifi.h"

typedef enum {
	TEXT_WIFI_PASS,
	TEXT_SERVER,
	TEXT_MESSAGE,
	TEXT_ANSWER,
} text_purpose_t;

typedef enum {
	MENU_BACK,
	MENU_WIFI,
	MENU_SERVER,
	MENU_NEW_CHAT,
	MENU_UPDATE,
	MENU_FORGET,
	MENU_RETRY,
	MENU_OPEN,
	MENU_CHAT,
	MENU_EMOTIONS,
} menu_item_t;

typedef enum {
	CONFIRM_FORGET,
	CONFIRM_UPDATE,
	CONFIRM_NEW_CHAT,
} confirm_t;

typedef enum {
	CHAT_NONE,
	CHAT_IDLE,
	CHAT_RUNNING,
} chat_state_t;

/* Builds the UI with the panel dark; home_first: the pin is set up and starts on its eyes. */
void ui_init(int brightness, bool home_first);
/* Lights the panel on the first whole frame and lets the character walk in (after the emotion is chosen). */
void ui_start(void);
/* The panel is lit and the character has walked in. */
bool ui_arrived(void);
void ui_brightness(int pct);
/* Seconds without touches before the character walks off and the screen goes dark (clamped to 15 s .. 1 h). */
void ui_screen_off(int sec);
void ui_wake(void);
/* The screen is dark (the character has walked off); on going dark the UI posts EV_UI_DARK. */
bool ui_dark(void);
/* The battery is empty: only a small dim face and an empty battery, over everything. */
void ui_empty(void);
/* The home shows only the eyes (asks still come up over it); the button toggles it, a minute untouched returns to it. */
void ui_home(bool on);
bool ui_home_active(void);
/* The hardware button: wakes a dark screen, else toggles the home. */
void ui_button(void);

/* Every ui_* call below takes the display lock itself: call them from the app task only. */
void ui_status(const char *icon, const char *title, const char *text, bool spinner,
		const char *b1, menu_item_t i1, const char *b2, menu_item_t i2);
void ui_wifi_list(const wifi_scan_t *scan);
void ui_text(text_purpose_t purpose, const char *title, const char *initial, bool password);
void ui_pairing(const char *code, const char *server);
/* Seconds without touches before the screen goes dark, until the menu sets another time. */
#define SCREEN_OFF_DEFAULT 90
void ui_menu(const char *fw, const char *update, int brightness, int screen_off);
/* The battery on the chat screen (a can with the percent inside, a bolt while on power) and in the menu. */
void ui_battery(battery_t b);
/* The emotions test page (settings): tapping one plays it and posts EV_UI_EMOTION with its name. */
void ui_emotions(void);
bool ui_eyes_play(const char *name);
bool ui_eyes_define(const cJSON *json);
void ui_eyes_keep(const cJSON *names);
void ui_confirm(confirm_t what, const char *question, const char *yes);
void ui_ota(int pct, const char *text);
void ui_toast(const char *text);

void ui_chat_show(void);
bool ui_chat_visible(void);
void ui_chat_clear(void);
void ui_chat_add(bool user, const char *text);
void ui_chat_delta(const char *text);
void ui_chat_activity(const char *text);
void ui_chat_state(chat_state_t state, const char *title, bool online);

void ui_ask_tool(const char *id, const char *tool, const char *summary, const char *detail);
void ui_ask_question(const char *id, const cJSON *questions);
void ui_ask_other(const char *text);
void ui_ask_resume(void);
void ui_ask_close(const char *id);
bool ui_ask_open(void);
