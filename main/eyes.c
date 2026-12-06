#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "eyes.h"

/* Two eyes drawn from a handful of numbers (an emotion: key poses over a loop). Every number follows its target
 * through a critically damped spring, so a new emotion, a new layout or a glance never jumps: the shapes glide and
 * settle without overshoot. Blinks, small glances and breathing are added on top, at irregular times. */

static const char *TAG = "eyes";

enum {
	P_OPEN, P_W, P_H, P_R, P_TILT, P_TOP, P_BOTTOM, P_GX, P_GY, P_SHINE, P_GAP, P_PUPIL,
	P_Y, P_X, P_ASYM, P_WINK, P_HEART, P_STAR, P_KO, P_TEAR, P_SHAKE,
	P_CR, P_CG, P_CB, P_COUNT
};

typedef struct {
	float t;
	bool smooth;
	float v[P_COUNT];
} key_t;

#define MAX_KEYS 12
#define MAX_ANIMS 3

/* One animation: key poses over a loop. */
typedef struct {
	int n;
	float loop;
	key_t keys[MAX_KEYS];
} anim_t;

/* An emotion plays its animations in a random order, one loop at a time: the first from "loop"/"keys", the others
 * from "more" (older firmware reads only the first). */
typedef struct {
	char name[EYES_NAME + 1];
	bool builtin;
	int na;
	float blink_min, blink_max;
	float wander;
	float bounce; /* 0: settle softly, 1: spring past and back like a cartoon */
	anim_t anims[MAX_ANIMS];
} emotion_t;

/* Ranges and defaults match the pin module's POSE (src/emotions.ts). */
static const float NEUTRAL[P_COUNT] = {1, 92, 104, 0.9f, 0, 0, 0, 0, 0, 0.8f, 150, 0.5f, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1};
static const float LO[P_COUNT] = {0, 24, 16, 0, -45, 0, 0, -1, -1, 0, 60, 0, -80, -80, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0};
static const float HI[P_COUNT] = {1, 170, 190, 1, 45, 0.95f, 0.95f, 1, 1, 1, 260, 0.9f, 80, 80, 1, 1, 1, 1, 1, 1, 12, 1, 1, 1};
static const char *const FIELD[P_COUNT] = {"open", "w", "h", "r", "tilt", "top", "bottom", "gx", "gy", "shine", "gap", "pupil",
					   "y", "x", "asym", "wink", "heart", "star", "ko", "tear", "shake", NULL, NULL, NULL};

#define C_HEART 0xFF3D6E
#define C_TEAR 0x6EC6FF
#define C_STAR 0xFFC93C

/* A look moves the pupils inside the eyes and the eyes a little (at scale 1, for gx/gy = 1). */
#define GAZE_X 12.0f
#define GAZE_Y 8.0f

extern const uint8_t calm_json_start[] asm("_binary_calm_json_start");
extern const uint8_t calm_json_end[] asm("_binary_calm_json_end");
extern const uint8_t angry_json_start[] asm("_binary_angry_json_start");
extern const uint8_t angry_json_end[] asm("_binary_angry_json_end");
extern const uint8_t sad_json_start[] asm("_binary_sad_json_start");
extern const uint8_t sad_json_end[] asm("_binary_sad_json_end");
extern const uint8_t sleepy_json_start[] asm("_binary_sleepy_json_start");
extern const uint8_t sleepy_json_end[] asm("_binary_sleepy_json_end");

static emotion_t *list;
static int count;
static int cur = -1;
static float etime; /* seconds into the playing animation */
static int anim;    /* which one */

typedef struct {
	float x, v;
} spring_t;

static spring_t sp[P_COUNT];
static spring_t lay_y, lay_s; /* centre y and scale of the pair */
static float lay_ty = 104, lay_ts = 1;
static float gaze_jx, gaze_jy; /* the small wandering glance */
static float look_x, look_y;
static int64_t look_until, next_glance, next_blink;
static float blink_t = -1; /* seconds into a blink, or < 0 */
static bool blink_twice;
static float breath, breath_t;
static bool paused;
static int64_t last_us;

static lv_obj_t *obj;
static lv_area_t drawn; /* what the last frame covered */
static bool has_drawn;

/* ---------- emotions ---------- */

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

static float rnd(float lo, float hi) { return lo + (hi - lo) * (float)(esp_random() % 10000) / 10000.0f; }

static bool parse_color(const char *s, float *rgb)
{
	if (!s || s[0] != '#' || strlen(s) != 7) return false;
	char *end;
	unsigned long v = strtoul(s + 1, &end, 16);
	if (*end) return false;
	rgb[0] = ((v >> 16) & 0xFF) / 255.0f;
	rgb[1] = ((v >> 8) & 0xFF) / 255.0f;
	rgb[2] = (v & 0xFF) / 255.0f;
	return true;
}

static float num(const cJSON *j, const char *k, float def)
{
	const cJSON *v = cJSON_GetObjectItemCaseSensitive(j, k);
	return cJSON_IsNumber(v) && isfinite(v->valuedouble) ? (float)v->valuedouble : def;
}

static bool valid_name(const char *s)
{
	size_t n = strlen(s);
	if (n == 0 || n > EYES_NAME || s[0] < 'a' || s[0] > 'z') return false;
	for (size_t i = 0; i < n; i++) {
		char c = s[i];
		if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
	}
	return true;
}

static bool parse_anim(const cJSON *j, const float *rgb, anim_t *a)
{
	const cJSON *keys = cJSON_GetObjectItemCaseSensitive(j, "keys");
	if (!cJSON_IsArray(keys)) return false;
	a->n = 0;
	a->loop = clampf(num(j, "loop", 4), 0.2f, 60);
	const cJSON *k;
	float last_t = -1;
	cJSON_ArrayForEach(k, keys)
	{
		if (a->n >= MAX_KEYS) break;
		key_t *key = &a->keys[a->n];
		key->t = clampf(num(k, "t", 0), 0, a->loop);
		if (key->t < last_t) return false;
		last_t = key->t;
		const cJSON *ease = cJSON_GetObjectItemCaseSensitive(k, "ease");
		key->smooth = !(cJSON_IsString(ease) && strcmp(ease->valuestring, "linear") == 0);
		for (int p = 0; p < P_CR; p++) key->v[p] = clampf(num(k, FIELD[p], NEUTRAL[p]), LO[p], HI[p]);
		key->v[P_CR] = rgb[0];
		key->v[P_CG] = rgb[1];
		key->v[P_CB] = rgb[2];
		a->n++;
	}
	return a->n > 0;
}

static bool parse(const cJSON *j, emotion_t *e)
{
	const cJSON *name = cJSON_GetObjectItemCaseSensitive(j, "name");
	if (!cJSON_IsString(name) || !valid_name(name->valuestring)) return false;
	memset(e, 0, sizeof(*e));
	strlcpy(e->name, name->valuestring, sizeof(e->name));
	float rgb[3] = {NEUTRAL[P_CR], NEUTRAL[P_CG], NEUTRAL[P_CB]};
	const cJSON *color = cJSON_GetObjectItemCaseSensitive(j, "color");
	if (cJSON_IsString(color)) parse_color(color->valuestring, rgb);
	const cJSON *blink = cJSON_GetObjectItemCaseSensitive(j, "blink");
	e->blink_min = clampf((float)(cJSON_IsNumber(cJSON_GetArrayItem(blink, 0)) ? cJSON_GetArrayItem(blink, 0)->valuedouble : 3), 0, 60);
	e->blink_max = clampf((float)(cJSON_IsNumber(cJSON_GetArrayItem(blink, 1)) ? cJSON_GetArrayItem(blink, 1)->valuedouble : 6), e->blink_min, 60);
	e->wander = clampf(num(j, "wander", 0.3f), 0, 1);
	e->bounce = clampf(num(j, "bounce", 0), 0, 1);
	if (!parse_anim(j, rgb, &e->anims[0])) return false;
	e->na = 1;
	const cJSON *more = cJSON_GetObjectItemCaseSensitive(j, "more");
	const cJSON *m;
	cJSON_ArrayForEach(m, more)
	{
		if (e->na >= MAX_ANIMS) break;
		if (parse_anim(m, rgb, &e->anims[e->na])) e->na++;
	}
	return true;
}

static int find(const char *name)
{
	for (int i = 0; i < count; i++)
		if (strcmp(list[i].name, name) == 0) return i;
	return -1;
}

bool eyes_define(const cJSON *json)
{
	static emotion_t e; /* too big for a task's stack; only the LVGL side calls this */
	if (!list || !parse(json, &e)) return false;
	int i = find(e.name);
	if (i < 0) {
		if (count >= EYES_MAX) return false;
		i = count++;
	} else {
		e.builtin = list[i].builtin;
	}
	list[i] = e;
	if (i == cur) {
		etime = 0;
		anim = 0;
	}
	return true;
}

void eyes_keep_only(const cJSON *names)
{
	char playing[EYES_NAME + 1] = "";
	if (cur >= 0) strlcpy(playing, list[cur].name, sizeof(playing));
	for (int i = 0; i < count;) {
		bool keep = list[i].builtin;
		const cJSON *n;
		cJSON_ArrayForEach(n, names)
		{
			if (cJSON_IsString(n) && strcmp(n->valuestring, list[i].name) == 0) keep = true;
		}
		if (keep) {
			i++;
			continue;
		}
		memmove(&list[i], &list[i + 1], sizeof(emotion_t) * (count - i - 1));
		count--;
	}
	cur = find(playing);
	if (cur < 0) cur = find("calm");
	if (cur < 0 && count > 0) cur = 0;
}

int eyes_names(const char **out, int max)
{
	int n = 0;
	for (int i = 0; i < count && n < max; i++) out[n++] = list[i].name;
	return n;
}

bool eyes_play(const char *name)
{
	int i = find(name);
	if (i < 0) return false;
	if (i != cur) {
		cur = i;
		etime = 0;
		anim = 0;
		next_blink = esp_timer_get_time() + (int64_t)(rnd(0.4f, 1.2f) * 1e6f);
	}
	return true;
}

const char *eyes_current(void) { return cur >= 0 ? list[cur].name : ""; }

static void load_builtin(const uint8_t *start, const uint8_t *end)
{
	cJSON *j = cJSON_ParseWithLength((const char *)start, end - start);
	if (j && eyes_define(j)) list[count - 1].builtin = true;
	else ESP_LOGE(TAG, "a built-in emotion does not parse");
	cJSON_Delete(j);
}

/* ---------- motion ---------- */

static float smooth(float x) { return x * x * (3 - 2 * x); }

/* The pose an animation asks for at time t of its loop; the last key glides back to the first. */
static void sample(const anim_t *e, float t, float *out)
{
	if (e->n == 1) {
		memcpy(out, e->keys[0].v, sizeof(float) * P_COUNT);
		return;
	}
	t = fmodf(t, e->loop);
	int a = e->n - 1;
	for (int i = 0; i < e->n; i++)
		if (e->keys[i].t <= t) a = i;
	const key_t *ka = &e->keys[a];
	const key_t *kb = &e->keys[(a + 1) % e->n];
	float t0 = ka->t, t1 = kb->t;
	if (a == e->n - 1) t1 += e->loop;
	if (t < t0) t += e->loop;
	float span = t1 - t0;
	float u = span > 0.0001f ? clampf((t - t0) / span, 0, 1) : 1;
	if (kb->smooth) u = smooth(u);
	for (int p = 0; p < P_COUNT; p++) out[p] = ka->v[p] + (kb->v[p] - ka->v[p]) * u;
}

/* A damped spring. zeta 1 settles without overshoot in about 4/omega seconds; below 1 it springs past the target and
 * back (the cartoon "boing"). Small fixed steps keep it stable. */
static void spring(spring_t *s, float target, float omega, float zeta, float dt)
{
	const float step = 0.004f;
	while (dt > 0) {
		float h = dt < step ? dt : step;
		float a = -2 * zeta * omega * s->v - omega * omega * (s->x - target);
		s->v += a * h;
		s->x += s->v * h;
		dt -= h;
	}
}

/* 1 while open, down to 0 halfway through a blink: quick close, softer open. */
static float blink_factor(float dt, int64_t now)
{
	const emotion_t *e = cur >= 0 ? &list[cur] : NULL;
	if (blink_t < 0) {
		if (e && e->blink_max > 0 && now >= next_blink) {
			blink_t = 0;
			blink_twice = rnd(0, 1) < 0.18f;
		}
		return 1;
	}
	blink_t += dt;
	const float close = 0.075f, open = 0.11f;
	float f;
	if (blink_t < close) f = 1 - smooth(blink_t / close);
	else if (blink_t < close + open) f = smooth((blink_t - close) / open);
	else {
		f = 1;
		blink_t = -1;
		if (blink_twice) {
			blink_twice = false;
			next_blink = now + 140000;
		} else if (e) {
			next_blink = now + (int64_t)(rnd(e->blink_min, e->blink_max) * 1e6f);
		}
	}
	return 0.06f + 0.94f * f;
}

/* ---------- drawing ---------- */

typedef struct {
	float cx, cy, s, blink, breath;
	float v[P_COUNT];
} frame_t;

static frame_t fr;

/* One eye's box and centre. side -1 is the left eye. asym makes the right eye bigger and the left smaller (or the
 * other way), wink closes one eye, ko shrinks both into the X drawn over them. */
typedef struct {
	float ex, ey, w, h, full_h, k;
	lv_area_t a;
} eye_t;

static eye_t eye_of(const frame_t *f, int side)
{
	eye_t e;
	float s = f->s;
	e.k = 1 + side * f->v[P_ASYM] * 0.3f;
	float wink = side < 0 ? LV_MAX(0, -f->v[P_WINK]) : LV_MAX(0, f->v[P_WINK]);
	e.w = f->v[P_W] * s * e.k * (1 + f->breath * 0.5f);
	e.full_h = f->v[P_H] * s * e.k * f->v[P_OPEN];
	/* A wink or X eyes close the eye completely by three quarters of the way, so a bouncy spring hovering near 1
	 * does not leave a thin sliver of eye under the ^ or the X. */
	float shut = clampf(1 - wink / 0.75f, 0, 1) * clampf(1 - f->v[P_KO] / 0.75f, 0, 1);
	e.h = e.full_h * f->blink * shut * (1 + f->breath);
	e.ex = f->cx + f->v[P_X] * s + side * f->v[P_GAP] * s * 0.5f + f->v[P_GX] * GAZE_X * s;
	e.ey = f->cy + f->v[P_Y] * s + f->v[P_GY] * GAZE_Y * s;
	e.a.x1 = (int32_t)floorf(e.ex - e.w / 2);
	e.a.x2 = (int32_t)ceilf(e.ex + e.w / 2);
	e.a.y1 = (int32_t)floorf(e.ey - e.h / 2);
	e.a.y2 = (int32_t)ceilf(e.ey + e.h / 2);
	return e;
}

/* Everything a frame can touch: the eyes at full height (a heart is as tall as the eye is wide), plus room below for
 * tears. */
static void bounds(const frame_t *f, lv_area_t *out)
{
	eye_t l = eye_of(f, -1), r = eye_of(f, 1);
	float hh = LV_MAX(LV_MAX(l.full_h, r.full_h), LV_MAX(l.w, r.w) * 1.1f) * 0.5f + 6;
	float below = f->v[P_TEAR] > 0.01f ? hh * 2.4f : hh;
	float sh = f->v[P_SHAKE] * f->s + 2;
	out->x1 = (int32_t)(LV_MIN(l.ex - l.w * 0.6f, r.ex - r.w * 0.6f) - sh);
	out->x2 = (int32_t)(LV_MAX(l.ex + l.w * 0.6f, r.ex + r.w * 0.6f) + sh);
	out->y1 = (int32_t)(LV_MIN(l.ey, r.ey) - hh - sh);
	out->y2 = (int32_t)(LV_MAX(l.ey, r.ey) + below + sh);
}

/* How far the farthest point of the eyes is from the middle of the round screen (corners rounded off). */
static float reach(const frame_t *f)
{
	float far = 0;
	for (int side = -1; side <= 1; side += 2) {
		eye_t e = eye_of(f, side);
		float hw = e.w * (f->v[P_HEART] > 0.01f ? 0.55f : 0.5f);
		float hh = LV_MAX(e.full_h, e.w * f->v[P_HEART]) * 0.5f;
		float rr = f->v[P_R] * LV_MIN(hw, hh) * 0.293f;
		float dx = fabsf(e.ex - LV_HOR_RES / 2) + hw - rr, dy = fabsf(e.ey - LV_VER_RES / 2) + hh - rr;
		far = LV_MAX(far, sqrtf(dx * dx + dy * dy));
	}
	return far;
}

/* Shrinks the pair until it fits inside the round screen, whatever an emotion asks for. */
#define FIT_R (LV_HOR_RES / 2 - 8)
static void fit(frame_t *f)
{
	for (int i = 0; i < 6; i++) {
		float d = reach(f);
		if (d <= FIT_R) return;
		f->s *= clampf(FIT_R / d, 0.7f, 0.999f);
	}
}

static bool intersect(lv_area_t *out, const lv_area_t *a, const lv_area_t *b)
{
	out->x1 = LV_MAX(a->x1, b->x1);
	out->y1 = LV_MAX(a->y1, b->y1);
	out->x2 = LV_MIN(a->x2, b->x2);
	out->y2 = LV_MIN(a->y2, b->y2);
	return out->x1 <= out->x2 && out->y1 <= out->y2;
}

static void triangle(lv_layer_t *layer, lv_color_t c, lv_opa_t opa, float x0, float y0, float x1, float y1, float x2, float y2)
{
	lv_draw_triangle_dsc_t d;
	lv_draw_triangle_dsc_init(&d);
	d.color = c;
	d.opa = opa;
	d.p[0].x = (lv_value_precise_t)x0;
	d.p[0].y = (lv_value_precise_t)y0;
	d.p[1].x = (lv_value_precise_t)x1;
	d.p[1].y = (lv_value_precise_t)y1;
	d.p[2].x = (lv_value_precise_t)x2;
	d.p[2].y = (lv_value_precise_t)y2;
	lv_draw_triangle(layer, &d);
}

static void blob(lv_layer_t *layer, lv_color_t c, lv_opa_t opa, float cx, float cy, float w, float h)
{
	if (w < 1 || h < 1) return;
	lv_area_t a = {(int32_t)(cx - w / 2), (int32_t)(cy - h / 2), (int32_t)(cx + w / 2), (int32_t)(cy + h / 2)};
	lv_draw_rect_dsc_t d;
	lv_draw_rect_dsc_init(&d);
	d.bg_color = c;
	d.bg_opa = opa;
	d.radius = LV_RADIUS_CIRCLE;
	lv_draw_rect(layer, &d, &a);
}

/* A symmetric heart w wide and h tall: two circles on the upper sides of a square turned 45 degrees and its lower
 * half (the upper half lies inside the circles), so the pieces meet without a seam. */
static void heart(lv_layer_t *layer, lv_color_t c, float x, float y, float w, float h)
{
	if (w < 3 || h < 3) return;
	float dx = w / 2.414f, dy = h / 2.207f;
	float y0 = y + 0.1035f * dy;
	blob(layer, c, LV_OPA_COVER, x - dx / 2, y0 - dy / 2, dx * 1.414f, dy * 1.414f);
	blob(layer, c, LV_OPA_COVER, x + dx / 2, y0 - dy / 2, dx * 1.414f, dy * 1.414f);
	triangle(layer, c, LV_OPA_COVER, x - dx, y0, x + dx, y0, x, y0 + dy);
}

static void star(lv_layer_t *layer, lv_color_t c, float x, float y, float size)
{
	if (size < 3) return;
	float ro = size * 0.5f, ri = size * 0.21f;
	for (int i = 0; i < 5; i++) {
		float a0 = (float)M_PI * (-0.5f + 0.4f * i), a1 = a0 + (float)M_PI * 0.2f, a2 = a0 - (float)M_PI * 0.2f;
		triangle(layer, c, LV_OPA_COVER, x + cosf(a0) * ro, y + sinf(a0) * ro, x + cosf(a1) * ri, y + sinf(a1) * ri, x + cosf(a2) * ri, y + sinf(a2) * ri);
	}
	blob(layer, c, LV_OPA_COVER, x, y, ri * 2.1f, ri * 2.1f);
}

static void stroke(lv_layer_t *layer, lv_color_t c, float w, float x0, float y0, float x1, float y1)
{
	lv_draw_line_dsc_t d;
	lv_draw_line_dsc_init(&d);
	d.color = c;
	d.width = (int32_t)LV_MAX(1, w);
	d.round_start = 1;
	d.round_end = 1;
	d.p1.x = (lv_value_precise_t)x0;
	d.p1.y = (lv_value_precise_t)y0;
	d.p2.x = (lv_value_precise_t)x1;
	d.p2.y = (lv_value_precise_t)y1;
	lv_draw_line(layer, &d);
}

static void draw_eye(lv_layer_t *layer, const frame_t *f, int side)
{
	eye_t e = eye_of(f, side);
	float w = e.w, h = e.h, ex = e.ex, ey = e.ey;
	lv_area_t a = e.a;
	lv_color_t c = lv_color_make((uint8_t)(f->v[P_CR] * 255), (uint8_t)(f->v[P_CG] * 255), (uint8_t)(f->v[P_CB] * 255));

	/* A tear runs outside the eye, so it comes first and the eye stays over it. */
	float tear = f->v[P_TEAR];
	if (tear > 0.02f && tear < 0.98f) {
		/* A drop from the outer corner that grows, runs down the cheek and fades. */
		float d = w * 0.2f * (0.5f + 0.5f * LV_MIN(1, tear * 4));
		float tx = ex + side * w * 0.3f, ty = ey + e.full_h * 0.3f + tear * e.full_h * 1.1f;
		lv_opa_t o = (lv_opa_t)(255 * (tear > 0.75f ? (1 - tear) / 0.25f : 1));
		blob(layer, lv_color_hex(C_TEAR), o, tx, ty, d, d);
		triangle(layer, lv_color_hex(C_TEAR), o, tx - d * 0.46f, ty - d * 0.12f, tx + d * 0.46f, ty - d * 0.12f, tx, ty - d * 1.05f);
	}

	/* Knocked out: an X where the eye was. */
	float ko = f->v[P_KO];
	if (ko > 0.02f) {
		float l = f->v[P_W] * f->s * e.k * 0.36f * ko;
		float t = LV_MAX(3, f->v[P_W] * f->s * 0.13f) * ko;
		stroke(layer, c, t, ex - l, ey - l, ex + l, ey + l);
		stroke(layer, c, t, ex - l, ey + l, ex + l, ey - l);
	}
	/* A wink closes the eye into a cartoon ^. */
	float wink = side < 0 ? LV_MAX(0, -f->v[P_WINK]) : LV_MAX(0, f->v[P_WINK]);
	if (wink > 0.4f) {
		float cw = f->v[P_W] * f->s * e.k * 0.42f, ch = cw * 0.45f;
		float t = LV_MAX(3, f->v[P_W] * f->s * 0.12f);
		lv_color_t wc = lv_color_mix(c, lv_color_black(), (uint8_t)(clampf((wink - 0.4f) / 0.4f, 0, 1) * 255));
		stroke(layer, wc, t, ex - cw, ey + ch * 0.5f, ex, ey - ch * 0.5f);
		stroke(layer, wc, t, ex, ey - ch * 0.5f, ex + cw, ey + ch * 0.5f);
	}
	/* In love the whole eye turns into a heart: the eye shrinks away inside it as the heart grows. */
	float hv = f->v[P_HEART];
	if (hv > 0.01f) {
		/* As wide as the eye, as tall as that; a blink squashes it like the eye. */
		float hw = w * 1.1f * hv, hh = hw * 0.92f * (e.full_h > 1 ? h / e.full_h : 0);
		heart(layer, lv_color_hex(C_HEART), ex, ey, hw, hh);
		float sh = f->v[P_SHINE];
		if (sh > 0.02f && hw > 20) {
			float d = hw * 0.16f;
			blob(layer, c, (lv_opa_t)(clampf(sh * 1.6f, 0, 1) * 220 * hv), ex - hw * 0.24f, ey - hh * 0.22f, d, d * 0.8f);
		}
		w *= 1 - hv;
		h *= 1 - hv;
		a.x1 = (int32_t)floorf(ex - w / 2);
		a.x2 = (int32_t)ceilf(ex + w / 2);
		a.y1 = (int32_t)floorf(ey - h / 2);
		a.y2 = (int32_t)ceilf(ey + h / 2);
	}
	if (h < 3 || w < 3) return; /* thinner than this it is only a line, not an eye */

	lv_draw_rect_dsc_t r;
	lv_draw_rect_dsc_init(&r);
	r.bg_color = c;
	r.bg_opa = LV_OPA_COVER;
	r.radius = (int32_t)(f->v[P_R] * LV_MIN(w, h) / 2);
	lv_draw_rect(layer, &r, &a);

	/* Pupil and lids are drawn over the eye and clipped to it, so they never touch what is around the eyes. */
	lv_area_t clip_old = layer->_clip_area;
	if (!intersect(&layer->_clip_area, &clip_old, &a)) {
		layer->_clip_area = clip_old;
		return;
	}

	/* The pupil looks around inside the eye (kept within an ellipse so it stays in the white) and keeps its size
	 * through a blink. It turns into a heart or a star by shrinking the disc as the shape grows. */
	float pd = f->v[P_PUPIL] * w;
	if (pd > 2) {
		float gx = f->v[P_GX], gy = f->v[P_GY];
		float len = sqrtf(gx * gx + gy * gy);
		if (len > 1) {
			gx /= len;
			gy /= len;
		}
		float px = ex + gx * LV_MAX(0, w - pd) * 0.42f;
		float py = ey + gy * LV_MAX(0, e.full_h - pd) * 0.42f;
		float sv = f->v[P_STAR];
		float round = pd * clampf(1 - sv, 0, 1);
		blob(layer, lv_color_black(), LV_OPA_COVER, px, py, round, round);
		star(layer, lv_color_hex(C_STAR), px, py, pd * 1.35f * sv);
		/* The light spot: on the round pupil and the heart, not on a star (it would cut its points). */
		float shine = f->v[P_SHINE] * clampf(1 - sv * 1.5f, 0, 1);
		if (shine > 0.02f && pd > 8) {
			float d = pd * 0.34f;
			blob(layer, c, (lv_opa_t)(clampf(shine * 1.6f, 0, 1) * 255), px + pd * 0.18f, py - pd * 0.2f, d, d);
		}
	}

	/* Upper lid: a black cut along a line through the top, tilted so the inner corner drops (angry) or the outer
	 * corner drops (sad). The inner corner of the left eye (side -1) is its right edge. */
	float top = a.y1 + f->v[P_TOP] * h;
	float slope = tanf(f->v[P_TILT] * (float)M_PI / 180.0f) * -side;
	float x0 = a.x1 - 3, x1 = a.x2 + 3;
	float yl = top + slope * (x0 - ex), yr = top + slope * (x1 - ex);
	if (yl > a.y1 || yr > a.y1) {
		/* A plain block down to the higher end of the line, then one wedge: two triangles would leave a light seam
		 * along their shared edge. */
		float sky = a.y1 - 6;
		float flat = floorf(LV_MIN(yl, yr));
		if (flat > sky) {
			lv_area_t ba = {(int32_t)x0, (int32_t)sky, (int32_t)x1, (int32_t)flat};
			lv_draw_rect_dsc_t b;
			lv_draw_rect_dsc_init(&b);
			b.bg_color = lv_color_black();
			b.bg_opa = LV_OPA_COVER;
			lv_draw_rect(layer, &b, &ba);
		} else {
			flat = sky;
		}
		if (yl > yr) triangle(layer, lv_color_black(), LV_OPA_COVER, x0, flat, x1, flat, x0, yl);
		else triangle(layer, lv_color_black(), LV_OPA_COVER, x0, flat, x1, flat, x1, yr);
	}

	/* Lower lid: a black round shape rising from below; high, it leaves a happy arc (^ ^). */
	float bottom = f->v[P_BOTTOM];
	if (bottom > 0.01f) {
		float lw = w * 1.5f;
		float lh = h * 1.2f;
		float y1 = a.y2 - bottom * h;
		blob(layer, lv_color_black(), LV_OPA_COVER, ex, y1 + lh / 2, lw, lh);
	}
	layer->_clip_area = clip_old;
}

static void draw_cb(lv_event_t *e)
{
	if (cur < 0) return;
	lv_layer_t *layer = lv_event_get_layer(e);
	draw_eye(layer, &fr, -1);
	draw_eye(layer, &fr, 1);
}

/* ---------- the frame clock ---------- */

static void tick(lv_timer_t *t)
{
	(void)t;
	int64_t now = esp_timer_get_time();
	float dt = clampf((now - last_us) / 1e6f, 0.001f, 0.1f);
	last_us = now;
	if (paused || cur < 0) return;
	const emotion_t *em = &list[cur];
	if (anim >= em->na) anim = 0;
	etime += dt;
	if (etime >= em->anims[anim].loop) {
		/* One loop done: the next animation, another one when there is a choice. */
		etime = fmodf(etime, em->anims[anim].loop);
		if (em->na > 1) anim = (anim + 1 + (int)(esp_random() % (em->na - 1))) % em->na;
		if (etime >= em->anims[anim].loop) etime = 0;
	}

	float target[P_COUNT];
	sample(&em->anims[anim], etime, target);

	/* Small glances: somewhere near the middle at irregular times, quick like real eyes. */
	if (now >= next_glance) {
		float a = em->wander;
		gaze_jx = rnd(-0.5f, 0.5f) * a;
		gaze_jy = rnd(-0.35f, 0.35f) * a;
		if (rnd(0, 1) < 0.35f) gaze_jx = gaze_jy = 0;
		next_glance = now + (int64_t)(rnd(1.2f, 4.0f) * 1e6f);
	}
	float tgx = target[P_GX] + gaze_jx, tgy = target[P_GY] + gaze_jy;
	if (now < look_until) {
		tgx = look_x;
		tgy = look_y;
	}

	/* Shapes spring with the emotion's bounce; the look darts; colours drift; a tear and the shake follow their keys
	 * directly (a tear restarts from nothing each time). */
	float zeta = 1 - 0.75f * em->bounce;
	for (int p = 0; p < P_COUNT; p++) {
		float omega = 8, z = zeta;
		float goal = target[p];
		if (p >= P_CR) {
			omega = 4.5f;
			z = 1;
		} else if (p == P_GX || p == P_GY) {
			goal = p == P_GX ? tgx : tgy;
			omega = 20;
			z = LV_MAX(0.6f, zeta);
		} else if (p == P_TEAR || p == P_SHAKE) {
			sp[p].x = goal;
			sp[p].v = 0;
			continue;
		} else if (em->bounce > 0) {
			omega = 11;
		}
		spring(&sp[p], goal, omega, z, dt);
	}
	spring(&lay_y, lay_ty, 9, 1, dt);
	spring(&lay_s, lay_ts, 9, 1, dt);
	breath_t += dt;
	breath = sinf(breath_t * 2 * (float)M_PI / 4.2f) * 0.012f;

	frame_t next;
	float shake = clampf(sp[P_SHAKE].x, 0, HI[P_SHAKE]) * lay_s.x;
	next.cx = LV_HOR_RES / 2 + (shake > 0.1f ? rnd(-shake, shake) : 0);
	next.cy = lay_y.x + (shake > 0.1f ? rnd(-shake, shake) * 0.6f : 0);
	next.s = lay_s.x;
	next.blink = blink_factor(dt, now);
	next.breath = breath;
	for (int p = 0; p < P_COUNT; p++) next.v[p] = clampf(sp[p].x, LO[p], HI[p]);
	fit(&next);

	lv_area_t now_box;
	bounds(&next, &now_box);
	fr = next;
	if (has_drawn) lv_obj_invalidate_area(obj, &drawn);
	lv_obj_invalidate_area(obj, &now_box);
	drawn = now_box;
	has_drawn = true;
}

void eyes_layout(eyes_layout_t layout)
{
	switch (layout) {
	case EYES_TOP:
		lay_ty = 90;
		lay_ts = 0.78f;
		break;
	case EYES_MINI:
		lay_ty = 24;
		lay_ts = 0.3f;
		break;
	case EYES_FULL:
		lay_ty = 225;
		lay_ts = 1.5f;
		break;
	case EYES_CENTER:
		lay_ty = 200;
		lay_ts = 1.25f;
		break;
	}
}

void eyes_look(int x, int y)
{
	float dx = (x - LV_HOR_RES / 2) / (float)(LV_HOR_RES / 2);
	float dy = (y - lay_y.x) / (float)(LV_VER_RES / 2);
	look_x = clampf(dx * 1.1f, -1, 1);
	look_y = clampf(dy * 1.1f, -1, 1);
	look_until = esp_timer_get_time() + 1400000;
}

void eyes_pause(bool p)
{
	paused = p;
	last_us = esp_timer_get_time();
}

void eyes_init(void)
{
	list = heap_caps_calloc(EYES_MAX, sizeof(emotion_t), MALLOC_CAP_SPIRAM);
	if (!list) return;
	load_builtin(calm_json_start, calm_json_end);
	load_builtin(angry_json_start, angry_json_end);
	load_builtin(sad_json_start, sad_json_end);
	load_builtin(sleepy_json_start, sleepy_json_end);
	cur = find("calm");
	if (cur >= 0) {
		float start[P_COUNT];
		sample(&list[cur].anims[0], 0, start);
		for (int p = 0; p < P_COUNT; p++) sp[p].x = start[p];
	}
	lay_y.x = lay_ty;
	lay_s.x = lay_ts;
	int64_t now = esp_timer_get_time();
	last_us = now;
	next_blink = now + 1500000;
	next_glance = now + 2000000;

	obj = lv_obj_create(lv_layer_sys());
	lv_obj_remove_style_all(obj);
	lv_obj_set_size(obj, LV_HOR_RES, LV_VER_RES);
	lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_event_cb(obj, draw_cb, LV_EVENT_DRAW_MAIN, NULL);
	lv_timer_create(tick, 33, NULL);
}
