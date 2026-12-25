#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

/* A prop: a cartoon object in 3D, like an item on show in a game. Flat parts (polygons in the prop's own plane) are
 * pressed out to a depth, drawn with a dark outline, a body that darkens towards the back and a glint; the whole
 * turns slowly round its upright axis, tipped a little towards the viewer, and does nothing else (no bobbing, no
 * squashing). It paints itself into its own RGB565 picture (LVGL's thick lines were far too slow for this) and only
 * while it is visible on the screen.
 *
 * Coordinates of the parts: x right, y down, in pixels, (0, 0) the centre of the object (it turns round x = 0).
 * Every prop_* call runs with the display lock held (from LVGL's task, or wrapped in it). */

typedef struct {
	float x, y;
} prop_pt_t;

#define PROP_PTS 96      /* points of a polygon at most (each costs every part of every prop 112 bytes) */
#define PROP_CONTOURS 12 /* closed outlines of a polygon at most (a hole is one more, filled even-odd) */
#define PROP_PARTS 10   /* parts of a prop at most */

typedef struct {
	int n;                  /* points */
	int nc;                 /* contours; ends[i]: where contour i ends (exclusive) */
	int ends[PROP_CONTOURS];
	prop_pt_t p[PROP_PTS];
} prop_poly_t;

/* The colours of a part: its outline, its face, its sides (from the back to the front) and its glint. */
typedef struct {
	uint32_t line, front, side, back, glint;
} prop_paint_t;

typedef struct prop prop_t;

/* A prop of w x h pixels (its object is clickable: add event callbacks to prop_obj); depth: how thick it is. */
prop_t *prop_create(lv_obj_t *parent, int w, int h, float depth);
lv_obj_t *prop_obj(prop_t *p);
/* Adds a part; line: the outline (the body grown by the outline's width), glint may be NULL. Returns its index or -1. */
int prop_add_part(prop_t *p, const prop_poly_t *line, const prop_poly_t *body, const prop_poly_t *glint, const prop_paint_t *paint);
/* Changes a part's shapes (shown with the next frame; an empty body shows nothing). */
void prop_shape(prop_t *p, int part, const prop_poly_t *line, const prop_poly_t *body, const prop_poly_t *glint);
/* Changes a part's colours (shown with the next frame). */
void prop_paint(prop_t *p, int part, const prop_paint_t *paint);
/* Turning speed (rad/s; 0.75 by default): the sign is the way round it turns, always. */
void prop_spin(prop_t *p, float speed);
/* Frames a second all props are painted at (30 until set). */
void prop_fps(int fps);
/* While on, the props keep their last picture (they turn on when it goes off): their page is moving, and a frame
 * painted then would only slow the move. */
void prop_hold(bool on);
/* The props made so far show nothing any more, for good, and give back most of their memory (some 700 KB): for the
 * update's screen, after which the pin restarts. */
void prop_drop_all(void);
/* A picture printed on the face (and the back) at (x, y) of the prop's plane, turning with it (squeezed as it turns,
 * gone edge-on); NULL takes it off. Its pixels may change: call again after, so the new ones are shown. */
void prop_decal(prop_t *p, const lv_image_dsc_t *img, float x, float y);

/* A part out of the prop's plane: turned rx about its x axis (radians; pi/2 lays it flat, its face up, its y
 * towards the viewer), then ry about the upright axis, then moved by (tx, ty, tz) (z towards the viewer). The turn is
 * about the part's own (0, 0): a lid turns about its hinge when its hinge is there. Shown with the next frame. */
void prop_part_place(prop_t *p, int part, float rx, float ry, float tx, float ty, float tz);
/* A part's own thickness (the prop's until set). */
void prop_part_depth(prop_t *p, int part, float depth);
/* How far it is tipped towards the viewer (radians, negative: its top towards the viewer; -0.28 until set). */
void prop_tilt(prop_t *p, float pitch);
/* on: it stops turning and swings the short way to yaw (radians, 0: its face towards the viewer); off: it turns again. */
void prop_aim(prop_t *p, bool on, float yaw);
/* A rock sideways (radians) and a hop (pixels, negative: up), as set: for a shake, set them every frame. */
void prop_wobble(prop_t *p, float roll, float lift);
/* The picture k times as big as the shapes (1 until set). */
void prop_scale(prop_t *p, float k);
/* Where the prop's (0, 0) is on its picture of w x h (the middle until set): for an object reaching further one way,
 * a picture no bigger than what it covers. */
void prop_origin(prop_t *p, float x, float y);

/* Shapes for parts. */
/* An arc band round (cx, cy): radius r, half width h, from angle a0 to a1 (degrees, clockwise from 3 o'clock, as on
 * the screen), with round ends. */
void prop_band(prop_poly_t *o, float cx, float cy, float r, float h, float a0, float a1);
void prop_disc(prop_poly_t *o, float x, float y, float r);
/* An oval of radii rx, ry round (cx, cy), turned by rot degrees (clockwise); lobes: how far it swells into three
 * lobes, one of them up (0: a plain oval; about 0.1: the pad of a paw). */
void prop_oval(prop_poly_t *o, float cx, float cy, float rx, float ry, float rot, float lobes);
/* A cartoon gear round (cx, cy): `teeth` chunky teeth with round shoulders reaching to r_tip from the rim at r_root,
 * each about tip_frac of its pitch wide. */
void prop_gear(prop_poly_t *o, float cx, float cy, float r_tip, float r_root, int teeth, float tip_frac);
/* A rounded rectangle w x h round (cx, cy), corners of radius r; and one as a hole in a shape. */
void prop_rrect(prop_poly_t *o, float cx, float cy, float w, float h, float r);
void prop_rrect_hole(prop_poly_t *o, float cx, float cy, float w, float h, float r);
/* Adds a round hole to a shape (another contour). */
void prop_hole(prop_poly_t *o, float x, float y, float r);
