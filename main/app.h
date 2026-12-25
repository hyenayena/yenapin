#pragma once
#include <stdbool.h>
#include <stdint.h>

/* The two cores: one draws and runs the interface (LVGL's task: the screens, the eyes, the props, the touches), the
 * other everything under the hood (Wi-Fi, the network, the link to Yena, updates, the battery, the app's logic). A
 * task made without a core goes to the second (cores.c), so nothing lands on the interface's by chance. */
#define CORE_UI 1
#define CORE_SYS 0

typedef enum {
	EV_UI_WIFI_PICK,     /* data: ssid, i: 1 when the network needs a password */
	EV_UI_WIFI_RESCAN,
	EV_UI_TEXT_DONE,     /* i: text purpose, data: text */
	EV_UI_TEXT_CANCEL,   /* i: text purpose */
	EV_UI_ANSWER,        /* data: cJSON answer frame */
	EV_UI_MENU,          /* i: menu item */
	EV_UI_COMPOSE,
	EV_UI_STOP,
	EV_UI_BACK,
	EV_UI_BRIGHTNESS,    /* i: percent */
	EV_UI_SCREEN_OFF,    /* i: seconds without touches before the screen goes dark */
	EV_UI_SLEEP_FADE,    /* i: 1 to fall asleep with a fade, 0 with the character walking off */
	EV_UI_FPS,           /* i: frames a second */
	EV_UI_DEBUG,         /* i: 1 to show the debug things (the frame counter) */
	EV_UI_CONFIRM,       /* i: confirm purpose, data unused */
	EV_UI_UPDATE_CHECK,  /* the pizza box was tapped: ask yena for an update (ui_update_box answers) */
	EV_UI_UPDATE_GO,     /* the pizza in the box was tapped: install the update found */
	EV_WIFI_SCAN,        /* data: wifi_scan_t */
	EV_WIFI_UP,
	EV_WIFI_DOWN,        /* i: reason */
	EV_WIFI_FAIL,        /* i: reason */
	EV_LINK_STATE,       /* i: link_state_t, data: optional text */
	EV_LINK_STEP,        /* the link got a step further (link_step) */
	EV_LINK_MSG,         /* data: cJSON message */
	EV_OTA_PROGRESS,     /* i: percent */
	EV_OTA_FAIL,         /* data: reason */
	EV_BATTERY,          /* i: battery_pack() */
	EV_BUTTON,           /* the top key (PWR) */
	EV_TALK,             /* the lower key (BOOT): i 1 pressed, 0 let go */
	EV_REC_DONE,         /* the recording is over and sent; i: 1 when the microphone did not start */
	EV_SPEECH,           /* i: 1 the speaker speaks, 0 it fell silent */
	EV_UI_VOLUME,        /* i: percent */
	EV_UI_KB_UK,         /* i: 1 the keyboard writes messages in Ukrainian */
	EV_UI_EMOTION,       /* data: name picked on the emotions page */
	EV_UI_DARK,          /* the screen has gone dark: time to sleep */
} app_event_type_t;

typedef struct {
	app_event_type_t type;
	int i;
	void *data;
} app_event_t;

/* Takes ownership of data (freed by the app task: free() or cJSON_Delete for JSON events). */
void app_post(app_event_type_t type, int i, void *data);
char *app_strdup(const char *s);

#define FW_NAME "yenapin"
