#pragma once
#include <stdbool.h>
#include <stdint.h>

/* One eye, ready to draw: everything in screen pixels. eyes.c turns a pose into this; eyes_draw.c paints it.
 * The eye's own frame: u to the right and v down after turning by rot, centred on (ex, ey). web/eyes.js in the pin
 * module paints the same thing the same way: keep the two in step. */
typedef struct {
	float ex, ey;          /* centre */
	float a, b;            /* half width, half height as shown (blinks, winks and X eyes shut it) */
	float full_b;          /* half height when open: the pupil moves within this */
	float rot;             /* radians, clockwise */
	float taper;           /* egg shape: + narrower at the top */
	float r;               /* corner roundness 0 (box) .. 1 (round) */
	float top;             /* upper lid, 0..1 of the height */
	float slope;           /* the upper lid's slope in the eye's frame (dv/du) */
	float bottom;          /* lower lid rising from below, 0..1 of the height */
	float pu, pv, prx, pry; /* pupil centre (eye frame) and radii */
	float shine;           /* light spot on the pupil, 0..1 */
	float heart;           /* 0..1: the eye turns into a heart */
	float star;            /* 0..1: the pupil turns into a star */
	float ko, wink;        /* 0..1: an X over the eye, a ^ for a closed eye */
	float mark_len, mark_w; /* half length and width of the X / ^ strokes */
	float tear;            /* 0..1: a drop running down from the outer corner */
	float tear_x;          /* where it starts, screen x */
	float wet;             /* 0..1: water welling up on the lower lid */
	float veins;           /* 0..1: red veins on the white */
	int side;              /* -1 the left eye, 1 the right */
	uint8_t cr, cg, cb;    /* the white's colour */
} eye_geo_t;

typedef struct {
	int x1, y1, x2, y2; /* inclusive; empty when x2 < x1 */
} eye_rect_t;

/* Every pixel the eye can touch. */
eye_rect_t eye_bounds(const eye_geo_t *g);

/* Paints the eye into buf covering rect (row stride = its width): opaque RGB565 on black when opaque, else ARGB8888
 * (0xAARRGGBB words, not premultiplied) with transparent pixels where the eye does not reach. Only small tiles near
 * an edge are worked out pixel by pixel; the rest are filled whole. */
void eye_render(const eye_geo_t *g, void *buf, eye_rect_t rect, bool opaque);

/* The same over the RGB565 image that shows the eye now, in the same box (at most EYE_INPLACE_W wide): only the pixels
 * that differ are written, and diff is the box around them (x2 < x1 when nothing differs). Quicker than a second image
 * and a comparison: the images are in PSRAM, whose speed is most of an eye's time. */
#define EYE_INPLACE_W 256
void eye_render_over(const eye_geo_t *g, uint16_t *img, eye_rect_t rect, eye_rect_t *diff);
