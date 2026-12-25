#pragma once
#include <stdbool.h>
#include "lvgl.h"

/* On the eyes' screen while the pin charges: it drinks through a straw from a cup that peeks out at the bottom
 * edge, where its USB port is. */
typedef enum {
	SIP_NO,        /* nothing of it (at once out of the way, for an emotion or another screen) */
	SIP_DRINK,     /* charging, or the cable just came */
	SIP_FULL,      /* the battery is full: the straw goes, a smile, then nothing */
	SIP_UNPLUGGED, /* the cable went: the straw is pulled out, a surprised mouth, then nothing */
} sip_t;

/* parent: the home. want tells what to show, asked a few times a second (every frame while it shows). */
/* How much is left in the cup, 0..100: as much as the battery still takes. */
void sip_cup(int pct);
/* It is drinking now. */
bool sip_drinking(void);
void sip_init(lv_obj_t *parent, sip_t (*want)(void));
