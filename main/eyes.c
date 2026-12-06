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

enum { P_OPEN, P_W, P_H, P_R, P_TILT, P_TOP, P_BOTTOM, P_GX, P_GY, P_SHINE, P_GAP, P_PUPIL, P_CR, P_CG, P_CB, P_COUNT };

typedef struct {
	float t;
	bool smooth;
	float v[P_COUNT];
} key_t;

#define MAX_KEYS 12

typedef struct {
	char name[EYES_NAME + 1];
	bool builtin;
	int n;
	float loop;
	float blink_min, blink_max;
	float wander;
	key_t keys[MAX_KEYS];
} emotion_t;

static const float NEUTRAL[P_COUNT] = {1, 92, 104, 0.9f, 0, 0, 0, 0, 0, 0.8f, 150, 0.5f, 1, 1, 1};
static const float LO[P_COUNT] = {0, 24, 24, 0, -40, 0, 0, -1, -1, 0, 70, 0, 0, 0, 0};
static const float HI[P_COUNT] = {1, 150, 160, 1, 40, 0.9f, 0.9f, 1, 1, 1, 240, 0.9f, 1, 1, 1};
static const char *const FIELD[P_COUNT] = {"open", "w", "h", "r", "tilt", "top", "bottom", "gx", "gy", "shine", "gap", "pupil", NULL, NULL, NULL};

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
static float etime;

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
static float breath;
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

static bool parse(const cJSON *j, emotion_t *e)
{
	const cJSON *name = cJSON_GetObjectItemCaseSensitive(j, "name");
	const cJSON *keys = cJSON_GetObjectItemCaseSensitive(j, "keys");
	if (!cJSON_IsString(name) || !valid_name(name->valuestring) || !cJSON_IsArray(keys)) return false;
	memset(e, 0, sizeof(*e));
	strlcpy(e->name, name->valuestring, sizeof(e->name));
	float rgb[3] = {NEUTRAL[P_CR], NEUTRAL[P_CG], NEUTRAL[P_CB]};
	const cJSON *color = cJSON_GetObjectItemCaseSensitive(j, "color");
	if (cJSON_IsString(color)) parse_color(color->valuestring, rgb);
	e->loop = clampf(num(j, "loop", 4), 0.2f, 60);
	const cJSON *blink = cJSON_GetObjectItemCaseSensitive(j, "blink");
	e->blink_min = clampf((float)(cJSON_IsNumber(cJSON_GetArrayItem(blink, 0)) ? cJSON_GetArrayItem(blink, 0)->valuedouble : 3), 0, 60);
	e->blink_max = clampf((float)(cJSON_IsNumber(cJSON_GetArrayItem(blink, 1)) ? cJSON_GetArrayItem(blink, 1)->valuedouble : 6), e->blink_min, 60);
	e->wander = clampf(num(j, "wander", 0.3f), 0, 1);
	const cJSON *k;
	float last_t = -1;
	cJSON_ArrayForEach(k, keys)
	{
		if (e->n >= MAX_KEYS) break;
		key_t *key = &e->keys[e->n];
		key->t = clampf(num(k, "t", 0), 0, e->loop);
		if (key->t < last_t) return false;
		last_t = key->t;
		const cJSON *ease = cJSON_GetObjectItemCaseSensitive(k, "ease");
		key->smooth = !(cJSON_IsString(ease) && strcmp(ease->valuestring, "linear") == 0);
		for (int p = 0; p < P_CR; p++) key->v[p] = clampf(num(k, FIELD[p], NEUTRAL[p]), LO[p], HI[p]);
		key->v[P_CR] = rgb[0];
		key->v[P_CG] = rgb[1];
		key->v[P_CB] = rgb[2];
		e->n++;
	}
	return e->n > 0;
}

static int find(const char *name)
{
	for (int i = 0; i < count; i++)
		if (strcmp(list[i].name, name) == 0) return i;
	return -1;
}

bool eyes_define(const cJSON *json)
{
	emotion_t e;
	if (!list || !parse(json, &e)) return false;
	int i = find(e.name);
	if (i < 0) {
		if (count >= EYES_MAX) return false;
		i = count++;
	} else {
		e.builtin = list[i].builtin;
	}
	list[i] = e;
	if (i == cur) etime = 0;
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

/* The pose an emotion asks for at time t of its loop; the last key glides back to the first. */
static void sample(const emotion_t *e, float t, float *out)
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

/* Critically damped: reaches the target in about 4/omega seconds, never overshoots. */
static void spring(spring_t *s, float target, float omega, float dt)
{
	float x = s->x - target;
	float e = expf(-omega * dt);
	float tmp = (s->v + omega * x) * dt;
	s->x = target + (x + tmp) * e;
	s->v = (s->v - omega * tmp) * e;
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

static void eye_box(const frame_t *f, int side, lv_area_t *a, float *ex, float *ey, float *w, float *h)
{
	float s = f->s;
	*w = f->v[P_W] * s * (1 + f->breath * 0.5f);
	*h = f->v[P_H] * s * f->v[P_OPEN] * f->blink * (1 + f->breath);
	*ex = f->cx + side * f->v[P_GAP] * s * 0.5f + f->v[P_GX] * GAZE_X * s;
	*ey = f->cy + f->v[P_GY] * GAZE_Y * s;
	a->x1 = (int32_t)floorf(*ex - *w / 2);
	a->x2 = (int32_t)ceilf(*ex + *w / 2);
	a->y1 = (int32_t)floorf(*ey - *h / 2);
	a->y2 = (int32_t)ceilf(*ey + *h / 2);
}

static void bounds(const frame_t *f, lv_area_t *out)
{
	lv_area_t l, r;
	float ex, ey, w, h;
	eye_box(f, -1, &l, &ex, &ey, &w, &h);
	eye_box(f, 1, &r, &ex, &ey, &w, &h);
	out->x1 = LV_MIN(l.x1, r.x1) - 4;
	out->y1 = LV_MIN(l.y1, r.y1) - 4;
	out->x2 = LV_MAX(l.x2, r.x2) + 4;
	out->y2 = LV_MAX(l.y2, r.y2) + 4;
}

static void triangle(lv_layer_t *layer, float x0, float y0, float x1, float y1, float x2, float y2)
{
	lv_draw_triangle_dsc_t d;
	lv_draw_triangle_dsc_init(&d);
	d.color = lv_color_black();
	d.opa = LV_OPA_COVER;
	d.p[0].x = (lv_value_precise_t)x0;
	d.p[0].y = (lv_value_precise_t)y0;
	d.p[1].x = (lv_value_precise_t)x1;
	d.p[1].y = (lv_value_precise_t)y1;
	d.p[2].x = (lv_value_precise_t)x2;
	d.p[2].y = (lv_value_precise_t)y2;
	lv_draw_triangle(layer, &d);
}

static bool intersect(lv_area_t *out, const lv_area_t *a, const lv_area_t *b)
{
	out->x1 = LV_MAX(a->x1, b->x1);
	out->y1 = LV_MAX(a->y1, b->y1);
	out->x2 = LV_MIN(a->x2, b->x2);
	out->y2 = LV_MIN(a->y2, b->y2);
	return out->x1 <= out->x2 && out->y1 <= out->y2;
}

static void draw_eye(lv_layer_t *layer, const frame_t *f, int side)
{
	lv_area_t a;
	float ex, ey, w, h;
	eye_box(f, side, &a, &ex, &ey, &w, &h);
	if (h < 1 || w < 1) return;
	lv_color_t c = lv_color_make((uint8_t)(f->v[P_CR] * 255), (uint8_t)(f->v[P_CG] * 255), (uint8_t)(f->v[P_CB] * 255));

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

	/* The pupil: a black disc that looks around inside the eye (kept within an ellipse so it stays in the white),
	 * with a light spot that makes the eye look wet and alive. It keeps its size through a blink; the blink hides it. */
	float pd = f->v[P_PUPIL] * w;
	if (pd > 2) {
		float full_h = f->v[P_H] * f->s * f->v[P_OPEN];
		float gx = f->v[P_GX], gy = f->v[P_GY];
		float len = sqrtf(gx * gx + gy * gy);
		if (len > 1) {
			gx /= len;
			gy /= len;
		}
		float px = ex + gx * LV_MAX(0, w - pd) * 0.42f;
		float py = ey + gy * LV_MAX(0, full_h - pd) * 0.42f;
		lv_area_t pa = {(int32_t)(px - pd / 2), (int32_t)(py - pd / 2), (int32_t)(px + pd / 2), (int32_t)(py + pd / 2)};
		lv_draw_rect_dsc_t pr;
		lv_draw_rect_dsc_init(&pr);
		pr.bg_color = lv_color_black();
		pr.bg_opa = LV_OPA_COVER;
		pr.radius = LV_RADIUS_CIRCLE;
		lv_draw_rect(layer, &pr, &pa);
		float shine = f->v[P_SHINE];
		if (shine > 0.02f && pd > 8) {
			float d = pd * 0.34f;
			float sx = px + pd * 0.18f, sy = py - pd * 0.2f;
			lv_area_t sa = {(int32_t)(sx - d / 2), (int32_t)(sy - d / 2), (int32_t)(sx + d / 2), (int32_t)(sy + d / 2)};
			lv_draw_rect_dsc_t s;
			lv_draw_rect_dsc_init(&s);
			s.bg_color = c;
			s.bg_opa = (lv_opa_t)(clampf(shine * 1.6f, 0, 1) * 255);
			s.radius = LV_RADIUS_CIRCLE;
			lv_draw_rect(layer, &s, &sa);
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
		if (yl > yr) triangle(layer, x0, flat, x1, flat, x0, yl);
		else triangle(layer, x0, flat, x1, flat, x1, yr);
	}

	/* Lower lid: a black round shape rising from below gives the soft arc of a smile. */
	float bottom = f->v[P_BOTTOM];
	if (bottom > 0.01f) {
		float lw = w * 1.5f;
		float lh = h * 1.2f;
		float y1 = a.y2 - bottom * h;
		lv_area_t la = {(int32_t)(ex - lw / 2), (int32_t)y1, (int32_t)(ex + lw / 2), (int32_t)(y1 + lh)};
		lv_draw_rect_dsc_t l;
		lv_draw_rect_dsc_init(&l);
		l.bg_color = lv_color_black();
		l.bg_opa = LV_OPA_COVER;
		l.radius = LV_RADIUS_CIRCLE;
		lv_draw_rect(layer, &l, &la);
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
	etime += dt;

	float target[P_COUNT];
	sample(em, etime, target);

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

	for (int p = 0; p < P_COUNT; p++) {
		float omega = p >= P_CR ? 4.5f : 8.0f;
		float goal = target[p];
		if (p == P_GX) {
			goal = tgx;
			omega = 20;
		} else if (p == P_GY) {
			goal = tgy;
			omega = 20;
		}
		spring(&sp[p], goal, omega, dt);
	}
	spring(&lay_y, lay_ty, 9, dt);
	spring(&lay_s, lay_ts, 9, dt);
	breath = sinf(etime * 2 * (float)M_PI / 4.2f) * 0.012f;

	frame_t next;
	next.cx = LV_HOR_RES / 2;
	next.cy = lay_y.x;
	next.s = lay_s.x;
	next.blink = blink_factor(dt, now);
	next.breath = breath;
	for (int p = 0; p < P_COUNT; p++) next.v[p] = clampf(sp[p].x, LO[p], HI[p]);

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
		lay_ty = 98;
		lay_ts = 0.92f;
		break;
	case EYES_MINI:
		lay_ty = 24;
		lay_ts = 0.3f;
		break;
	case EYES_FULL:
		lay_ty = 233;
		lay_ts = 1.75f;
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
		sample(&list[cur], 0, start);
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
