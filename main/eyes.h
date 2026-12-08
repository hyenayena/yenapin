#pragma once
#include <stdbool.h>
#include "cJSON.h"
#include "lvgl.h"

/* Where the eyes sit: above the content of every screen, small at the top over the keyboard, large in the middle. */
typedef enum {
	EYES_TOP,
	EYES_MINI,
	EYES_CENTER,
	EYES_FULL, /* the home: big, in the middle */
} eyes_layout_t;

#define EYES_TOP_BOTTOM 150 /* content of a screen starts below this in the EYES_TOP layout */
#define EYES_MAX 64
#define EYES_NAME 24

/* Creates the eyes on the system layer (above screens and overlays; touches pass through). */
void eyes_init(void);

/* None of the eyes_* functions take the display lock: call them with it held (ui.c wraps them for the app task). */
void eyes_layout(eyes_layout_t layout);
/* Plays an emotion by name; the shapes glide from the current pose. False when there is no such emotion. */
bool eyes_play(const char *name);
const char *eyes_current(void);
/* Glances towards a point on the screen for a moment. */
void eyes_look(int x, int y);
/* The font of the mark an emotion shows above the eyes ("?", "!"). */
void eyes_mark_font(const lv_font_t *font);
/* Stops drawing while the screen is off. */
void eyes_pause(bool paused);
/* The character leaves before the screen goes dark: a look aside, sleepy lids, then off into the depth of the pin. */
void eyes_leave(void);
/* True once it has left (nothing of the eyes is shown). */
bool eyes_gone(void);
/* It comes back from the depth, from the other side, opens its eyes and looks around; also cuts a leave short. */
void eyes_arrive(void);
/* True while it is simply there (not leaving, gone or on its way in). */
bool eyes_here(void);
/* Jumps to the layout and the current emotion's pose at once, no glide (before it is first shown). */
void eyes_settle(void);

/* Adds or replaces an emotion from its JSON (the pin module's format); false when it does not parse. */
bool eyes_define(const cJSON *json);
/* Drops every emotion not named in the list (built-in ones stay). */
void eyes_keep_only(const cJSON *names);
int eyes_names(const char **out, int max);
