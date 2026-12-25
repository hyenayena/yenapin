#include <math.h>
#include "esp_timer.h"
#include "sip.h"
#include "esp_log.h"
#include "eyes.h"

/* A cup peeks out at the bottom edge, where the USB port is, a straw goes from it to the mouth. All of it is drawn in
 * one object under the eyes, so a frame redraws no more than that. */
#define CX 72            /* the middle of the object */
#define W (2 * CX)
#define TOP_Y 298        /* the object's top on the screen */
#define H (LV_VER_RES - TOP_Y)
#define MOUTH_Y 36       /* the mouth's middle, in the object */
#define STRAW_W 22
#define GLASS 3          /* the straw's wall */
#define CUP_Y 92         /* the cup's rim */
#define CUP_HALF 60      /* its half width there */
#define CUP_TAPER 0.17f  /* narrower by this much each pixel down, each side */

#define C_SKIN 0xF8FCF8  /* the eyes' white */
#define C_WALL 0xD5E4EE
#define C_INSIDE 0x1B242C
/* iced matcha: the drink, darker down in the cup, its foam */
#define C_DRINK 0x9CC65A
#define C_DEEP 0x7FAE45
#define C_LIGHT 0xD9E8B0
#define C_ICE 0xC3DD98

#define SIP_S 2.5f       /* a drink, three gulps */
#define REST_S 1.9f      /* then a look around */
#define GULPS 3

static lv_obj_t *obj;
static lv_timer_t *timer;
static sip_t (*want)(void);
static bool shown;
static sip_t state; /* what it is doing; SIP_NO: on its way out of sight, then nothing */
static float t;     /* seconds in the state */
static float in;    /* the straw: 0 below the edge .. 1 in the mouth */
static float mouth; /* 0 none .. 1 whole */
static float level; /* the drink in the straw: 0 .. 1 */
static float suck;  /* how hard it drinks now, 0..1 */
static float cup = 0.6f; /* the drink in the cup, 0..1 */
static float wob;   /* its surface's swing */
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

static void line(lv_layer_t *l, float x1, float y1, float x2, float y2, int w, uint32_t color, int opa)
{
	lv_draw_line_dsc_t d;
	lv_draw_line_dsc_init(&d);
	lv_area_t o;
	lv_obj_get_coords(obj, &o);
	d.color = lv_color_hex(color);
	d.width = w;
	d.opa = opa;
	d.round_start = d.round_end = 1;
	d.p1.x = o.x1 + x1;
	d.p1.y = o.y1 + y1;
	d.p2.x = o.x1 + x2;
	d.p2.y = o.y1 + y2;
	lv_draw_line(l, &d);
}

/* The cup's half width y pixels under its rim. */
static float cup_half(float y) { return CUP_HALF - 4 - CUP_TAPER * y; }

/* Two bows side by side, w thick, their middle at (CX, y). */
static void bows(lv_layer_t *l, float r, float y, int w, uint32_t color)
{
	if (r < 4) return;
	lv_draw_arc_dsc_t d;
	lv_draw_arc_dsc_init(&d);
	lv_area_t o;
	lv_obj_get_coords(obj, &o);
	d.radius = (uint16_t)lroundf(r + w / 2.0f);
	d.width = w;
	d.rounded = 1;
	d.color = lv_color_hex(color);
	d.start_angle = 0;
	d.end_angle = 180;
	d.center.y = o.y1 + (int)lroundf(y);
	for (int i = -1; i <= 1; i += 2) {
		d.center.x = o.x1 + CX + i * (int)lroundf(r);
		lv_draw_arc(l, &d);
	}
}

static void draw_cb(lv_event_t *e)
{
	lv_layer_t *l = lv_event_get_layer(e);
	float off = (1 - ease(in)) * (H - MOUTH_Y + 8); /* how far below its place it all is */
	float top = MOUTH_Y + 2 + off, rim = CUP_Y + off;
	const float len = CUP_Y - MOUTH_Y + 3; /* a gulp's way: from the drink to the mouth */
	float k;
	if (top < H) {
		/* the drink in the cup, row by row (the cup narrows), its surface swinging */
		float surf = rim + 16 + (1 - cup) * 34;
		for (float y = surf; y < H; y += 2) box(l, CX, y, 2 * cup_half(y - rim), 2, 0, C_DEEP, 255);
		float s = 1.5f * sinf(wob);
		/* ice, bobbing at the surface */
		static const float ICE[][3] = {{-32, 0, 20}, {31, 1.6f, 22}};
		for (int i = 0; i < 2; i++) {
			float iy = surf - 7 + 2 * sinf(wob * 0.6f + ICE[i][1]), a = ICE[i][2];
			box(l, CX + ICE[i][0], iy, a, a, 5, C_ICE, 255);
			box(l, CX + ICE[i][0] - a / 4, iy + 4, 4, a / 2, 2, 0xFFFFFF, 130);
		}
		/* the foam: a thick light layer with little domes */
		box(l, CX, surf - 3 + s, 2 * cup_half(surf - rim) - 2, 9, 4, C_LIGHT, 255);
		static const float DOME[][2] = {{-46, 9}, {-17, 11}, {17, 9}, {45, 10}};
		for (int i = 0; i < 4; i++) box(l, CX + DOME[i][0] * 0.95f, surf - 6 + s, DOME[i][1], DOME[i][1], LV_RADIUS_CIRCLE, C_LIGHT, 255);
		/* the straw: into the drink */
		float foot = H + 12;
		box(l, CX, top, STRAW_W, foot - top, 6, C_WALL, 255);
		for (int i = 0; i < GULPS; i++)
			if (gulp(i, &k)) box(l, CX, rim + 8 - k * len, STRAW_W + 9 * sinf(k * (float)M_PI), 28, LV_RADIUS_CIRCLE, C_WALL, 255);
		box(l, CX, top + GLASS, STRAW_W - 2 * GLASS, foot - top, 4, C_INSIDE, 255);
		float drink = top + GLASS + (1 - level) * (surf - top);
		box(l, CX, drink, STRAW_W - 2 * GLASS, foot - drink, 4, C_DRINK, 255);
		for (int i = 0; i < GULPS; i++) {
			if (!gulp(i, &k)) continue;
			float y = rim + 8 - k * len;
			box(l, CX, y + GLASS, STRAW_W - 2 * GLASS + 9 * sinf(k * (float)M_PI), 28 - 2 * GLASS, LV_RADIUS_CIRCLE, C_DRINK, 255);
			/* foam in it */
			box(l, CX + 3, y + 7, 5, 5, LV_RADIUS_CIRCLE, C_LIGHT, 255);
			box(l, CX - 3, y + 16, 4, 4, LV_RADIUS_CIRCLE, C_LIGHT, 255);
		}
		box(l, CX - 5, top + 9, 3, foot - top, 2, 0xFFFFFF, 140); /* the light on the straw */
		/* the cup itself: its sides, a light on it, the rim round everything */
		float low = H + 4 - rim;
		line(l, CX - cup_half(0), rim + 6, CX - cup_half(low), rim + low, 4, C_WALL, 255);
		line(l, CX + cup_half(0), rim + 6, CX + cup_half(low), rim + low, 4, C_WALL, 255);
		line(l, CX - cup_half(16) + 11, rim + 20, CX - cup_half(low) + 11, rim + low, 5, 0xFFFFFF, 90);
		float side = CUP_HALF - STRAW_W / 2;
		box(l, CX - CUP_HALF + side / 2, rim, side, 10, 5, C_SKIN, 255);
		box(l, CX + CUP_HALF - side / 2, rim, side, 10, 5, C_SKIN, 255);
	}
	if (mouth < 0.05f) return;
	float m = ease(mouth);
	if (state == SIP_UNPLUGGED) {
		/* surprised: an "o" */
		float w = 30 * m, h = 34 * m;
		box(l, CX, MOUTH_Y - h / 2, w, h, LV_RADIUS_CIRCLE, C_SKIN, 255);
		box(l, CX, MOUTH_Y - h / 2 + 7 * m, w - 14 * m, h - 14 * m, LV_RADIUS_CIRCLE, 0, 255);
		return;
	}
	/* a cat's mouth, :3 : two little bows side by side, narrower as it sucks, wider when it is content; a dark edge
	 * sets it off from the straw */
	float r = (state == SIP_FULL ? 17 : 15 - 2.5f * suck) * m, y = MOUTH_Y - 8 - 2 * suck;
	bows(l, r, y, 13, 0);
	bows(l, r, y, 7, C_SKIN);
}

static void show(bool on)
{
	shown = on;
	if (on) lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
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
		/* kept in the pin's log: with the cable out there is no other way to see when it did what */
		static const char *const SAYS[] = {"out of sight", "drinks", "full", "unplugged"};
		ESP_LOGI("matcha", "%s", SAYS[w]);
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
	/* the drink swings while it drinks; at rest it calms down */
	wob += dt * (state == SIP_DRINK ? 2.5f + 4 * suck : 2);
	if (wob > 200 * (float)M_PI) wob -= 200 * (float)M_PI;
	lv_obj_invalidate(obj);
	if (done) {
		state = SIP_NO;
		eyes_sip(0, 0);
		show(false);
	}
}

void sip_init(lv_obj_t *parent, sip_t (*w)(void))
{
	want = w;
	obj = lv_obj_create(parent);
	lv_obj_remove_style_all(obj);
	lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
	lv_obj_set_size(obj, W, H);
	lv_obj_align(obj, LV_ALIGN_TOP_MID, 0, TOP_Y);
	lv_obj_add_event_cb(obj, draw_cb, LV_EVENT_DRAW_MAIN, NULL);
	timer = lv_timer_create(tick, 250, NULL);
}

bool sip_drinking(void) { return shown && state == SIP_DRINK; }

void sip_cup(int pct) { cup = clamp01(0.15f + pct * 0.0085f); }
