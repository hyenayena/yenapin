#pragma once
#include "lvgl.h"

/* The update's slice of pizza, a prop (prop.h) like the paw: a wedge with a thick crust, cheese and pepperoni. Bites
 * take it from the tip to the crust, with the marks of the teeth and crumbs, and each turns it a little to the other
 * side. It is painted only then: the update has the pin to itself. All its memory is in PSRAM. */
#define SLICE_BITES 13

/* NULL when there is no memory: the update goes on without it. */
lv_obj_t *slice_create(lv_obj_t *parent);
/* n bites are taken, 0..SLICE_BITES (then nothing is left); crumbs: the newest one throws them. */
void slice_bites(int n, bool crumbs);
