#include <math.h>
#include "esp_timer.h"
#include "sip.h"
#include "eyes.h"

/* The straw stands on the bottom edge in the middle; its top is in the mouth. All of it is drawn in one small object
 * under the eyes, so a frame redraws no more than that. */
#define CX 60            /* the middle of the object */
#define W (2 * CX)
#define TOP_Y 316        /* the object's top on the screen */
#define H (LV_VER_RES - TOP_Y)
#define MOUTH_Y 32       /* the mouth's middle, in the object */
#define STRAW_W 28
#define GLASS 3          /* the straw's wall */

#define C_SKIN 0xF8FCF8  /* the eyes' white */
#define C_WALL 0xD5E4EE
#define C_INSIDE 0x1B242C
#define C_DRINK 0xFFB81F
#define C_LIGHT 0xFFE08A
#define C_BLUSH 0xFF6F83

#define SIP_S 2.5f       /* a drink, three gulps */
#define REST_S 1.9f      /* then a look around */
#define GULPS 3

static lv_obj_t *obj, *blush[2];
static lv_timer_t *timer;
static sip_t (*want)(void);
static bool shown;
static sip_t state; /* what it is doing; SIP_NO: on its way out of sight, then nothing */
static float t;     /* seconds in the state */
static float in;    /* the straw: 0 below the edge .. 1 in the mouth */
static float mouth; /* 0 none .. 1 whole */
static float level; /* the drink in the straw: 0 .. 1 */
static float suck;  /* how hard it drinks now, 0..1 */
static int64_t last_us;

static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static float ease(float v) { return v * v * (3 - 2 * v); }
/* Moves v to a target, there in about s seconds. */
static void glide(float *v, float to, float s, float dt)
{
	float d = to - *v, step = dt / s;
	*v += d > step ? step : d < -step ? -step : d;
}

static void box(lv_layer_t *l, float cx, float y1, float w, float h, int r, uint32_t color, int opa)
{
	if (w < 1 || h < 1) return;
	lv_draw_rect_dsc_t d;
	lv_draw_rect_dsc_init(&d);
	d.bg_color = lv_color_hex(color);
	d.bg_opa = opa;
	d.radius = r;
	lv_area_t o;
	lv_obj_get_coords(obj, &o);
	int x = (int)lroundf(o.x1 + cx - w / 2), y = (int)lroundf(o.y1 + y1);
	lv_area_t a = {x, y, x + (int)lroundf(w) - 1, y + (int)lroundf(h) - 1};
	lv_draw_rect(l, &d, &a);
}

/* A gulp on its way up: k 0 at the edge .. 1 at the mouth; outside of that there is none. */
static bool gulp(int i, float *k)
{
	*k = (t - 0.15f - i * (SIP_S - 0.5f) / GULPS) / 0.85f;
	return state == SIP_DRINK && *k > 0 && *k < 1;
}

static void draw_cb(lv_event_t *e)
{
	lv_layer_t *l = lv_event_get_layer(e);
	float top = MOUTH_Y - 2 + (1 - ease(in)) * (H - MOUTH_Y + 8); /* the straw's top */
	const float len = H - MOUTH_Y;
	float k;
	if (top < H) {
		box(l, CX, top, STRAW_W, H - top + 12, 6, C_WALL, 255);
		for (int i = 0; i < GULPS; i++)
			if (gulp(i, &k)) box(l, CX, H - 18 - k * (len - 22), STRAW_W + 10 * sinf(k * (float)M_PI), 36, LV_RADIUS_CIRCLE, C_WALL, 255);
		box(l, CX, top + GLASS, STRAW_W - 2 * GLASS, H - top + 12, 4, C_INSIDE, 255);
		float drink = top + GLASS + (1 - level) * (H - top);
		box(l, CX, drink, STRAW_W - 2 * GLASS, H - drink + 12, 4, C_DRINK, 255);
		for (int i = 0; i < GULPS; i++) {
			if (!gulp(i, &k)) continue;
			float y = H - 18 - k * (len - 22);
			box(l, CX, y + GLASS, STRAW_W - 2 * GLASS + 10 * sinf(k * (float)M_PI), 36 - 2 * GLASS, LV_RADIUS_CIRCLE, C_DRINK, 255);
			/* bubbles in it */
			box(l, CX + 3, y + 9, 6, 6, LV_RADIUS_CIRCLE, C_LIGHT, 255);
			box(l, CX - 3, y + 20, 4, 4, LV_RADIUS_CIRCLE, C_LIGHT, 255);
		}
		/* the light on the glass */
		box(l, CX - 6, top + 10, 3, H - top, 2, 0xFFFFFF, 150);
	}
	if (mouth < 0.05f) return;
	float m = ease(mouth);
	if (state == SIP_FULL) {
		/* content: a smile, the lower half of a ring */
		lv_draw_arc_dsc_t d;
		lv_draw_arc_dsc_init(&d);
		lv_area_t o;
		lv_obj_get_coords(obj, &o);
		d.center.x = o.x1 + CX;
		d.center.y = o.y1 + MOUTH_Y - 12;
		d.radius = 26;
		d.width = 8;
		d.rounded = 1;
		d.color = lv_color_hex(C_SKIN);
		d.start_angle = 90 - (int)(58 * m);
		d.end_angle = 90 + (int)(58 * m);
		lv_draw_arc(l, &d);
		return;
	}
	/* lips around the straw, pursed as it drinks; without it an "o" */
	bool open = state == SIP_UNPLUGGED;
	float w = (open ? 30 : 46 - 7 * suck) * m, h = (open ? 34 : 24 + 5 * suck) * m;
	box(l, CX, MOUTH_Y - h / 2, w, h, LV_RADIUS_CIRCLE, C_SKIN, 255);
	if (open) box(l, CX, MOUTH_Y - h / 2 + 7 * m, w - 14 * m, h - 14 * m, LV_RADIUS_CIRCLE, 0, 255);
}

static void show(bool on)
{
	shown = on;
	for (int i = 0; i < 3; i++) {
		lv_obj_t *o = i < 2 ? blush[i] : obj;
		if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
	}
	lv_timer_set_period(timer, on ? 25 : 250);
}

static void tick(lv_timer_t *tm)
{
	(void)tm;
	int64_t now = esp_timer_get_time();
	float dt = LV_CLAMP(0, (now - last_us) / 1e6f, 0.1f);
	last_us = now;
	sip_t w = want();
	if (!shown) {
		if (w != SIP_DRINK) return;
		in = mouth = level = suck = 0;
		show(true);
	}
	/* the end of the charging is only told to someone who drinks; a goodbye goes on by itself */
	if (w != state && !(w == SIP_FULL && state != SIP_DRINK) && !(w == SIP_UNPLUGGED && state != SIP_DRINK && state != SIP_FULL)) {
		state = w;
		t = 0;
		if (w == SIP_DRINK) t = SIP_S + REST_S - 0.9f; /* the straw comes first, then the first gulp */
	}
	t += dt;
	float look = 0; /* the eyes at the straw */
	bool done = false;
	switch (state) {
	case SIP_DRINK:
		if (t >= SIP_S + REST_S) t = 0;
		glide(&in, 1, 0.6f, dt);
		glide(&mouth, 1, 0.35f, dt);
		look = t < SIP_S ? 1 : in < 1 ? 0.8f : 0;
		glide(&level, t < SIP_S ? 1 : 0.55f, 0.9f, dt);
		glide(&suck, t < SIP_S - 0.2f && in >= 1 ? 0.6f + 0.4f * sinf(t * 2 * (float)M_PI * GULPS / (SIP_S - 0.5f)) : 0, 0.15f, dt);
		break;
	case SIP_FULL:
		glide(&in, 0, 0.7f, dt);
		glide(&suck, 0, 0.2f, dt);
		glide(&mouth, t < 2.2f ? 1 : 0, 0.3f, dt);
		done = t > 2.6f;
		break;
	case SIP_UNPLUGGED:
		glide(&in, 0, 0.3f, dt);
		glide(&suck, 0, 0.1f, dt);
		glide(&mouth, t < 1.1f ? 1 : 0, 0.25f, dt);
		look = t < 1.0f ? 0.7f : 0;
		done = t > 1.4f;
		break;
	default:
		glide(&in, 0, 0.25f, dt);
		glide(&mouth, 0, 0.2f, dt);
		done = in <= 0 && mouth <= 0;
	}
	eyes_sip(look, state == SIP_DRINK || state == SIP_FULL ? clamp01(in * 2) : 0);
	int o = (int)(210 * mouth * clamp01(in * 2 + (state == SIP_FULL)) * (state == SIP_FULL ? 1 : 0.55f + 0.45f * suck)) & ~7;
	if (state == SIP_UNPLUGGED) o = 0;
	for (int i = 0; i < 2; i++)
		if (lv_obj_get_style_bg_opa(blush[i], 0) != o) lv_obj_set_style_bg_opa(blush[i], o, 0);
	/* at rest nothing moves: nothing to redraw */
	static float drawn[5];
	float cur[5] = {in, mouth, level, suck, state == SIP_DRINK && t < SIP_S ? t : -(float)state};
	bool same = true;
	for (int i = 0; i < 5; i++) {
		same &= cur[i] == drawn[i];
		drawn[i] = cur[i];
	}
	if (!same) lv_obj_invalidate(obj);
	if (done) {
		state = SIP_NO;
		eyes_sip(0, 0);
		show(false);
	}
}

void sip_init(lv_obj_t *parent, sip_t (*w)(void))
{
	want = w;
	for (int i = 0; i < 3; i++) {
		lv_obj_t *o = lv_obj_create(parent);
		lv_obj_remove_style_all(o);
		lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
		if (i < 2) {
			blush[i] = o;
			lv_obj_set_size(o, 56, 22);
			lv_obj_align(o, LV_ALIGN_TOP_MID, i ? 122 : -122, 326);
			lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
			lv_obj_set_style_bg_color(o, lv_color_hex(C_BLUSH), 0);
		} else {
			obj = o;
			lv_obj_set_size(o, W, H);
			lv_obj_align(o, LV_ALIGN_TOP_MID, 0, TOP_Y);
			lv_obj_add_event_cb(o, draw_cb, LV_EVENT_DRAW_MAIN, NULL);
		}
	}
	timer = lv_timer_create(tick, 250, NULL);
}
