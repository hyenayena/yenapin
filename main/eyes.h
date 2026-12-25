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
#define EYES_MAX 72 /* yena's (64 at most) and the built-in ones */
#define EYES_NAME 24

/* Creates the eyes on the system layer (above screens and overlays; touches pass through). */
void eyes_init(void);

/* None of the eyes_* functions take the display lock: call them with it held (ui.c wraps them for the app task). */
void eyes_layout(eyes_layout_t layout);
/* Plays an emotion by name; the shapes glide from the current pose. False when there is no such emotion. */
bool eyes_play(const char *name);
/* Shows another emotion for a while over the chosen one (talking: listening, thinking, speaking, oops); NULL brings the
 * chosen one back. */
void eyes_mood(const char *name);
/* The chosen emotion. */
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
/* It is there at once, in the layout's place and size (shown while the panel is dark). */
void eyes_show(void);
/* It drinks through a straw under it (sip.c): look, 0..1, how much it looks down at the straw, content; up, 0..1, how far
 * the pair makes room for the mouth. 0, 0: as ever. */
void eyes_sip(float look, float up);
/* True while a mood (listening, thinking, speaking) stands in for the chosen emotion. */
bool eyes_mooded(void);
/* True while it is simply there (not leaving, gone or on its way in). */
bool eyes_here(void);
/* Moves the pair up (y < 0) by screen pixels with the home's page (past a screen height nothing is drawn). */
void eyes_pan(int y);
/* Jumps to the layout and the current emotion's pose at once, no glide (before it is first shown). */
void eyes_settle(void);
/* Takes the eyes off the screen (above its top edge) until eyes_drop_in. */
void eyes_hide(void);
/* After delay_ms the eyes, in the current layout's pose, come down from above the top edge onto their place. */
void eyes_drop_in(int delay_ms);
/* Frames a second the eyes are painted at (30 until set). */
void eyes_fps(int fps);

/* Adds or replaces an emotion from its JSON (the pin module's format); false when it does not parse. */
bool eyes_define(const cJSON *json);
/* Drops every emotion not named in the list (built-in ones stay). */
void eyes_keep_only(const cJSON *names);
int eyes_names(const char **out, int max);
