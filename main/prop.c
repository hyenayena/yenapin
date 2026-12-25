#include <math.h>
#include <string.h>
#include "lvgl.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "misc/cache/instance/lv_image_cache.h"
#include "prop.h"
#include "perf.h"
#include "esp_timer.h"

#define BAND_SEG 8 /* straight pieces of a band's arc */
#define CAP_SEG 6  /* of a round end */
static uint32_t frame_ms = 1000 / 30; /* prop_fps() */
static bool held;                     /* prop_hold() */
#define TILT -0.28f /* tipped towards the viewer (rad) */
#define FOCAL 700.0f

#define BAND_ROWS 32
#define BANDS 11 /* the tallest prop's picture: 352 rows */

typedef struct {
	prop_poly_t line, body, glint;
	prop_paint_t paint;
	/* where it sits in the prop (prop_part_place): turned rx about x, then ry about the upright axis, then moved */
	float rx, ry, tx, ty, tz;
	float depth; /* its own thickness (prop_part_depth); below 0: the prop's */
	float m[9];  /* this frame: the turn as a matrix (row-major), from rx and ry */
} part_t;

struct prop {
	lv_obj_t *obj;
	lv_timer_t *timer;
	prop_t *next; /* all props, for prop_fps() */
	int w, h;
	float depth;
	part_t *part; /* as many as it has */
	int parts;
	/* Its picture, only while it is looked at (tick), in bands of BAND_ROWS rows, each in memory of its own: one piece
	 * for the whole box (215 KB) is often not to be had among everybody else's, though there is more than that free. */
	uint16_t *band[BANDS];
	lv_image_dsc_t band_img[BANDS]; /* what of a band is painted */
	uint32_t seen_ms;    /* when it last was */
	lv_area_t box; /* what is painted in buf (in the prop's coordinates); x2 < x1: nothing */
	/* a picture printed on the face and the back (prop_decal): where it is this frame, and how squeezed */
	const lv_image_dsc_t *decal;
	float decal_x, decal_y;
	float dx, dy, dsx, dsy; /* its centre on the picture, its scale across and down (0: not shown) */
	/* the show */
	float yaw, spin, spin_goal, spin_base;
	float tilt;          /* prop_tilt() */
	bool aimed;          /* prop_aim(): no turning, the yaw eases to aim_yaw */
	float aim_yaw;
	float roll, lift;    /* prop_wobble() */
	float scale;         /* prop_scale() */
	float ox, oy;        /* prop_origin(): where its (0, 0) is on its picture; below 0: the middle */
	bool dirty;          /* something changed since the last frame (a still prop is not painted again) */
	uint32_t last_ms, next_ms;
	/* this frame's projection */
	float ca, sa, cb, sb, cc, sc, cx, cy;
	struct proj *pj; /* this frame's points, per part */
};

/* The points of a part this frame: in its plane (loc), at the face and the back, the outline out of them by LINE_Z. */
struct proj {
	prop_pt_t loc[3][PROP_PTS], fr[3][PROP_PTS], bk[3][PROP_PTS], lfr[PROP_PTS], lbk[PROP_PTS];
};

/* A frame is painted in strips of rows (colour and depth) small enough to stay in the cache, each copied out once.
 * Shared by all props (they paint one after the other, in LVGL's task). */
#define STRIP_ROWS 16
#define STRIP_W 320 /* the widest prop's picture */
static uint16_t *tile_c;
static int16_t *tile_z;
static int strip_rows;
static int tile_y; /* the first row of the strip being painted */
static lv_area_t clip; /* the strip, in the prop's coordinates */

#define ZQ 32.0f /* depth steps per pixel */
/* outlines other than the face's go this far back: any body anywhere covers them, so they show only round the whole
 * (the silhouette) */
#define BEHIND (-600 * ZQ)
#define LINE_Z 5.0f /* the outline stands out of the face and the back too, so an edge-on prop has one */

/* ---------- shapes ---------- */

void prop_band(prop_poly_t *o, float cx, float cy, float r, float h, float a0, float a1)
{
	const float D = (float)M_PI / 180;
	int k = 0;
	prop_pt_t *v = o->p;
	for (int i = 0; i <= BAND_SEG; i++) {
		float a = (a0 + (a1 - a0) * i / BAND_SEG) * D;
		v[k++] = (prop_pt_t){cx + (r + h) * cosf(a), cy + (r + h) * sinf(a)};
	}
	for (int i = 1; i < CAP_SEG; i++) {
		float c = a1 * D, t = c + (float)M_PI * i / CAP_SEG;
		v[k++] = (prop_pt_t){cx + r * cosf(c) + h * cosf(t), cy + r * sinf(c) + h * sinf(t)};
	}
	for (int i = BAND_SEG; i >= 0; i--) {
		float a = (a0 + (a1 - a0) * i / BAND_SEG) * D;
		v[k++] = (prop_pt_t){cx + (r - h) * cosf(a), cy + (r - h) * sinf(a)};
	}
	for (int i = 1; i < CAP_SEG; i++) {
		float c = a0 * D, t = c + (float)M_PI + (float)M_PI * i / CAP_SEG;
		v[k++] = (prop_pt_t){cx + r * cosf(c) + h * cosf(t), cy + r * sinf(c) + h * sinf(t)};
	}
	o->n = k;
	o->nc = 1;
	o->ends[0] = k;
}

static void circle(prop_poly_t *o, float x, float y, float r)
{
	for (int i = 0; i < 20 && o->n < PROP_PTS; i++) {
		float a = 2 * (float)M_PI * i / 20;
		o->p[o->n++] = (prop_pt_t){x + r * cosf(a), y + r * sinf(a)};
	}
	o->ends[o->nc++] = o->n;
}

void prop_disc(prop_poly_t *o, float x, float y, float r)
{
	o->n = o->nc = 0;
	circle(o, x, y, r);
}

void prop_oval(prop_poly_t *o, float cx, float cy, float rx, float ry, float rot, float lobes)
{
	const int n = lobes > 0 ? 36 : 22;
	const float c = cosf(rot * (float)M_PI / 180), s = sinf(rot * (float)M_PI / 180);
	for (int i = 0; i < n; i++) {
		float a = 2 * (float)M_PI * i / n;
		float k = 1 + lobes * cosf(3 * (a + (float)M_PI / 2));
		float x = rx * k * cosf(a), y = ry * k * sinf(a);
		o->p[i] = (prop_pt_t){cx + x * c - y * s, cy + x * s + y * c};
	}
	o->n = n;
	o->nc = 1;
	o->ends[0] = n;
}

void prop_hole(prop_poly_t *o, float x, float y, float r)
{
	if (o->nc < PROP_CONTOURS) circle(o, x, y, r);
}

/* A rounded rectangle as one more contour, the same way round as circle(). */
static void rrect(prop_poly_t *o, float cx, float cy, float w, float h, float r)
{
	const int SEG = 6;
	r = LV_MIN(r, LV_MIN(w, h) / 2);
	const float hx = w / 2 - r, hy = h / 2 - r;
	const float kx[4] = {hx, -hx, -hx, hx}, ky[4] = {hy, hy, -hy, -hy}; /* the corners from the lower right on */
	for (int c = 0; c < 4; c++)
		for (int i = 0; i < SEG && o->n < PROP_PTS; i++) {
			float a = (float)M_PI / 2 * (c + (float)i / (SEG - 1));
			o->p[o->n++] = (prop_pt_t){cx + kx[c] + r * cosf(a), cy + ky[c] + r * sinf(a)};
		}
	o->ends[o->nc++] = o->n;
}

void prop_rrect(prop_poly_t *o, float cx, float cy, float w, float h, float r)
{
	o->n = o->nc = 0;
	if (w > 0 && h > 0) rrect(o, cx, cy, w, h, r);
}

void prop_rrect_hole(prop_poly_t *o, float cx, float cy, float w, float h, float r)
{
	if (o->nc < PROP_CONTOURS && w > 0 && h > 0) rrect(o, cx, cy, w, h, r);
}

void prop_gear(prop_poly_t *o, float cx, float cy, float r_tip, float r_root, int teeth, float tip_frac)
{
	/* the rim as a smoothed square wave round the circle: chunky teeth with round shoulders, like in a cartoon */
	const float K = 3.0f, c = cosf((float)M_PI * tip_frac);
	const float lo = tanhf(K * (-1 - c)), hi = tanhf(K * (1 - c));
	int n = PROP_PTS - 24; /* room for a hole */
	if (n > 12 * teeth) n = 12 * teeth;
	for (int i = 0; i < n; i++) {
		float a = 2 * (float)M_PI * i / n;
		/* a tooth straight up first */
		float u = (tanhf(K * (cosf(teeth * (a + (float)M_PI / 2)) - c)) - lo) / (hi - lo);
		float r = r_root + (r_tip - r_root) * u;
		o->p[i] = (prop_pt_t){cx + r * cosf(a), cy + r * sinf(a)};
	}
	o->n = n;
	o->nc = 1;
	o->ends[0] = n;
}

/* ---------- painting ---------- */

static uint16_t c16(uint32_t hex) { return lv_color_to_u16(lv_color_hex(hex)); }

static uint32_t mix(uint32_t a, uint32_t b, float t)
{
	uint32_t r = 0;
	for (int sh = 0; sh <= 16; sh += 8) {
		float ca = (a >> sh) & 0xFF, cb = (b >> sh) & 0xFF;
		r |= (uint32_t)lroundf(ca + (cb - ca) * t) << sh;
	}
	return r;
}

/* ---------- the camera ---------- */

/* The prop's turn applied to a vector of its own (x right, y down, z towards the viewer): yaw, pitch, roll. */
static void turn(const prop_t *p, float x, float y, float z, float *ox, float *oy, float *oz)
{
	float x1 = x * p->ca + z * p->sa, z1 = -x * p->sa + z * p->ca;
	float y2 = y * p->cb - z1 * p->sb, z2 = y * p->sb + z1 * p->cb;
	*ox = x1 * p->cc - y2 * p->sc;
	*oy = x1 * p->sc + y2 * p->cc;
	*oz = z2;
}

/* A point of the prop (its own coordinates) on its picture; the camera sits at FOCAL on the depth axis. */
static prop_pt_t project3(const prop_t *p, float px, float py, float pz)
{
	float x, y, d;
	turn(p, px, py, pz, &x, &y, &d);
	float s = FOCAL / (FOCAL - d) * p->scale;
	return (prop_pt_t){p->cx + x * s, p->cy + y * s};
}

/* A part's own point (its plane, depth z) in the prop's coordinates; and a direction of it (no move). */
static void part_dir(const part_t *pt, float x, float y, float z, float *o)
{
	const float *m = pt->m;
	o[0] = m[0] * x + m[1] * y + m[2] * z;
	o[1] = m[3] * x + m[4] * y + m[5] * z;
	o[2] = m[6] * x + m[7] * y + m[8] * z;
}

static void part_pt(const part_t *pt, float x, float y, float z, float *o)
{
	part_dir(pt, x, y, z, o);
	o[0] += pt->tx;
	o[1] += pt->ty;
	o[2] += pt->tz;
}

static const part_t *cur_part; /* the part being projected (project()) */

/* A point of the current part's plane at depth z on the picture. */
static prop_pt_t project(const prop_t *p, prop_pt_t v, float z)
{
	float o[3];
	part_pt(cur_part, v.x, v.y, z, o);
	return project3(p, o[0], o[1], o[2]);
}

static void part_matrix(part_t *pt)
{
	float cx = cosf(pt->rx), sx = sinf(pt->rx), cy = cosf(pt->ry), sy = sinf(pt->ry);
	/* Ry . Rx: x about x first ((x, y c - z s, y s + z c)), then about the upright axis */
	float r[9] = {cy, sy * sx, sy * cx, 0, cx, -sx, -sy, cy * sx, cy * cx};
	memcpy(pt->m, r, sizeof(r));
}

/* A flat piece of the prop, turned: m . P = d (m its normal, towards the outside). */
typedef struct {
	float mx, my, mz, d;
} plane_t;

/* nx, ny, nz and px, py, pz: of the current part (its plane), taken into the prop's coordinates */
static plane_t plane(const prop_t *p, float nx, float ny, float nz, float px, float py, float pz)
{
	float n[3], q[3];
	part_dir(cur_part, nx, ny, nz, n);
	part_pt(cur_part, px, py, pz, q);
	plane_t pl;
	turn(p, n[0], n[1], n[2], &pl.mx, &pl.my, &pl.mz);
	pl.d = n[0] * q[0] + n[1] * q[1] + n[2] * q[2]; /* a turn keeps dot products */
	return pl;
}

/* The camera is on the outer side of it: the piece shows its front. */
static bool seen(const plane_t *pl) { return pl->mz * FOCAL - pl->d > 0; }

/* The depth where the ray through the pixel's centre (sx, sy) meets the plane (the picture is `scale` times as big as
 * the camera's, project3()). */
static float depth_at(const prop_t *p, const plane_t *pl, float sx, float sy)
{
	float g = (pl->mx * (sx - p->cx) + pl->my * (sy - p->cy)) / (FOCAL * p->scale);
	float den = pl->mz - g;
	if (fabsf(den) < 1e-3f) den = den < 0 ? -1e-3f : 1e-3f;
	return (pl->d - g * FOCAL) / den;
}

/* ---------- painting ---------- */

/* A frame is a list of polygons to fill, made once: their edges ready for scanlines (the rows each covers, x on the
 * first and the step per row, no division left), their colour, plane and depth bias. Then each strip fills what falls
 * in it. Shared by all props (they paint one after the other, in LVGL's task). */
typedef struct {
	int16_t y0, y1; /* rows y0 .. y1 - 1 (their centres) */
	float x, dx;    /* x on row y0, and per row */
} edge_t;

typedef struct {
	int e0, ne;
	int16_t ya, yb; /* rows of the polygon */
	uint16_t c;
	int32_t za, zb, zc; /* its depth on the picture, z = za (x - xr) + zb (y - yr) + zc (in 1/256 of a depth step): */
	int16_t xr, yr;     /* from a point of its own, so the numbers stay small */
} item_t;

/* Rounding without libm (the S3 has no float division in hardware, and a call per span added up): v >= -1e6. */
static inline int iceil(float v)
{
	int i = (int)v;
	return i + (v > (float)i);
}
static inline int ifloor(float v)
{
	int i = (int)v;
	return i - (v < (float)i);
}

/* the busiest frame (the gear) takes about 1700 and 240; the slice of pizza more */
#define MAX_EDGES 3000
#define MAX_ITEMS 800
static edge_t *edges;
static item_t *items;
static int n_edges, n_items;

/* The depth as compared (see add()); the camera's own distance is never reached (the prop stays well in front). */
static inline float key(float z) { return FOCAL * z / (FOCAL - z); }

/* Adds a polygon (even-odd over its contours) to the frame's list; bias is added to its depth. */
static void add(const prop_pt_t *v, int n, const int *ends, int nc, uint16_t c, const plane_t *pl, float bias)
{
	if (n < 3 || n_items >= MAX_ITEMS || n_edges + n > MAX_EDGES) return;
	int one = n;
	if (nc < 1) {
		ends = &one;
		nc = 1;
	}
	item_t *it = &items[n_items];
	it->e0 = n_edges;
	it->ya = INT16_MAX;
	it->yb = INT16_MIN;
	for (int ci = 0, s0 = 0; ci < nc; s0 = ends[ci++])
		for (int i = s0, j = ends[ci] - 1; i < ends[ci]; j = i++) {
			prop_pt_t a = v[j], b = v[i];
			if (a.y > b.y) {
				prop_pt_t t = a;
				a = b;
				b = t;
			}
			int r0 = iceil(a.y - 0.5f), r1 = iceil(b.y - 0.5f);
			if (r1 <= r0) continue;
			edge_t *e = &edges[n_edges++];
			e->y0 = (int16_t)r0;
			e->y1 = (int16_t)r1;
			e->dx = (b.x - a.x) / (b.y - a.y);
			e->x = a.x + (r0 + 0.5f - a.y) * e->dx;
			if (r0 < it->ya) it->ya = (int16_t)r0;
			if (r1 - 1 > it->yb) it->yb = (int16_t)(r1 - 1);
		}
	it->ne = n_edges - it->e0;
	if (!it->ne) return;
	it->c = c;
	/* The depth is compared as k = F z / (F - z): it orders like z (and is about z near the middle, so the biases
	 * keep their sense), and over a plane it is exactly a flat function of the pixel (it is F^2 / (F - z) - F, and
	 * 1 / (F - z) is flat on the picture under this projection; z itself is not, badly so on a tilted face). Fitted
	 * at three points of the polygon far apart (the first, the farthest from it, the farthest from the line of the
	 * two), a span then costs an addition per pixel instead of two divisions. */
	int i0 = 0, i1 = 0, i2 = 0;
	float best = -1;
	for (int i = 1; i < n; i++) {
		float d = (v[i].x - v[0].x) * (v[i].x - v[0].x) + (v[i].y - v[0].y) * (v[i].y - v[0].y);
		if (d > best) {
			best = d;
			i1 = i;
		}
	}
	float ux = v[i1].x - v[0].x, uy = v[i1].y - v[0].y;
	best = 0;
	for (int i = 1; i < n; i++) {
		float d = fabsf(ux * (v[i].y - v[0].y) - uy * (v[i].x - v[0].x));
		if (d > best) {
			best = d;
			i2 = i;
		}
	}
	extern prop_t *cur_prop;
	float x0 = v[i0].x, y0 = v[i0].y, x1 = v[i1].x, y1 = v[i1].y, x2 = v[i2].x, y2 = v[i2].y;
	float z0 = key(depth_at(cur_prop, pl, x0, y0)), z1 = key(depth_at(cur_prop, pl, x1, y1)), z2 = key(depth_at(cur_prop, pl, x2, y2));
	float det = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
	/* a polygon seen nearly edge-on is a sliver: its three points nearly on a line give a slope that is all noise (a
	 * wall of the outline came out in front of the face); a sliver needs only the slope along its length (without it
	 * the ends of a face seen edge-on came out in front of what stands on it) */
	float A = 0, B = 0;
	if (fabsf(det) > 40) {
		A = ((z1 - z0) * (y2 - y0) - (z2 - z0) * (y1 - y0)) / det;
		B = ((x1 - x0) * (z2 - z0) - (x2 - x0) * (z1 - z0)) / det;
		A = LV_CLAMP(-200.0f, A, 200.0f);
		B = LV_CLAMP(-200.0f, B, 200.0f);
	} else {
		float len2 = ux * ux + uy * uy;
		if (len2 > 1) {
			A = LV_CLAMP(-200.0f, (z1 - z0) * ux / len2, 200.0f);
			B = LV_CLAMP(-200.0f, (z1 - z0) * uy / len2, 200.0f);
		}
	}
	const float S = ZQ * 256;
	it->xr = (int16_t)x0;
	it->yr = (int16_t)y0;
	/* at whole pixel (xr, yr) */
	float C = z0 + A * (it->xr - x0) + B * (it->yr - y0);
	it->za = (int32_t)LV_CLAMP(-2e6f, A * S, 2e6f);
	it->zb = (int32_t)LV_CLAMP(-2e6f, B * S, 2e6f);
	it->zc = (int32_t)LV_CLAMP(-2e8f, C * S + bias * 256, 2e8f);
	n_items++;
}

/* Fills one polygon of the list where it falls in the strip, where it is nearer than what is there or as near (a body
 * over its own outline). No antialiasing: the dark outline hides the steps. */
static void raster(prop_t *p, const item_t *it)
{
	int y0 = LV_MAX(it->ya, clip.y1), y1 = LV_MIN(it->yb, clip.y2);
	const edge_t *E = &edges[it->e0];
	for (int y = y0; y <= y1; y++) {
		float xs[32];
		int k = 0;
		for (int i = 0; i < it->ne; i++)
			if (y >= E[i].y0 && y < E[i].y1 && k < 32) xs[k++] = E[i].x + (y - E[i].y0) * E[i].dx;
		for (int i = 1; i < k; i++)
			for (int m = i; m > 0 && xs[m - 1] > xs[m]; m--) {
				float t = xs[m];
				xs[m] = xs[m - 1];
				xs[m - 1] = t;
			}
		uint16_t *row = tile_c + (y - tile_y) * p->w;
		int16_t *zrow = tile_z + (y - tile_y) * p->w;
		/* at the centre of pixel (x, y) */
		int32_t zrow0 = it->zb * (y - it->yr) + (it->za + it->zb) / 2 + it->zc;
		for (int i = 0; i + 1 < k; i += 2) {
			int x0 = iceil(xs[i] - 0.5f), x1 = ifloor(xs[i + 1] - 0.5f);
			if (x0 < clip.x1) x0 = clip.x1;
			if (x1 > clip.x2) x1 = clip.x2;
			if (x1 < x0) continue;
			int32_t z = zrow0 + it->za * (x0 - it->xr), dz = it->za;
			uint16_t c = it->c;
			for (int x = x0; x <= x1; x++, z += dz) {
				int32_t z8 = z >> 8;
				int16_t zz = (int16_t)LV_CLAMP(-32000, z8, 32000);
				if (zz >= zrow[x]) {
					zrow[x] = zz;
					row[x] = c;
				}
			}
		}
	}
}

/* Light from the top left, a little from the front, for the sides: smooth (three flat tones made the walls of a curve
 * jump from tone to tone as it turned: stripes running over the side). */
static float tone(const plane_t *pl)
{
	const float LX = -0.45f, LY = -0.65f, LZ = 0.61f;
	float len = sqrtf(pl->mx * pl->mx + pl->my * pl->my + pl->mz * pl->mz);
	float l = (pl->mx * LX + pl->my * LY + pl->mz * LZ) / (len > 0 ? len : 1);
	return LV_CLAMP(0.0f, 0.5f + 0.6f * l, 1.0f);
}

/* Twice the signed area of a contour: its winding (outer contours one way, holes the other, any is fine). */
static float winding(const prop_pt_t *v, int s0, int e)
{
	float a = 0;
	for (int i = s0, j = e - 1; i < e; j = i++) a += v[j].x * v[i].y - v[i].x * v[j].y;
	return a;
}

/* The walls of a polygon between its face (z = 0) and its back (z = -depth): a quad per edge, those turned away from
 * the viewer left out. line: the outline's walls (far back: they only show round the whole); else shaded. */
static void walls(prop_t *p, const prop_poly_t *poly, const prop_pt_t *loc, const prop_pt_t *front, const prop_pt_t *back,
		const prop_paint_t *paint, bool line)
{
	int one = poly->n;
	const int *ends = poly->nc > 0 ? poly->ends : &one;
	int nc = poly->nc > 0 ? poly->nc : 1;
	uint16_t lc = c16(paint->line);
	for (int c = 0, s0 = 0; c < nc; s0 = ends[c++]) {
		/* outwards: for the first contour away from its inside, for a hole into the hole */
		float sgn = winding(loc, s0, ends[c]) > 0 ? 1 : -1;
		if (c > 0) sgn = -sgn;
		for (int i = s0, j = ends[c] - 1; i < ends[c]; j = i++) {
			float ex = loc[i].x - loc[j].x, ey = loc[i].y - loc[j].y;
			float nx = ey * sgn, ny = -ex * sgn;
			plane_t pl = plane(p, nx, ny, 0, loc[j].x, loc[j].y, 0);
			if (!seen(&pl)) continue;
			prop_pt_t q[4] = {front[j], front[i], back[i], back[j]};
			uint16_t col = line ? lc : c16(mix(paint->back, paint->side, tone(&pl)));
			add(q, 4, NULL, 0, col, &pl, line ? BEHIND : 0);
		}
	}
}

/* The frame's list: everything of the prop. The depth buffer sorts it out, in any order and from any side. Per
 * part: the outline far back (it only shows round the whole: the face and the back grown, and their walls), the
 * walls, the faces the viewer sees with their outline (an edge line where a face meets the walls) a hair in front of
 * the walls they share an edge with (at the same depth there, the two took turns pixel by pixel: stripes), the glint
 * in front of the face. */
prop_t *cur_prop; /* the prop whose list is being made (for the depth in add()) */

static float part_depth(const prop_t *p, const part_t *pt) { return pt->depth >= 0 ? pt->depth : p->depth; }

static void make_list(prop_t *p)
{
	n_edges = n_items = 0;
	cur_prop = p;
	for (int i = 0; i < p->parts; i++) {
		const part_t *pt = &p->part[i];
		cur_part = pt;
		const float D = part_depth(p, pt);
		plane_t plf = plane(p, 0, 0, 1, 0, 0, LINE_Z), plb = plane(p, 0, 0, -1, 0, 0, -D - LINE_Z);
		plane_t pf0 = plane(p, 0, 0, 1, 0, 0, 0), pb0 = plane(p, 0, 0, -1, 0, 0, -D);
		const plane_t *pf = &pf0, *pb = &pb0;
		bool see_f = seen(pf), see_b = seen(pb);
		if (pt->body.n < 3) continue;
		struct proj *j = &p->pj[i];
		const prop_poly_t *L = &pt->line, *B = &pt->body, *G = &pt->glint;
		uint16_t lc = c16(pt->paint.line), fc = c16(pt->paint.front);
		/* the outline round the whole; the grown face the viewer sees is covered by its own edge line anyway */
		if (!see_f) add(j->lfr, L->n, L->ends, L->nc, lc, &plf, BEHIND);
		if (!see_b) add(j->lbk, L->n, L->ends, L->nc, lc, &plb, BEHIND);
		/* a part thinner than this is a print or a thread: its sides would be slivers, nothing to see */
		if (D >= 2) {
			walls(p, L, j->loc[0], j->lfr, j->lbk, &pt->paint, true);
			walls(p, B, j->loc[1], j->fr[1], j->bk[1], &pt->paint, false);
		}
		if (see_f) {
			add(j->fr[0], L->n, L->ends, L->nc, lc, pf, ZQ);
			add(j->fr[1], B->n, B->ends, B->nc, fc, pf, ZQ * 1.5f);
		}
		if (see_b) {
			add(j->bk[0], L->n, L->ends, L->nc, lc, pb, ZQ);
			add(j->bk[1], B->n, B->ends, B->nc, fc, pb, ZQ * 1.5f);
		}
		if (G->n >= 3) {
			uint16_t gc = c16(pt->paint.glint);
			if (see_f) add(j->fr[2], G->n, G->ends, G->nc, gc, pf, 2.5f * ZQ);
			else if (see_b) add(j->bk[2], G->n, G->ends, G->nc, gc, pb, 2.5f * ZQ);
		}
	}
}

static void render(prop_t *p)
{
	p->ca = cosf(p->yaw);
	p->sa = sinf(p->yaw);
	/* the turn, a steady tilt and whatever wobble is asked for (prop_wobble) */
	float pitch = p->tilt, roll = p->roll;
	p->cb = cosf(pitch);
	p->sb = sinf(pitch);
	p->cc = cosf(roll);
	p->sc = sinf(roll);
	p->cx = p->ox >= 0 ? p->ox : p->w / 2.0f;
	p->cy = (p->oy >= 0 ? p->oy : p->h / 2.0f) + p->lift;

	/* every polygon projected once; the box: the outline out of the face and the back */
	lv_area_t old = p->box, b = {p->w, p->h, -1, -1};
	for (int i = 0; i < p->parts; i++) {
		part_t *pt = &p->part[i];
		struct proj *j = &p->pj[i];
		part_matrix(pt);
		cur_part = pt;
		const float D = part_depth(p, pt);
		/* the face (z = 0, normal towards the viewer) and the back (z = -D, normal away) */
		plane_t pf = plane(p, 0, 0, 1, 0, 0, 0);
		bool see_f = seen(&pf);
		const prop_poly_t *poly[3] = {&pt->line, &pt->body, &pt->glint};
		/* seen from behind, the glint is mirrored about the middle of its own part (not the prop's) */
		float mx = 0;
		if (!see_f && pt->body.n) {
			float lo = pt->body.p[0].x, hi = lo;
			for (int k = 1; k < pt->body.n; k++) {
				lo = LV_MIN(lo, pt->body.p[k].x);
				hi = LV_MAX(hi, pt->body.p[k].x);
			}
			mx = lo + hi;
		}
		for (int w = 0; w < 3; w++) {
			const prop_poly_t *o = poly[w];
			for (int k = 0; k < o->n; k++) {
				prop_pt_t v = o->p[k];
				if (w == 2 && !see_f) v.x = mx - v.x; /* seen from behind, the glint stays towards the light */
				prop_pt_t l = v;
				j->loc[w][k] = l;
				if (w < 2 || see_f) j->fr[w][k] = project(p, l, 0);
				if (w < 2 || !see_f) j->bk[w][k] = project(p, l, -D);
				if (w == 0) {
					prop_pt_t q[2] = {project(p, l, LINE_Z), project(p, l, -D - LINE_Z)};
					j->lfr[k] = q[0];
					j->lbk[k] = q[1];
					for (int zi = 0; zi < 2; zi++) {
						b.x1 = LV_MIN(b.x1, (int)q[zi].x);
						b.x2 = LV_MAX(b.x2, (int)q[zi].x);
						b.y1 = LV_MIN(b.y1, (int)q[zi].y);
						b.y2 = LV_MAX(b.y2, (int)q[zi].y);
					}
				}
			}
		}
	}
	b.x1 = LV_MAX(b.x1 - 2, 0);
	b.y1 = LV_MAX(b.y1 - 2, 0);
	b.x2 = LV_MIN(b.x2 + 2, p->w - 1);
	b.y2 = LV_MIN(b.y2 + 2, p->h - 1);
	if (b.x2 < b.x1 || b.y2 < b.y1) b = (lv_area_t){0, 0, 0, 0};
	p->box = b;

	make_list(p);
	const int wb = b.x2 - b.x1 + 1;
	for (int y0 = b.y1; y0 <= b.y2; y0 += strip_rows) {
		int y1 = LV_MIN(y0 + strip_rows - 1, b.y2);
		tile_y = y0;
		clip = (lv_area_t){b.x1, y0, b.x2, y1};
		for (int y = y0; y <= y1; y++) {
			memset(tile_c + (y - y0) * p->w + b.x1, 0, wb * 2);
			int16_t *z = tile_z + (y - y0) * p->w + b.x1;
			for (int x = 0; x < wb; x++) z[x] = INT16_MIN;
		}
		for (int i = 0; i < n_items; i++)
			if (items[i].yb >= y0 && items[i].ya <= y1) raster(p, &items[i]);
		for (int y = y0; y <= y1; y++) memcpy(p->band[y / BAND_ROWS] + (y % BAND_ROWS) * p->w + b.x1, tile_c + (y - y0) * p->w + b.x1, wb * 2);
	}

	for (int i = 0; i < BANDS; i++) {
		lv_image_dsc_t *m = &p->band_img[i];
		int y0 = LV_MAX(b.y1, i * BAND_ROWS), y1 = LV_MIN(b.y2, (i + 1) * BAND_ROWS - 1);
		lv_image_cache_drop(m);
		m->data = NULL; /* nothing painted in it */
		if (y1 < y0 || !p->band[i]) continue;
		m->header.magic = LV_IMAGE_HEADER_MAGIC;
		m->header.cf = LV_COLOR_FORMAT_RGB565;
		m->header.w = wb;
		m->header.h = y1 - y0 + 1;
		m->header.stride = p->w * 2;
		m->data = (const uint8_t *)(p->band[i] + (y0 % BAND_ROWS) * p->w + b.x1);
		m->data_size = (uint32_t)(m->header.h * p->w * 2);
	}

	/* the decal on the face turned towards the viewer: its centre and its width and height there (it is only
	 * squeezed, not slanted: under this mild perspective that is what the eye sees) */
	p->dsx = 0;
	if (p->decal && p->parts && p->decal->header.w && p->decal->header.h) {
		/* on the first part */
		cur_part = &p->part[0];
		plane_t pf = plane(p, 0, 0, 1, 0, 0, 0);
		float z = seen(&pf) ? 0 : -part_depth(p, cur_part), hw = p->decal->header.w / 2.0f, hh = p->decal->header.h / 2.0f;
		prop_pt_t c0 = project(p, (prop_pt_t){p->decal_x, p->decal_y}, z);
		prop_pt_t l = project(p, (prop_pt_t){p->decal_x - hw, p->decal_y}, z), r = project(p, (prop_pt_t){p->decal_x + hw, p->decal_y}, z);
		prop_pt_t t = project(p, (prop_pt_t){p->decal_x, p->decal_y - hh}, z), bt = project(p, (prop_pt_t){p->decal_x, p->decal_y + hh}, z);
		float sx = fabsf(r.x - l.x) / (2 * hw), sy = fabsf(bt.y - t.y) / (2 * hh);
		/* nearly edge-on it would be a smear: gone */
		if (sx > 0.2f) {
			p->dx = c0.x;
			p->dy = c0.y;
			p->dsx = sx;
			p->dsy = sy;
		}
	}

	/* on the screen: where it was and where it is now */
	lv_area_t c, u = b;
	lv_obj_get_coords(p->obj, &c);
	if (old.x2 >= old.x1) {
		u.x1 = LV_MIN(old.x1, b.x1);
		u.y1 = LV_MIN(old.y1, b.y1);
		u.x2 = LV_MAX(old.x2, b.x2);
		u.y2 = LV_MAX(old.y2, b.y2);
	}
	lv_area_move(&u, c.x1, c.y1);
	lv_obj_invalidate_area(p->obj, &u);
}

static void draw_cb(lv_event_t *e)
{
	prop_t *p = lv_event_get_user_data(e);
	if (p->box.x2 < p->box.x1) return;
	lv_area_t c;
	lv_obj_get_coords(p->obj, &c);
	for (int i = 0; i < BANDS; i++) {
		if (!p->band_img[i].data) continue;
		int y = c.y1 + LV_MAX(p->box.y1, i * BAND_ROWS);
		lv_area_t a = {c.x1 + p->box.x1, y, c.x1 + p->box.x2, y + p->band_img[i].header.h - 1};
		lv_draw_image_dsc_t d;
		lv_draw_image_dsc_init(&d);
		d.src = &p->band_img[i];
		lv_draw_image(lv_event_get_layer(e), &d, &a);
	}
	if (p->decal && p->dsx > 0) {
		const int w = p->decal->header.w, h = p->decal->header.h;
		lv_draw_image_dsc_t k;
		lv_draw_image_dsc_init(&k);
		k.src = p->decal;
		k.scale_x = (int32_t)(p->dsx * LV_SCALE_NONE);
		k.scale_y = (int32_t)(p->dsy * LV_SCALE_NONE);
		k.pivot.x = w / 2;
		k.pivot.y = h / 2;
		int x1 = c.x1 + (int)lroundf(p->dx) - w / 2, y1 = c.y1 + (int)lroundf(p->dy) - h / 2;
		lv_area_t ka = {x1, y1, x1 + w - 1, y1 + h - 1};
		lv_draw_image(lv_event_get_layer(e), &k, &ka);
	}
}

/* ---------- the show ---------- */

/* It turns slowly, always the same way round, its speed drifting a little. Nothing is done off the screen. */
/* The picture's memory goes back: nothing is shown until it is painted again. */
static void drop_picture(prop_t *p)
{
	p->box = (lv_area_t){0, 0, -1, -1};
	for (int i = 0; i < BANDS; i++) {
		if (!p->band[i]) continue;
		lv_image_cache_drop(&p->band_img[i]);
		p->band_img[i].data = NULL;
		heap_caps_free(p->band[i]);
		p->band[i] = NULL;
	}
}

static prop_t *all_props;

/* Memory for the whole picture; false: not all of it is to be had now. */
static bool have_picture(prop_t *p)
{
	if (p->band[0]) return true;
	for (prop_t *o = all_props; o; o = o->next)
		if (o != p && !lv_obj_is_visible(o->obj)) drop_picture(o);
	for (int i = 0; i * BAND_ROWS < p->h; i++) {
		p->band[i] = heap_caps_malloc((size_t)p->w * BAND_ROWS * 2, MALLOC_CAP_SPIRAM);
		if (p->band[i]) continue;
		static uint32_t told;
		if (!told || lv_tick_elaps(told) > 5000) {
			told = LV_MAX(lv_tick_get(), 1);
			ESP_LOGE("prop", "no memory for a picture of %d x %d (free %u, largest %u)", p->w, p->h,
					(unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
		}
		drop_picture(p);
		return false;
	}
	return true;
}

/* All pictures at once are 660 KB of the PSRAM, more than there is to spare: with them there from the start, yena's
 * first messages took what was left, a frame was lost and the connection with it. So a picture is there from the first
 * look at the prop until it has been out of sight this long, or until another one needs room: two at most, those of a
 * page turn. */
#define KEEP_MS 4000

static void tick(lv_timer_t *t)
{
	prop_t *p = lv_timer_get_user_data(t);
	uint32_t now = lv_tick_get();
	float dt = (now - p->last_ms) / 1000.0f;
	p->last_ms = now;
	if (!lv_obj_is_visible(p->obj)) {
		if (now - p->seen_ms > KEEP_MS) drop_picture(p);
		return;
	}
	p->seen_ms = now;
	if (!have_picture(p)) return; /* the next frame tries again */
	/* held (its page moving): the last picture moves with the page, nothing is painted; one never painted is */
	if (held && p->box.x2 >= p->box.x1) return;
	if (dt > 0.3f) dt = 0.3f; /* a frame at the lowest rate: the same speed */
	if ((int32_t)(now - p->next_ms) >= 0) {
		p->next_ms = now + lv_rand(7000, 14000);
		/* always the same way round (a stop and a turn back looked like a freeze): only a little faster or slower */
		p->spin_goal = p->spin_base * (int)lv_rand(80, 120) / 100.0f;
	}
	if (p->aimed) {
		/* to the asked yaw the short way, quickly; the turning starts again from nothing after */
		float d = fmodf(p->aim_yaw - p->yaw, 2 * (float)M_PI);
		if (d > (float)M_PI) d -= 2 * (float)M_PI;
		if (d < -(float)M_PI) d += 2 * (float)M_PI;
		/* there and nothing changed: the picture is the same, nothing to paint */
		if (fabsf(d) < 0.0005f && !p->dirty && p->box.x2 >= p->box.x1) return;
		p->yaw += d * (1 - expf(-dt / 0.12f));
		p->spin = 0;
	} else {
		/* the speed eases over about two seconds */
		p->spin += (p->spin_goal - p->spin) * (1 - expf(-dt / 0.9f));
		p->yaw = fmodf(p->yaw + p->spin * dt, 2 * (float)M_PI);
	}
	int64_t t0 = esp_timer_get_time();
	p->dirty = false;
	render(p);
	perf_add(&perf_prop, esp_timer_get_time() - t0);
}


/* ---------- making one ---------- */


prop_t *prop_create(lv_obj_t *parent, int w, int h, float depth)
{
	prop_t *p = heap_caps_calloc(1, sizeof(prop_t), MALLOC_CAP_SPIRAM);
	if (!p) return NULL;
	if (w > STRIP_W) w = STRIP_W;
	if (h > BANDS * BAND_ROWS) h = BANDS * BAND_ROWS;
	if (!tile_c) {
		/* In PSRAM: internal RAM is not to be touched (the panel's driver copies every flush through an internal DMA
		 * buffer of up to 46 KB, and Wi-Fi with TLS takes much of the rest: a strip there once left the screen dead).
		 * A strip is small enough to stay in the cache while it is painted. */
		strip_rows = STRIP_ROWS;
		tile_c = heap_caps_malloc(STRIP_W * strip_rows * 2, MALLOC_CAP_SPIRAM);
		tile_z = heap_caps_malloc(STRIP_W * strip_rows * 2, MALLOC_CAP_SPIRAM);
	}
	if (!edges) {
		edges = heap_caps_malloc(sizeof(edge_t) * MAX_EDGES, MALLOC_CAP_SPIRAM);
		items = heap_caps_malloc(sizeof(item_t) * MAX_ITEMS, MALLOC_CAP_SPIRAM);
	}
	if (!tile_c || !tile_z || !edges || !items) {
		heap_caps_free(p);
		return NULL;
	}
	p->w = w;
	p->h = h;
	p->depth = depth;
	p->box = (lv_area_t){0, 0, -1, -1};
	p->yaw = 0.4f;
	p->tilt = TILT;
	p->scale = 1;
	p->ox = p->oy = -1;
	p->spin = p->spin_goal = p->spin_base = 0.75f;
	p->last_ms = lv_tick_get();
	p->next_ms = p->last_ms + 9000;
	p->obj = lv_obj_create(parent);
	lv_obj_remove_style_all(p->obj);
	lv_obj_set_size(p->obj, w, h);
	lv_obj_remove_flag(p->obj, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(p->obj, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(p->obj, draw_cb, LV_EVENT_DRAW_MAIN, p);
	p->timer = lv_timer_create(tick, frame_ms, p);
	p->next = all_props;
	all_props = p;
	return p;
}

lv_obj_t *prop_obj(prop_t *p) { return p ? p->obj : NULL; }

int prop_add_part(prop_t *p, const prop_poly_t *line, const prop_poly_t *body, const prop_poly_t *glint, const prop_paint_t *paint)
{
	if (!p || p->parts >= PROP_PARTS) return -1;
	/* this frame's points: room for the parts it has, not for PROP_PARTS (8 KB a part) */
	struct proj *pj = heap_caps_realloc(p->pj, sizeof(struct proj) * (p->parts + 1), MALLOC_CAP_SPIRAM);
	if (!pj) return -1;
	p->pj = pj;
	part_t *part = heap_caps_realloc(p->part, sizeof(part_t) * (p->parts + 1), MALLOC_CAP_SPIRAM);
	if (!part) return -1;
	p->part = part;
	part_t *pt = &p->part[p->parts];
	memset(pt, 0, sizeof(*pt));
	pt->line = *line;
	pt->body = *body;
	if (glint) pt->glint = *glint;
	else pt->glint.n = 0;
	pt->paint = *paint;
	pt->rx = pt->ry = pt->tx = pt->ty = pt->tz = 0;
	pt->depth = -1;
	return p->parts++;
}

void prop_shape(prop_t *p, int part, const prop_poly_t *line, const prop_poly_t *body, const prop_poly_t *glint)
{
	if (!p || part < 0 || part >= p->parts) return;
	part_t *pt = &p->part[part];
	pt->line = *line;
	pt->body = *body;
	if (glint) pt->glint = *glint;
	else pt->glint.n = 0;
	p->dirty = true;
}

void prop_paint(prop_t *p, int part, const prop_paint_t *paint)
{
	if (p && part >= 0 && part < p->parts) {
		p->part[part].paint = *paint;
		p->dirty = true;
	}
}

void prop_fps(int fps)
{
	frame_ms = 1000 / (fps < 1 ? 1 : fps);
	for (prop_t *p = all_props; p; p = p->next)
		if (p->timer) lv_timer_set_period(p->timer, frame_ms);
}

void prop_hold(bool on) { held = on; }

void prop_drop_all(void)
{
	for (prop_t *p = all_props; p; p = p->next) {
		if (p->timer) lv_timer_delete(p->timer);
		p->timer = NULL;
		drop_picture(p);
		heap_caps_free(p->pj);
		p->pj = NULL;
	}
	all_props = NULL;
}


void prop_decal(prop_t *p, const lv_image_dsc_t *img, float x, float y)
{
	if (!p) return;
	p->decal = img;
	p->decal_x = x;
	p->decal_y = y;
	if (img) lv_image_cache_drop(img);
	p->dirty = true;
}

void prop_spin(prop_t *p, float speed)
{
	if (p) p->spin = p->spin_goal = p->spin_base = speed;
}

void prop_part_place(prop_t *p, int part, float rx, float ry, float tx, float ty, float tz)
{
	if (!p || part < 0 || part >= p->parts) return;
	part_t *pt = &p->part[part];
	pt->rx = rx;
	pt->ry = ry;
	pt->tx = tx;
	pt->ty = ty;
	pt->tz = tz;
	p->dirty = true;
}

void prop_part_depth(prop_t *p, int part, float depth)
{
	if (p && part >= 0 && part < p->parts) {
		p->part[part].depth = depth;
		p->dirty = true;
	}
}

void prop_tilt(prop_t *p, float pitch)
{
	if (p) {
		p->tilt = pitch;
		p->dirty = true;
	}
}

void prop_aim(prop_t *p, bool on, float yaw)
{
	if (!p) return;
	p->aimed = on;
	p->aim_yaw = yaw;
	if (!on) p->spin = 0; /* eases back up to its speed */
}

void prop_wobble(prop_t *p, float roll, float lift)
{
	if (!p || (p->roll == roll && p->lift == lift)) return;
	p->roll = roll;
	p->lift = lift;
	p->dirty = true;
}

void prop_scale(prop_t *p, float k)
{
	if (p && k > 0) {
		p->scale = k;
		p->dirty = true;
	}
}

void prop_origin(prop_t *p, float x, float y)
{
	if (!p) return;
	p->ox = x;
	p->oy = y;
	p->dirty = true;
}
