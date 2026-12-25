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
	MENU_FORGET,
	MENU_PAIR,        /* pair again: a new code, the old pairing stays until it is used */
	MENU_PAIR_CANCEL,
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

/* Builds the UI with the panel dark, on the eyes. */
void ui_init(int brightness);
/* Lights the panel on the first whole frame and lets the character walk in (after the emotion is chosen). */
void ui_start(void);
/* The panel is lit and the character has walked in. */
bool ui_arrived(void);
void ui_brightness(int pct);
/* Seconds without touches before the character walks off and the screen goes dark (clamped to 15 s .. 1 h). */
void ui_screen_off(int sec);
/* How the pin falls asleep and wakes: the screen fades out and the eyes come out of the dark, or (false) the character
 * walks off and back in. */
/* Each time it falls asleep the pin either fades or walks off, by chance, and wakes the same way: which one it was, and,
 * after a deep sleep (before ui_start), which one it is to be. */
bool ui_slept_fade(void);
void ui_wake_fade(bool on);
void ui_wake(void);
/* The screen is dark (the character has walked off); on going dark the UI posts EV_UI_DARK. */
bool ui_dark(void);
/* The battery is empty: only a small dim sad face and the battery with its percent, over everything. */
void ui_empty(int percent);
/* The home shows only the eyes (asks still come up over it); the button toggles it (the screen fades and the
 * eyes come out of the dark), a minute untouched returns to it. */
void ui_home(bool on);
bool ui_home_active(void);
/* Wi-Fi on the home's second page (a swipe left from the eyes): its logo lit when up, waves going out while it
 * looks for a known network or joins a picked one (ssid), faint without one; a tap opens the networks (EV_UI_MENU MENU_WIFI). */
typedef enum {
	WIFI_UI_OFF,
	WIFI_UI_JOINING,
	WIFI_UI_UP,
} wifi_ui_t;
void ui_wifi_state(wifi_ui_t st, const char *ssid);
/* The link to yena on the home's third page: a yellow paw whose pads turn dark one after
 * the other, as the waves of the Wi-Fi logo light up. lit:
 * -1 no server set, 0 only the big pad (no Wi-Fi), then a toe for each step of the link: 1 Wi-Fi, 2 yena answers,
 * 3 the keys agreed, 4 online; busy: the next toe blinks (the pin is working on that step). A tap opens the server's
 * address (EV_UI_MENU MENU_SERVER). */
void ui_yena_state(int lit, bool busy, const char *text);
/* The hardware button: wakes a dark screen, else toggles the home. */
void ui_button(void);

/* Every ui_* call below takes the display lock itself: call them from the app task only. */
/* The pin connects: the home on the page of the step it is at, with nothing under it (the key goes between it and the
 * eyes). It opens over any other screen and follows from Wi-Fi to yena; when the user is on another page of the home
 * it stays there, unless show. The next screen (ui_chat_show, ui_text, ...) takes its place. */
typedef enum {
	HOME_WIFI = 1,
	HOME_YENA = 2,
} home_page_t;
void ui_connect(home_page_t page, bool show);
void ui_wifi_list(const wifi_scan_t *scan);
void ui_text(text_purpose_t purpose, const char *title, const char *initial, bool password);
/* The pairing code under the paw on the home (NULL or "": none). */
void ui_pairing(const char *code, const char *server, bool cancel);
/* Seconds without touches before the screen goes dark, until the menu sets another time. */
#define SCREEN_OFF_DEFAULT 90
/* The frame rate (4 to 40): the eyes, the props and the screen's refresh, all held to it to save the battery. */
#define FPS_DEFAULT 30
void ui_fps(int fps);
/* Debug mode: a frame counter at the top, green like an old terminal, and it never falls asleep; set in the menu. */
void ui_debug(bool on);
void ui_menu(const char *fw, int brightness, int volume, int screen_off, int fps);
/* The battery on the chat screen (a can with the percent inside, a bolt while on power) and in the menu. */
void ui_battery(battery_t b);
/* What the battery lasts, on the home's battery page. */
void ui_battery_est(battery_est_t e);
/* The emotions test page (settings): tapping one plays it and posts EV_UI_EMOTION with its name. */
void ui_emotions(void);
bool ui_eyes_play(const char *name);
bool ui_eyes_define(const cJSON *json);
void ui_eyes_keep(const cJSON *names);
void ui_confirm(confirm_t what, const char *question, const char *yes);
/* The update: a slice of pizza eaten as the download goes (pct 0..100); at 100 the crust goes and the screen fades to
 * dark. The first call stops the eyes, the props and all input for good: the update ends in a restart. */
void ui_ota(int pct);
/* The update failed: the reason over the slice's place until the restart. */
void ui_ota_fail(const char *why);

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
bool ui_ask_is_question(void);

/* Yena has voice: the chat is only the eyes (its screen never shows, the keyboard is not offered). */
void ui_voice(bool on);
/* What the talk is doing, shown by the eyes: "listening", "thinking", "speaking"; NULL the chosen emotion. */
void ui_mood(const char *name);
/* While a talk is under way the screen does not go dark. */
void ui_busy(bool on);
/* A short line over everything that goes by itself; with voice the eyes make a face too. */
void ui_toast(const char *text);
/* The keyboard writes messages in Ukrainian; its key for the other language posts EV_UI_KB_UK. */
void ui_kb_uk(bool on);

/* What the pizza box on the home's update page shows when it opens (after EV_UI_UPDATE_CHECK). */
typedef enum {
	UPDATE_NONE,    /* up to date: an empty box, a cobweb in its corner */
	UPDATE_FOUND,   /* ver: a pizza inside; a tap on it posts EV_UI_UPDATE_GO */
	UPDATE_OFFLINE, /* no answer: it stays shut */
} update_box_t;
void ui_update_box(update_box_t what, const char *ver);
