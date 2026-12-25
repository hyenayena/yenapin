#include <math.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "slice.h"
#include "misc/cache/instance/lv_image_cache.h"

/* The slice as a map seen from above: for each point its height and what is on top. x right, y towards the viewer, the
 * crust's middle at the top, the tip at the bottom. */
#define MW 288
#define MH 290
#define R 276.0f          /* the tip to the crust's edge */
#define HALF 0.49f        /* rad, each side */
#define CRUST 40.0f
#define TIPX (MW / 2)
#define TIPY (MH - 6)
enum { M_NONE, M_CHEESE, M_CRUST, M_PEP, M_BASIL };

/* Seen from above at an angle: the ground's y is shortened by CA, a height rises by SA. */
#define CA 0.80f
#define SA 0.60f
#define HMAX 46
#define IW MW
#define IH ((int)(MH * CA + HMAX * SA) + 1)

static uint8_t *hmap, *mmap; /* the heights in quarters, what is there */
static uint16_t *top;         /* its colour from above, lit */
static uint16_t *pic;
static lv_image_dsc_t img;
static lv_obj_t *obj;
static int taken;

/* from the tip, degrees off the middle line, radius */
static const float BITES[SLICE_BITES][3] = {
	{12, 0, 44}, {58, -14, 36}, {72, 15, 39}, {108, -19, 41}, {116, 9, 43}, {158, -23, 41}, {146, 24, 38}, {166, 1, 43},
	{198, 20, 44}, {212, -12, 46}, {252, 23, 52}, {252, -24, 56}, {256, 0, 90},
};
/* all that is nearer to the tip than this is gone after bite i: no leftovers between the bites */
static const float GONE[SLICE_BITES] = {0, 38, 62, 74, 98, 106, 124, 146, 160, 186, 202, 216, 400};

typedef struct { float x, y, vx, vy, r; uint32_t c; } crumb_t;
#define CRUMBS 12
static crumb_t crumb[CRUMBS];
static float crumb_t0 = 1;

/* a sine from a table: the slice is painted while the update waits */
static float sines[256];
static float wave(float a) { return sines[(int)(a * (256 / (2 * (float)M_PI)) + 65536) & 255]; }

static float noise(float x, float y)
{
	return wave(x * 0.13f + 2 * wave(y * 0.07f)) * wave(y * 0.11f + 1.57f + 1.7f * wave(x * 0.05f));
}

static void polar(float d, float deg, float *x, float *y)
{
	float a = deg * (float)M_PI / 180;
	*x = TIPX + d * sinf(a);
	*y = TIPY - d * cosf(a);
}

static void bake(void)
{
	static const float PEP[][3] = {{74, -3, 21}, {128, 16, 23}, {136, -15, 23}, {186, 1, 24}, {204, -21, 22}, {206, 21, 21}};
	static const float LEAF[][3] = {{104, 1, 0.5f}, {170, 13, 2.2f}, {172, -13, -0.6f}, {222, 9, 1.2f}};
	for (int y = 0; y < MH; y++) {
		for (int x = 0; x < MW; x++) {
			float dx = x - TIPX, dy = TIPY - y;
			float d = sqrtf(dx * dx + dy * dy), a = atan2f(dx, dy);
			/* the cut edges are not quite straight, the crust's rim not quite round */
			float side = (HALF - fabsf(a)) * d + 1.2f * noise(d * 1.7f, a > 0 ? 40 : 90);
			float rim = R - d + 2.5f * noise(a * 160, 30);
			float h = 0;
			int m = M_NONE;
			if (side > 0 && rim > 0 && d > 4) {
				float in = rim - CRUST; /* > 0: inside the crust */
				if (in < 0) {
					float k = (rim - CRUST / 2) / (CRUST / 2);
					h = 16 + 28 * sqrtf(fmaxf(0, 1 - k * k)) + 1.4f * noise(x * 1.3f, y * 1.3f);
					m = M_CRUST;
				} else {
					h = 24 + 1.6f * noise(x, y) + 1.0f * noise(x * 2.3f + 50, y * 2.1f) + 5 * expf(-in / 7);
					m = M_CHEESE;
				}
				if (side < 5) h -= (5 - side) * (5 - side) * 0.22f; /* rounded off at the cut */
				if (m == M_CHEESE) {
					for (size_t i = 0; i < sizeof(PEP) / sizeof(PEP[0]); i++) {
						float px, py;
						polar(PEP[i][0], PEP[i][1], &px, &py);
						float q = sqrtf((x - px) * (x - px) + (y - py) * (y - py)) / PEP[i][2];
						if (q < 1) {
							m = M_PEP;
							h = 27 + 4 * q * q * q + (q > 0.93f ? -2 : 0); /* a little cup */
						}
					}
					for (size_t i = 0; i < sizeof(LEAF) / sizeof(LEAF[0]); i++) {
						float px, py, c = cosf(LEAF[i][2]), s = sinf(LEAF[i][2]);
						polar(LEAF[i][0], LEAF[i][1], &px, &py);
						float u = ((x - px) * c + (y - py) * s) / 17, v = (-(x - px) * s + (y - py) * c) / 8;
						float w = 1 - u * u;
						if (w > 0 && fabsf(v) < w) {
							m = M_BASIL;
							h = 31 + 2 * w - 2 * fabsf(v) - (fabsf(v) < 0.12f ? 1.5f : 0);
						}
					}
				}
			}
			hmap[y * MW + x] = (uint8_t)LV_CLAMP(0, h * 4, 4 * HMAX); /* quarters */
			mmap[y * MW + x] = (uint8_t)m;
		}
	}
}

/* Takes bite k out of the map: a round mouthful, a dent for each tooth on its rim. Grows b by what went. */
static void take(int k, lv_area_t *b)
{
	float bx, by, r = BITES[k][2];
	polar(BITES[k][0], BITES[k][1], &bx, &by);
	int teeth = (int)(r / 3.2f);
	for (int y = 0; y < MH; y++) {
		for (int x = 0; x < MW; x++) {
			uint8_t *h = &hmap[y * MW + x];
			if (!*h) continue;
			float tx = x - TIPX, ty = TIPY - y, dx = x - bx, dy = y - by;
			float d2 = dx * dx + dy * dy;
			bool gone = tx * tx + ty * ty < GONE[k] * GONE[k] || d2 < (r - 1) * (r - 1);
			if (!gone && d2 < (r + 9) * (r + 9))
				gone = sqrtf(d2) < r + 7 * fabsf(sinf(atan2f(dy, dx) * teeth / 2 + k));
			if (!gone) continue;
			*h = 0;
			b->x1 = LV_MIN(b->x1, x);
			b->x2 = LV_MAX(b->x2, x);
			b->y1 = LV_MIN(b->y1, y);
			b->y2 = LV_MAX(b->y2, y);
		}
	}
}

static uint32_t shade(uint32_t c, float k)
{
	int r = (int)((c >> 16) * k), g = (int)((c >> 8 & 255) * k), b = (int)((c & 255) * k);
	return (uint32_t)LV_MIN(r, 255) << 16 | (uint32_t)LV_MIN(g, 255) << 8 | (uint32_t)LV_MIN(b, 255);
}

static uint32_t mix(uint32_t a, uint32_t b, float k)
{
	k = LV_CLAMP(0, k, 1);
	uint32_t o = 0;
	for (int s = 0; s < 24; s += 8) o |= (uint32_t)((a >> s & 255) * (1 - k) + (b >> s & 255) * k) << s;
	return o;
}

static float height(int x, int y) { return x < 0 || y < 0 || x >= MW || y >= MH ? 0 : hmap[y * MW + x] * 0.25f; }

/* The colours from above, lit from the upper left. */
static void light_up(void)
{
	for (int y = 0; y < MH; y++) {
		for (int x = 0; x < MW; x++) {
			int m = mmap[y * MW + x];
			if (m == M_NONE) continue;
			float gx = height(x + 2, y) - height(x - 2, y), gy = height(x, y + 2) - height(x, y - 2);
			gx = LV_CLAMP(-8, gx, 8);
			gy = LV_CLAMP(-8, gy, 8);
			float l = 1 / sqrtf(gx * gx + gy * gy + 16);
			/* light from the upper left, above */
			float lit = (0.45f * gx + 0.35f * gy + 0.82f * 4) * l;
			float k = 0.52f + 0.56f * fmaxf(lit, 0), spec = fmaxf(0, (0.30f * gx - 0.10f * gy + 0.95f * 4) * l);
			uint32_t c;
			switch (m) {
			case M_CRUST:
				c = mix(0xE9A84C, 0xB86A24, 0.45f + 0.75f * noise(x * 0.9f, y * 1.4f + 20));
				break;
			case M_PEP:
				c = mix(0xD23A2A, 0x9E1F18, noise(x * 4.3f, y * 4.7f) > 0.55f ? 0.7f : 0.1f);
				break;
			case M_BASIL:
				c = 0x3E9B3C;
				break;
			default:
				c = mix(0xFFCB3D, 0xF29A2E, 0.9f * noise(x * 0.8f + 9, y * 0.9f) - 0.25f);
			}
			c = shade(c, k);
			if (m == M_CHEESE || m == M_PEP) c = mix(c, 0xFFFFFF, 0.45f * powf(spec, 60) * (lit > 0.9f ? 1 : 0.4f));
			top[y * MW + x] = (uint16_t)((c >> 19 & 31) << 11 | (c >> 10 & 63) << 5 | (c >> 3 & 31));
		}
	}
}

/* The colour seen at a point of the picture; 0: nothing there. */
static uint32_t look(float sx, float sy)
{
	int x = (int)sx;
	/* down along the view: the ray goes away from the viewer as it goes down */
	for (float z = HMAX; z > 0; z -= 1.0f) {
		float fy = (sy - (HMAX - z) * SA) / CA;
		int y = (int)fy;
		if (y < 0) return 0;
		if (y >= MH) continue;
		float h = height(x, y);
		if (h < z) continue;
		int m = mmap[y * MW + x];
		if (h - z > 2.2f) {
			/* a wall: what is inside, by the height */
			float n = noise(x * 3.1f, z * 9 + y * 0.6f);
			uint32_t c;
			if (m == M_CRUST) c = z < 6 ? 0xC98A3C : h - z < 5 ? 0xD9983F : mix(0xF6DFAE, 0xE3BE7E, n > 0.45f ? 1 : 0);
			else if (z < 5) c = 0xC4843A;                    /* the baked bottom */
			else if (z < 16) c = mix(0xF6DFAE, 0xE0BA7A, n > 0.45f ? 1 : 0); /* dough and its pores */
			else if (z < 19) c = 0xC23A1E;                 /* sauce */
			else if (m == M_PEP && z > 24) c = 0xA5261C;
			else c = 0xFFC93C;                               /* cheese */
			/* how the wall faces: from its neighbours */
			float g = height(x + 3, y) - height(x - 3, y);
			return shade(c, 0.86f - LV_CLAMP(-0.16f, g * 0.008f, 0.16f));
		}
		uint16_t c = top[y * MW + x];
		return (uint32_t)(c >> 11) << 19 | (uint32_t)(c >> 5 & 63) << 10 | (uint32_t)(c & 31) << 3;
	}
	return 0;
}

/* Paints the picture where the map's area is seen. */
static void paint(const lv_area_t *m)
{
	int y1 = LV_MAX((int)(m->y1 * CA) - 3, 0), y2 = LV_MIN((int)(m->y2 * CA + HMAX * SA) + 3, IH - 1);
	int x1 = LV_MAX(m->x1 - 4, 0), x2 = LV_MIN(m->x2 + 4, IW - 1);
	for (int y = y1; y <= y2; y++) {
		for (int x = x1; x <= x2; x++) {
			int r = 0, g = 0, b = 0;
			/* 2 x 2 samples; a point over nothing is the screen's black */
			for (int i = 0; i < 4; i++) {
				uint32_t c = look(x + 0.25f + 0.5f * (i & 1), y + 0.25f + 0.5f * (i >> 1));
				r += c >> 16;
				g += c >> 8 & 255;
				b += c & 255;
			}
			pic[y * IW + x] = (uint16_t)((r / 4 >> 3) << 11 | (g / 4 >> 2) << 5 | (b / 4 >> 3));
		}
	}
	lv_image_cache_drop(&img);
}

static void draw_cb(lv_event_t *e)
{
	lv_layer_t *l = lv_event_get_layer(e);
	lv_area_t o;
	lv_obj_get_coords(obj, &o);
	if (taken < SLICE_BITES) {
		lv_draw_image_dsc_t d;
		lv_draw_image_dsc_init(&d);
		d.src = &img;
		lv_area_t a = {o.x1, o.y1, o.x1 + IW - 1, o.y1 + IH - 1};
		lv_draw_image(l, &d, &a);
	}
	if (crumb_t0 >= 1) return;
	lv_draw_rect_dsc_t d;
	lv_draw_rect_dsc_init(&d);
	d.radius = 2;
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
	hmap = heap_caps_malloc(MW * MH, MALLOC_CAP_SPIRAM);
	mmap = heap_caps_malloc(MW * MH, MALLOC_CAP_SPIRAM);
	top = heap_caps_malloc(MW * MH * 2, MALLOC_CAP_SPIRAM);
	pic = heap_caps_malloc(IW * IH * 2, MALLOC_CAP_SPIRAM);
	if (!hmap || !mmap || !top || !pic) {
		heap_caps_free(hmap);
		heap_caps_free(mmap);
		heap_caps_free(top);
		heap_caps_free(pic);
		hmap = mmap = NULL;
		top = pic = NULL;
		return NULL;
	}
	memset(&img, 0, sizeof(img));
	img.header.magic = LV_IMAGE_HEADER_MAGIC;
	img.header.cf = LV_COLOR_FORMAT_RGB565;
	img.header.w = IW;
	img.header.h = IH;
	img.header.stride = IW * 2;
	img.data = (const uint8_t *)pic;
	img.data_size = IW * IH * 2;
	taken = 0;
	for (int i = 0; i < 256; i++) sines[i] = sinf(i * 2 * (float)M_PI / 256);
	bake();
	light_up();
	paint(&(lv_area_t){0, 0, MW - 1, MH - 1});
	obj = lv_obj_create(parent);
	lv_obj_remove_style_all(obj);
	lv_obj_set_size(obj, IW, IH + 40); /* room for the crumbs to fall */
	lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_event_cb(obj, draw_cb, LV_EVENT_DRAW_MAIN, NULL);
	return obj;
}

void slice_bites(int n, bool crumbs)
{
	if (!obj || n <= taken) return;
	n = LV_MIN(n, SLICE_BITES);
	lv_area_t b = {MW, MH, -1, -1};
	while (taken < n) take(taken++, &b);
	if (taken < SLICE_BITES && b.x2 >= 0) paint(&b);
	lv_obj_invalidate(obj);
	if (!crumbs) return;
	static const uint32_t C[] = {0xF6DFAE, 0xE3BE7E, 0xC98A3C, 0xFFC93C};
	float bx, by;
	polar(BITES[n - 1][0], BITES[n - 1][1], &bx, &by);
	for (int i = 0; i < CRUMBS; i++) {
		float a = (float)(esp_random() % 628) / 100, v = 20 + esp_random() % 60;
		crumb[i] = (crumb_t){bx + 24 * cosf(a), by * CA + 14 + 14 * sinf(a), v * cosf(a), -30 - (float)(esp_random() % 70), 1.5f + (esp_random() % 20) / 10.0f, C[i % 4]};
	}
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, obj);
	lv_anim_set_exec_cb(&a, crumbs_cb);
	lv_anim_set_values(&a, 0, 256);
	lv_anim_set_duration(&a, 600);
	lv_anim_start(&a);
}
