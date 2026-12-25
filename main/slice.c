#include <math.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "prop.h"
#include "slice.h"

/* The slice in the prop's plane: x right, y down, its tip at the bottom, (0, 0) in its middle. */
#define R 236.0f          /* the tip to the crust's edge */
#define HALF 0.49f        /* rad, each side */
#define CRUST 38.0f
#define TIP_Y 128.0f
#define OUT 5.0f          /* the outline */
#define PW 300
#define PH 300

/* from the tip, degrees off the middle line, radius */
static const float BITES[SLICE_BITES][3] = {
	{10, 0, 38}, {50, -14, 31}, {62, 15, 33}, {92, -19, 35}, {99, 9, 37}, {135, -23, 35}, {125, 24, 33}, {142, 1, 37},
	{169, 20, 38}, {181, -12, 39}, {215, 23, 45}, {215, -24, 48}, {219, 0, 90},
};
/* all that is nearer to the tip than this is gone after bite i: no leftovers between the bites */
static const float GONE[SLICE_BITES] = {0, 32, 53, 63, 84, 90, 106, 125, 137, 159, 173, 185, 400};

static const prop_paint_t DOUGH = {0x4A2508, 0xF6DFAE, 0xE8C488, 0x8A5214, 0xFFF3D8}; /* what a bite shows */
static const prop_paint_t RIM = {0x4A2508, 0xE8A54B, 0xC77F2A, 0x8A5214, 0xFFE0A8};
static const prop_paint_t CHEESE = {0x8A5200, 0xFFD54A, 0xE8B020, 0xA87810, 0xFFF6C0};
static const prop_paint_t PEP = {0x4A0A08, 0xD8332A, 0xA82018, 0x6E120E, 0xFF9A90};
enum { S_DOUGH, S_RIM, S_CHEESE, S_PEP };
/* flat with the eyes of the viewer enough to read, turned enough to see how thick it is */
#define TURN 0.5f

static prop_t *prop;
static lv_obj_t *root, *rain; /* all of it; the crumbs, over the slice */
static int taken;
static prop_poly_t *shape;    /* line, body, glint: filled for one part after another */

typedef struct { float x, y, vx, vy, r; uint32_t c; } crumb_t;
#define CRUMBS 12
static crumb_t crumb[CRUMBS];
static float crumb_t0 = 1;

static void polar(float d, float deg, float *x, float *y)
{
	float a = deg * (float)M_PI / 180;
	*x = d * sinf(a);
	*y = TIP_Y - d * cosf(a);
}

/* ---------- its shapes ----------
 * Bites come from below, so every shape of the slice is, for each x, what lies between an upper and a lower edge. */
typedef bool (*span_t)(float x, float *up, float *low);

/* The lower edge of what is left: the cut sides, then the bites, a dent for each tooth. */
static float left_low(float x)
{
	float y = TIP_Y - fabsf(x) / tanf(HALF);
	for (int k = 0; k < taken; k++) {
		float bx, by, r = BITES[k][2];
		polar(BITES[k][0], BITES[k][1], &bx, &by);
		float d = (x - bx) / r;
		if (fabsf(d) < 1) y = fminf(y, by - r * sqrtf(1 - d * d) - 9 * fabsf(sinf(asinf(d) * (int)(r / 9) + k)));
	}
	float g = taken ? GONE[taken - 1] : 0;
	if (fabsf(x) < g) y = fminf(y, TIP_Y - sqrtf(g * g - x * x));
	return y;
}

/* The arc of radius r round the tip. */
static float arc(float x, float r) { return fabsf(x) < r ? TIP_Y - sqrtf(r * r - x * x) : TIP_Y; }

static bool dough_span(float x, float *up, float *low)
{
	*up = arc(x, R - 3);
	*low = left_low(x);
	return *low - *up > 1;
}

static bool rim_span(float x, float *up, float *low)
{
	*up = arc(x, R);
	*low = fminf(left_low(x), arc(x, R - CRUST));
	return *low - *up > 1;
}

static bool cheese_span(float x, float *up, float *low)
{
	*up = arc(x, R - CRUST + 6);
	*low = left_low(x) - 11; /* the dough shows under it at a bite */
	return *low - *up > 1;
}

static bool glint_span(float x, float *up, float *low)
{
	*up = arc(x, R - 9);
	*low = arc(x, R - 14);
	return x > -84 && x < 10 && *low < left_low(x) - 6;
}

static const float PEPS[][3] = {{66, -3, 18}, {110, 16, 20}, {116, -15, 20}, {158, 1, 21}, {172, -20, 19}, {174, 21, 18}};
static int pep_i;
static bool pep_span(float x, float *up, float *low)
{
	float px, py, r = PEPS[pep_i][2];
	polar(PEPS[pep_i][0], PEPS[pep_i][1], &px, &py);
	float d = r * r - (x - px) * (x - px);
	if (d <= 0) return false;
	*up = py - sqrtf(d);
	*low = fminf(py + sqrtf(d), left_low(x) - 14);
	return *low - *up > 1;
}

/* The same grown by g all round. */
static bool grown(span_t f, float g, float x, float *up, float *low)
{
	if (g <= 0) return f(x, up, low);
	bool any = false;
	for (int i = -4; i <= 4; i++) {
		float u = g * i / 4, a, b, h = sqrtf(g * g - u * u);
		if (!f(x + u, &a, &b)) continue;
		*up = any ? fminf(*up, a - h) : a - h;
		*low = any ? fmaxf(*low, b + h) : b + h;
		any = true;
	}
	return any;
}

/* A shape before it is thinned out. */
typedef struct {
	int n, nc, ends[PROP_CONTOURS];
	prop_pt_t p[320];
} draft_t;
static draft_t *draft;

/* How far point i stands out of the line between its neighbours (twice the triangle's area). */
static float stands_out(const prop_pt_t *p, int s, int e, int i)
{
	prop_pt_t a = p[i > s ? i - 1 : e - 1], b = p[i], c = p[i + 1 < e ? i + 1 : s];
	return fabsf((b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y));
}

/* Leaves out the points that show least, until no more than max are left and all of them matter. The props' memory goes
 * with PROP_PTS, and there is none to spare: with bigger polygons Wi-Fi could not join. */
static void thin(draft_t *o, int max)
{
	for (;;) {
		int best = -1, in = 0;
		float least = 1e9f;
		for (int c = 0, s = 0; c < o->nc; s = o->ends[c++]) {
			if (o->ends[c] - s <= 4) continue;
			for (int i = s; i < o->ends[c]; i++) {
				float d = stands_out(o->p, s, o->ends[c], i);
				if (d < least) {
					least = d;
					best = i;
					in = c;
				}
			}
		}
		if (best < 0 || (o->n <= max && least > 1)) return;
		memmove(&o->p[best], &o->p[best + 1], (size_t)(--o->n - best) * sizeof(prop_pt_t));
		for (int c = in; c < o->nc; c++) o->ends[c]--;
	}
}

/* Adds f from x0 to x1 to a shape, n columns: a contour for each piece of it. */
static void add(prop_poly_t *to, span_t f, float g, float x0, float x1, int n)
{
	draft_t *o = draft;
	float up[80], low[80];
	int m = 0;
	n = LV_MIN(n, 80);
	o->n = o->nc = 0;
	for (int i = 0; i <= n; i++) {
		float x = x0 + (x1 - x0) * i / (n - 1), a = 0, b = 0;
		if (i < n && grown(f, g, x, &a, &b)) {
			up[m] = a;
			low[m++] = b;
			continue;
		}
		if (m > 1 && to->nc + o->nc < PROP_CONTOURS) {
			for (int k = 0; k < m; k++) o->p[o->n++] = (prop_pt_t){x0 + (x1 - x0) * (i - m + k) / (n - 1), up[k]};
			for (int k = m - 1; k >= 0; k--) o->p[o->n++] = (prop_pt_t){x0 + (x1 - x0) * (i - m + k) / (n - 1), low[k]};
			o->ends[o->nc++] = o->n;
		}
		m = 0;
	}
	thin(o, n < 40 ? 15 : PROP_PTS); /* six pepperoni share a shape */
	if (to->n + o->n > PROP_PTS) return;
	for (int c = 0; c < o->nc; c++) to->ends[to->nc++] = to->n + o->ends[c];
	memcpy(&to->p[to->n], o->p, (size_t)o->n * sizeof(prop_pt_t));
	to->n += o->n;
}

static void clear(void)
{
	for (int i = 0; i < 3; i++) shape[i].n = shape[i].nc = 0;
}

static void reshape(void)
{
	const float w = R * sinf(HALF);
	static const span_t SPAN[] = {dough_span, rim_span, cheese_span};
	for (int i = S_DOUGH; i <= S_CHEESE; i++) {
		clear();
		add(&shape[0], SPAN[i], i == S_CHEESE ? 3 : OUT, -w - OUT, w + OUT, 78);
		add(&shape[1], SPAN[i], 0, -w, w, 78);
		if (i == S_RIM) add(&shape[2], glint_span, 0, -84, 10, 24);
		prop_shape(prop, i, &shape[0], &shape[1], &shape[2]);
	}
	clear();
	for (pep_i = 0; pep_i < 6; pep_i++) {
		float px, py, r = PEPS[pep_i][2];
		polar(PEPS[pep_i][0], PEPS[pep_i][1], &px, &py);
		add(&shape[0], pep_span, 3, px - r - 2.9f, px + r + 2.9f, 13);
		add(&shape[1], pep_span, 0, px - r + 0.1f, px + r - 0.1f, 13);
	}
	prop_shape(prop, S_PEP, &shape[0], &shape[1], &shape[2]);
}

/* ---------- crumbs ---------- */

static void rain_cb(lv_event_t *e)
{
	if (crumb_t0 >= 1) return;
	lv_layer_t *l = lv_event_get_layer(e);
	lv_area_t o;
	lv_obj_get_coords(rain, &o);
	lv_draw_rect_dsc_t d;
	lv_draw_rect_dsc_init(&d);
	d.radius = 3;
	d.bg_opa = (lv_opa_t)(255 * LV_MIN(1, 3 * (1 - crumb_t0)));
	for (int i = 0; i < CRUMBS; i++) {
		const crumb_t *c = &crumb[i];
		float x = o.x1 + c->x + c->vx * crumb_t0, y = o.y1 + c->y + c->vy * crumb_t0 + 150 * crumb_t0 * crumb_t0;
		lv_area_t a = {(int)(x - c->r), (int)(y - c->r), (int)(x + c->r), (int)(y + c->r)};
		d.bg_color = lv_color_hex(c->c);
		lv_draw_rect(l, &d, &a);
	}
}

static void crumbs_cb(void *o, int32_t v)
{
	crumb_t0 = v / 256.0f;
	lv_obj_invalidate(o);
}

lv_obj_t *slice_create(lv_obj_t *parent)
{
	shape = heap_caps_calloc(3, sizeof(prop_poly_t), MALLOC_CAP_SPIRAM);
	draft = heap_caps_malloc(sizeof(draft_t), MALLOC_CAP_SPIRAM);
	if (!shape || !draft) return NULL;
	root = lv_obj_create(parent);
	lv_obj_remove_style_all(root);
	lv_obj_set_size(root, PW, PH);
	lv_obj_remove_flag(root, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	prop = prop_create(root, PW, PH, 26);
	if (!prop) {
		lv_obj_delete(root);
		return root = NULL;
	}
	taken = 0;
	clear();
	static const prop_paint_t *const PAINT[] = {&DOUGH, &RIM, &CHEESE, &PEP};
	for (int i = 0; i < 4; i++) prop_add_part(prop, &shape[0], &shape[1], NULL, PAINT[i]);
	/* the crust is thicker than the rest, the cheese and the pepperoni lie on the dough */
	prop_part_place(prop, S_DOUGH, 0, 0, 0, 0, 13);
	prop_part_depth(prop, S_RIM, 44);
	prop_part_place(prop, S_RIM, 0, 0, 0, 0, 23);
	prop_part_depth(prop, S_CHEESE, 4);
	prop_part_place(prop, S_CHEESE, 0, 0, 0, 0, 17);
	prop_part_depth(prop, S_PEP, 4);
	prop_part_place(prop, S_PEP, 0, 0, 0, 0, 21);
	reshape();
	prop_aim(prop, true, TURN);
	rain = lv_obj_create(root);
	lv_obj_remove_style_all(rain);
	lv_obj_set_size(rain, PW, PH);
	lv_obj_remove_flag(rain, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_event_cb(rain, rain_cb, LV_EVENT_DRAW_MAIN, NULL);
	return root;
}

void slice_bites(int n, bool crumbs)
{
	n = LV_MIN(n, SLICE_BITES);
	if (!root || n <= taken) return;
	taken = n;
	reshape();
	/* each bite pulls it round to the other side; in between it is still and nothing is painted */
	prop_aim(prop, true, n % 2 ? -TURN : TURN);
	if (!crumbs) return;
	static const uint32_t C[] = {0xF6DFAE, 0xE8C488, 0xC77F2A, 0xFFD54A};
	float bx, by;
	polar(BITES[n - 1][0], BITES[n - 1][1], &bx, &by);
	for (int i = 0; i < CRUMBS; i++) {
		float a = (float)(esp_random() % 628) / 100, v = 20 + esp_random() % 60;
		crumb[i] = (crumb_t){PW / 2 + bx + 20 * cosf(a), PH / 2 + by + 12 * sinf(a), v * cosf(a), -30 - (float)(esp_random() % 70), 2 + (esp_random() % 20) / 10.0f, C[i % 4]};
	}
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, rain);
	lv_anim_set_exec_cb(&a, crumbs_cb);
	lv_anim_set_values(&a, 0, 256);
	lv_anim_set_duration(&a, 600);
	lv_anim_start(&a);
}
