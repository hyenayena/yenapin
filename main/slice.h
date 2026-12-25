#pragma once
#include "lvgl.h"

/* The update's slice of pizza, in 3D: a thick wedge lying towards the viewer, its tip in front, with a puffy crust,
 * cheese, pepperoni and basil. Bites take it from the tip to the crust; a bite shows the dough inside and the marks of
 * the teeth, and throws crumbs. It is painted only when a bite comes (the update has the pin to itself), into pictures
 * in PSRAM: the internal RAM is the download's. */
#define SLICE_BITES 13

/* NULL when there is no memory: the update goes on without it. */
lv_obj_t *slice_create(lv_obj_t *parent);
/* n bites are taken, 0..SLICE_BITES (then nothing is left); crumbs: the newest one throws them. */
void slice_bites(int n, bool crumbs);
