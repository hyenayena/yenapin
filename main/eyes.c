#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "eyes.h"
#include "perf.h"
#include "eyes_draw.h"
#include "misc/cache/instance/lv_image_cache.h"

/* Two eyes drawn from a handful of numbers. An emotion has up to three animations (key poses over a loop) played in a
 * random order; every number follows its target on a spring, so a new emotion, a new layout or a glance never jumps.
 * Blinks, small glances and breathing come on top. Each eye is painted by eyes_draw.c into its own image, and only
 * the area of each eye is redrawn. */

static const char *TAG = "eyes";

enum {
	P_OPEN, P_W, P_H, P_R, P_TILT, P_TOP, P_BOTTOM, P_GX, P_GY, P_SHINE, P_GAP, P_PUPIL,
	P_Y, P_X, P_ASYM, P_WINK, P_HEART, P_STAR, P_KO, P_TEAR, P_SHAKE,
	P_ROLL, P_TAPER, P_PH, P_LIDASYM, P_CROSS, P_YAW, P_HROLL, P_VEINS, P_WET,
	P_CR, P_CG, P_CB, P_COUNT
};

/* Ranges and defaults match the pin module's POSE (src/emotions.ts). */
static const float NEUTRAL[P_COUNT] = {1, 92, 104, 0.9f, 0, 0, 0, 0, 0, 0.8f, 150, 0.5f, 0, 0, 0, 0, 0, 0, 0, 0, 0,
				       0, 0, 1, 0, 0, 0, 0, 0, 0, 1, 1, 1};
static const float LO[P_COUNT] = {0, 24, 16, 0, -45, 0, 0, -1, -1, 0, 60, 0, -80, -80, -1, -1, 0, 0, 0, 0, 0,
				  -40, -0.6f, 0.3f, -1, -1, -1, -30, 0, 0, 0, 0, 0};
static const float HI[P_COUNT] = {1, 170, 190, 1, 45, 0.95f, 0.95f, 1, 1, 1, 260, 0.9f, 80, 80, 1, 1, 1, 1, 1, 1, 12,
				  40, 0.6f, 2, 1, 1, 1, 30, 1, 1, 1, 1, 1};
static const char *const FIELD[P_COUNT] = {"open", "w", "h", "r", "tilt", "top", "bottom", "gx", "gy", "shine", "gap", "pupil",
					   "y", "x", "asym", "wink", "heart", "star", "ko", "tear", "shake",
					   "roll", "taper", "ph", "lidasym", "cross", "yaw", "hroll", "veins", "wet", NULL, NULL, NULL};

/* A look moves the pupils inside the eyes and the eyes a little (at scale 1, for gx/gy = 1). */
#define GAZE_X 12.0f
#define GAZE_Y 8.0f
#define DEG ((float)M_PI / 180.0f)

typedef struct {
	float t;
	bool smooth;
	float v[P_COUNT];
} key_t;

#define MAX_KEYS 12
#define MAX_ANIMS 3
#define MARK_LEN 8

typedef struct {
	int n;
	float loop;
	key_t keys[MAX_KEYS];
} anim_t;

/* An emotion plays its animations in a random order, one loop at a time: the first from "loop"/"keys", the others
 * from "more" (older firmware reads only the first). "mark" is a few characters shown above the eyes ("?", "!"). */
typedef struct {
	char name[EYES_NAME + 1];
	bool builtin;
	int na;
	float blink_min, blink_max;
	float wander;
	float bounce; /* 0: settle softly, 1: spring past and back like a cartoon */
	char mark[MARK_LEN + 1];
	uint32_t mark_color;
	anim_t anims[MAX_ANIMS];
} emotion_t;

extern const uint8_t calm_json_start[] asm("_binary_calm_json_start");
extern const uint8_t calm_json_end[] asm("_binary_calm_json_end");
extern const uint8_t angry_json_start[] asm("_binary_angry_json_start");
extern const uint8_t angry_json_end[] asm("_binary_angry_json_end");
extern const uint8_t sad_json_start[] asm("_binary_sad_json_start");
extern const uint8_t sad_json_end[] asm("_binary_sad_json_end");
extern const uint8_t sleepy_json_start[] asm("_binary_sleepy_json_start");
extern const uint8_t sleepy_json_end[] asm("_binary_sleepy_json_end");
extern const uint8_t listening_json_start[] asm("_binary_listening_json_start");
extern const uint8_t listening_json_end[] asm("_binary_listening_json_end");
extern const uint8_t thinking_json_start[] asm("_binary_thinking_json_start");
extern const uint8_t thinking_json_end[] asm("_binary_thinking_json_end");
extern const uint8_t speaking_json_start[] asm("_binary_speaking_json_start");
extern const uint8_t speaking_json_end[] asm("_binary_speaking_json_end");
extern const uint8_t oops_json_start[] asm("_binary_oops_json_start");
extern const uint8_t oops_json_end[] asm("_binary_oops_json_end");

static emotion_t *list;
static emotion_t *scratch; /* parsing space: an emotion is too big for a task's stack */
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
static bool lay_mark = true; /* the mark shows in this layout */
static float gaze_jx, gaze_jy; /* the small wandering glance */
static float look_x, look_y;
static int64_t look_until, next_glance, next_blink;
static float blink_t = -1; /* seconds into a blink, or < 0 */
static bool blink_twice;
static float breath, breath_t;
static bool paused;
static int64_t last_us;
static int64_t frame_us = 1000000 / 30; /* eyes_fps() */

/* Being there: the character lives inside the pin and walks off into it before the screen goes dark, and comes back
 * from it when the screen wakes. */
enum { HERE, LEAVING, GONE, ARRIVING };
static int away = HERE;
static float away_t;  /* seconds into the leave or the arrival */
static float away_side = 1; /* the side it leaves towards; it comes back from the other one */
static spring_t drift;    /* sideways offset while it goes or comes, at scale 1 */
static float walk_t;      /* the phase of its steps */
static float leave_from;  /* where a leave started (one that cuts an arrival short starts on the way) */
static lv_timer_t *tick_timer;
static int pan_y; /* the home's pages: the eyes' pictures slide up with the page (screen pixels), held meanwhile */
/* Coming into a screen from above its top edge (eyes_drop_in): an offset like pan_y, but the eyes go on living. */
enum { DROP_NONE, DROP_HIDDEN, DROP_FALLING };
static int drop_state;
static int drop_y;
static float drop_t; /* seconds into the fall (below 0: still waiting above the edge) */
#define DROP_FROM (-230)
#define DROP_S 0.5f
#define OFF_Y (pan_y + drop_y)
static void set_drop(int y);
#define LEAVE_S 1.3f
#define ARRIVE_S 1.6f
/* far enough to be past the edge of the round screen in every layout (at scale 1: x1.5 on the home) */
#define WALK_OUT 330.0f

typedef struct {
	eye_geo_t geo;
	eye_rect_t rect; /* drawn now */
	void *buf[2]; /* front (shown) and back (being painted) */
	size_t cap[2]; /* bytes */
	int front;
	lv_image_dsc_t img;
	bool shown, opaque;
} eye_slot_t;

static eye_slot_t eye[2];
static lv_obj_t *obj;
static lv_obj_t *mark;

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
	const cJSON *m = cJSON_GetObjectItemCaseSensitive(j, "mark");
	if (cJSON_IsString(m)) {
		/* printable ASCII only: the font has nothing else */
		size_t n = 0;
		for (const char *c = m->valuestring; *c && n < MARK_LEN; c++)
			if (*c >= 0x21 && *c <= 0x7E) e->mark[n++] = *c;
	}
	float mc[3] = {1, 1, 1};
	const cJSON *mcol = cJSON_GetObjectItemCaseSensitive(j, "markcolor");
	if (cJSON_IsString(mcol)) parse_color(mcol->valuestring, mc);
	e->mark_color = (uint32_t)(mc[0] * 255) << 16 | (uint32_t)(mc[1] * 255) << 8 | (uint32_t)(mc[2] * 255);
	if (!parse_anim(j, rgb, &e->anims[0])) return false;
	e->na = 1;
	const cJSON *more = cJSON_GetObjectItemCaseSensitive(j, "more");
	const cJSON *a;
	cJSON_ArrayForEach(a, more)
	{
		if (e->na >= MAX_ANIMS) break;
		if (parse_anim(a, rgb, &e->anims[e->na])) e->na++;
	}
	return true;
}

static int find(const char *name)
{
	for (int i = 0; i < count; i++)
		if (strcmp(list[i].name, name) == 0) return i;
	return -1;
}

static void show_mark(void);

bool eyes_define(const cJSON *json)
{
	if (!list || !scratch || !parse(json, scratch)) return false;
	int i = find(scratch->name);
	if (i < 0) {
		if (count >= EYES_MAX) return false;
		i = count++;
	} else {
		scratch->builtin = list[i].builtin;
	}
	list[i] = *scratch;
	if (i == cur) {
		etime = 0;
		anim = 0;
		show_mark();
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
	show_mark();
}

int eyes_names(const char **out, int max)
{
	int n = 0;
	for (int i = 0; i < count && n < max; i++) out[n++] = list[i].name;
	return n;
}

/* The emotion chosen by the user or yena; `cur` is another one while a mood is on (eyes_mood). */
static char chosen[EYES_NAME + 1] = "calm";
static bool mooded;

static void switch_to(int i)
{
	if (i < 0 || i == cur) return;
	cur = i;
	etime = 0;
	anim = 0;
	next_blink = esp_timer_get_time() + (int64_t)(rnd(0.4f, 1.2f) * 1e6f);
	show_mark();
}

bool eyes_play(const char *name)
{
	int i = find(name);
	if (i < 0) return false;
	strlcpy(chosen, list[i].name, sizeof(chosen));
	if (!mooded) switch_to(i);
	return true;
}

void eyes_mood(const char *name)
{
	int i = name ? find(name) : -1;
	if (i >= 0) {
		mooded = true;
		switch_to(i);
	} else if (mooded) {
		mooded = false;
		i = find(chosen);
		switch_to(i >= 0 ? i : find("calm"));
	}
}

const char *eyes_current(void) { return chosen; }

bool eyes_mooded(void) { return mooded; }

static float sip_look, sip_up;

void eyes_sip(float look, float up)
{
	sip_look = look;
	sip_up = up;
}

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
	return f;
}

/* ---------- geometry ---------- */

typedef struct {
	float cx, cy, s, blink, breath;
	float v[P_COUNT];
} frame_t;

static float q(float x, float step) { return roundf(x / step) * step; }

/* Springs only ever get close to their targets: on a coarse grid a settled eye stays exactly the same, so it is not
 * painted again. */
static void quantize(eye_geo_t *g)
{
	g->a = q(g->a, 0.25f);
	g->b = q(g->b, 0.25f);
	g->full_b = q(g->full_b, 0.25f);
	g->prx = q(g->prx, 0.25f);
	g->pry = q(g->pry, 0.25f);
	g->pu = q(g->pu, 0.25f);
	g->pv = q(g->pv, 0.25f);
	g->rot = q(g->rot, 0.002f);
	g->slope = q(g->slope, 0.004f);
	const float k = 1.0f / 256;
	g->taper = q(g->taper, k);
	g->r = q(g->r, k);
	g->top = q(g->top, k);
	g->bottom = q(g->bottom, k);
	g->shine = q(g->shine, k);
	g->heart = q(g->heart, k);
	g->star = q(g->star, k);
	g->ko = q(g->ko, k);
	g->wink = q(g->wink, k);
	g->wet = q(g->wet, k);
	g->veins = q(g->veins, k);
	g->mark_len = q(g->mark_len, 0.25f);
	g->mark_w = q(g->mark_w, 0.25f);
}

/* One eye of a frame, in screen pixels. side -1 is the left eye. */
static void geometry(const frame_t *f, int side, eye_geo_t *g)
{
	const float *v = f->v;
	float s = f->s;
	float yaw = v[P_YAW], hroll = v[P_HROLL] * DEG;
	/* one eye bigger; turning the head makes the far eye smaller */
	float k = (1 + side * v[P_ASYM] * 0.3f) * (1 - 0.18f * yaw * side);
	float wink = side < 0 ? fmaxf(0, -v[P_WINK]) : fmaxf(0, v[P_WINK]);
	/* a wink or X eyes shut the eye completely by three quarters of the way, so a bouncy spring hovering near 1
	 * leaves no sliver of eye under the ^ or the X */
	float shut = clampf(1 - wink / 0.75f, 0, 1) * clampf(1 - v[P_KO] / 0.75f, 0, 1);
	memset(g, 0, sizeof(*g));
	g->side = side;
	g->a = v[P_W] * s * k * 0.5f;
	g->full_b = v[P_H] * s * k * v[P_OPEN] * 0.5f;
	g->b = g->full_b * f->blink * shut;
	float px = v[P_X] * s + side * v[P_GAP] * s * 0.5f * (1 - 0.12f * fabsf(yaw)) + yaw * 28 * s + v[P_GX] * GAZE_X * s;
	float py = v[P_Y] * s + v[P_GY] * GAZE_Y * s;
	float ch = cosf(hroll), shr = sinf(hroll);
	/* Quarters of a pixel. On whole ones a slow move went in jumps a fifth of a second apart, and each eye jumped at a
	 * moment of its own (they stand at different fractions): one eye moved while the other stood still. */
	g->ex = q(f->cx + px * ch - py * shr, 0.25f);
	g->ey = q(f->cy + px * shr + py * ch, 0.25f);
	g->rot = hroll - side * v[P_ROLL] * DEG;
	g->taper = v[P_TAPER];
	g->r = v[P_R];
	float extra = side > 0 ? fmaxf(0, v[P_LIDASYM]) : fmaxf(0, -v[P_LIDASYM]);
	g->top = clampf(v[P_TOP] + extra * 0.45f, 0, 0.95f);
	g->slope = tanf(v[P_TILT] * DEG) * -side;
	g->bottom = v[P_BOTTOM];
	g->prx = v[P_PUPIL] * g->a;
	g->pry = g->prx * v[P_PH];
	/* the look, as an offset on the screen, turned into the eye's frame */
	float gx = v[P_GX] + yaw * 0.6f - side * v[P_CROSS] * 0.7f, gy = v[P_GY];
	float l = sqrtf(gx * gx + gy * gy);
	if (l > 1) {
		gx /= l;
		gy /= l;
	}
	float ox = gx * fmaxf(0, g->a - g->prx) * 0.84f, oy = gy * fmaxf(0, g->full_b - g->pry) * 0.84f;
	float cr = cosf(g->rot), sr = sinf(g->rot);
	g->pu = cr * ox + sr * oy;
	g->pv = -sr * ox + cr * oy;
	/* The pupil never sinks into the lower lid, wherever the eyes look (a touch low on the screen included). */
	if (g->bottom > 0.01f && g->full_b > 1) {
		float rx = 1.5f * g->a, ry = 1.2f * g->full_b, x = g->pu / rx;
		float lid = g->full_b - g->bottom * 2 * g->full_b + ry - ry * sqrtf(fmaxf(0, 1 - x * x));
		float lowest = lid - g->pry * 1.15f;
		if (g->pv > lowest) g->pv = fmaxf(lowest, -g->full_b);
	}
	g->shine = v[P_SHINE];
	g->heart = v[P_HEART];
	g->star = v[P_STAR];
	g->ko = v[P_KO];
	g->wink = wink;
	g->mark_len = g->a * 0.8f;
	g->mark_w = fmaxf(3, g->a * 0.24f);
	g->tear = v[P_TEAR];
	g->tear_x = g->ex + side * g->a * 0.6f;
	g->wet = v[P_WET];
	g->veins = v[P_VEINS];
	quantize(g);
	g->cr = (uint8_t)(clampf(v[P_CR], 0, 1) * 255 + 0.5f);
	g->cg = (uint8_t)(clampf(v[P_CG], 0, 1) * 255 + 0.5f);
	g->cb = (uint8_t)(clampf(v[P_CB], 0, 1) * 255 + 0.5f);
}

/* How far the farthest point of the eyes is from the middle of the round screen (corners rounded off). */
static float reach(const frame_t *f)
{
	float far = 0;
	for (int side = -1; side <= 1; side += 2) {
		eye_geo_t g;
		geometry(f, side, &g);
		float A = fmaxf(g.a * (1 + 0.5f * fabsf(g.taper)), g.a * 1.1f * g.heart), B = fmaxf(g.full_b, g.a * 1.0f * g.heart);
		float c = fabsf(cosf(g.rot)), s = fabsf(sinf(g.rot));
		float rr = g.r * fminf(A, B) * 0.293f;
		float hx = c * A + s * B - rr, hy = s * A + c * B - rr;
		float dx = fabsf(g.ex - LV_HOR_RES / 2) + hx, dy = fabsf(g.ey - LV_VER_RES / 2) + hy;
		far = fmaxf(far, sqrtf(dx * dx + dy * dy));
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

/* ---------- drawing ---------- */

static void invalidate(eye_rect_t r)
{
	if (r.x2 < r.x1 || r.y2 < r.y1) return;
	lv_area_t a = {r.x1, r.y1 + OFF_Y, r.x2, r.y2 + OFF_Y}; /* where it is drawn */
	lv_obj_invalidate_area(obj, &a);
}

static bool home_layout; /* the home: black behind the eyes */
static bool opaque;      /* this frame paints plain RGB565 images (black behind, the eyes' boxes apart) */

/* The same eye somewhere else, by whole pixels. */
static bool moved_only(const eye_geo_t *a, const eye_geo_t *b, int *dx, int *dy)
{
	eye_geo_t t = *b;
	t.ex = a->ex;
	t.ey = a->ey;
	t.tear_x = a->tear_x;
	if (memcmp(a, &t, sizeof(t)) != 0 || b->tear_x - a->tear_x != b->ex - a->ex) return false;
	float mx = b->ex - a->ex, my = b->ey - a->ey;
	*dx = (int)mx;
	*dy = (int)my;
	return *dx == mx && *dy == my; /* by a part of a pixel: painted again */
}

/* Room around a newly painted eye: it moves a little without leaving its box. */
#define BOX_ROOM 4

/* What a frame does to one eye. */
enum { P_NONE, P_SHIFT, P_RENDER };

/* What each buffer has from the start: more than the largest eye of all moods takes
 * (206 KB, measured with the host test). They grew as the eyes did, among everybody
 * else's memory, and when no piece was long enough for one eye it stood still while the other moved on. */
#define EYE_BUF (216 * 1024)

/* Room for need bytes in buffer b (what was in it is gone when it grows). */
static bool room(eye_slot_t *e, int b, size_t need)
{
	if (need <= e->cap[b]) return true;
	heap_caps_free(e->buf[b]);
	e->buf[b] = heap_caps_malloc(need, MALLOC_CAP_SPIRAM);
	e->cap[b] = e->buf[b] ? need : 0;
	if (!e->buf[b]) ESP_LOGE(TAG, "no memory for an eye of %u bytes", (unsigned)need);
	return e->buf[b] != NULL;
}

/* Decides what g needs against what is on the screen; for a render, gets the back buffer ready and sets rect. */
static int plan(eye_slot_t *e, const eye_geo_t *g, eye_rect_t *rect)
{
	if (e->shown && e->opaque == opaque) {
		int dx, dy;
		if (moved_only(&e->geo, g, &dx, &dy)) {
			if (dx == 0 && dy == 0) return P_NONE;
			eye_rect_t r = {e->rect.x1 + dx, e->rect.y1 + dy, e->rect.x2 + dx, e->rect.y2 + dy};
			if (r.x1 >= 0 && r.y1 >= 0 && r.x2 < LV_HOR_RES && r.y2 < LV_VER_RES) {
				*rect = r;
				return P_SHIFT;
			}
		}
	}
	eye_rect_t r = eye_bounds(g);
	int w = r.x2 - r.x1 + 1, h = r.y2 - r.y1 + 1;
	/* An eye that still fits in its box keeps the box (when it is not much bigger): then only the pixels that differ
	 * from the shown image go to the screen. */
	const eye_rect_t c = e->rect;
	if (e->shown && e->opaque == opaque && w > 0 && h > 0 && r.x1 >= c.x1 && r.y1 >= c.y1 && r.x2 <= c.x2 && r.y2 <= c.y2 &&
	    (c.x2 - c.x1 + 1) * (c.y2 - c.y1 + 1) * 4 <= w * h * 5) {
		r = c;
		w = r.x2 - r.x1 + 1;
		h = r.y2 - r.y1 + 1;
	} else if (opaque && w > 0 && h > 0) {
		r = (eye_rect_t){LV_MAX(r.x1 - BOX_ROOM, 0), LV_MAX(r.y1 - BOX_ROOM, 0), LV_MIN(r.x2 + BOX_ROOM, LV_HOR_RES - 1), LV_MIN(r.y2 + BOX_ROOM, LV_VER_RES - 1)};
		w = r.x2 - r.x1 + 1;
		h = r.y2 - r.y1 + 1;
	}
	if (w <= 0 || h <= 0) {
		if (e->shown) invalidate(e->rect);
		e->shown = false;
		e->geo = *g;
		return P_NONE;
	}
	int b = !e->front;
	if (!room(e, b, (size_t)w * h * (opaque ? 2 : 4))) return P_NONE;
	*rect = r;
	return P_RENDER;
}

/* Shows the result of plan(): the eye moved, or its back buffer (painted for g into r) becomes the image. */
static void show(eye_slot_t *e, int what, const eye_geo_t *g, eye_rect_t r, bool opq, const eye_rect_t *diff)
{
	if (what == P_NONE) return;
	if (e->shown && !diff) invalidate(e->rect);
	e->geo = *g;
	e->rect = r;
	if (what == P_RENDER) {
		int w = r.x2 - r.x1 + 1, h = r.y2 - r.y1 + 1;
		e->front = !e->front;
		e->opaque = opq;
		memset(&e->img, 0, sizeof(e->img));
		e->img.header.magic = LV_IMAGE_HEADER_MAGIC;
		e->img.header.cf = opq ? LV_COLOR_FORMAT_RGB565 : LV_COLOR_FORMAT_ARGB8888;
		e->img.header.w = w;
		e->img.header.h = h;
		e->img.header.stride = w * (opq ? 2 : 4);
		e->img.data = (const uint8_t *)e->buf[e->front];
		e->img.data_size = (uint32_t)w * h * (opq ? 2 : 4);
		lv_image_cache_drop(&e->img);
	}
	e->shown = true;
	invalidate(diff ? *diff : r);
}

/* Each eye is painted into its back buffer, then the buffers swap; the shown image stays whole until then, and
 * comparing the two finds the pixels to send. All in LVGL's task, on the interface's core (app.h): the other core is
 * left to the system. */
typedef struct {
	eye_geo_t g;
	eye_rect_t r;
	bool opaque;
	bool same_box;   /* the box and format of the shown image: compare with it */
	eye_rect_t diff; /* then: what differs (empty when nothing) */
} pend_t;

/* The pixels where two images of the same box differ, in screen coordinates (empty when none). */
static eye_rect_t changed(const void *a, const void *b, eye_rect_t r, bool opq)
{
	int w = r.x2 - r.x1 + 1, h = r.y2 - r.y1 + 1, bpp = opq ? 2 : 4;
	eye_rect_t d = {LV_HOR_RES, LV_VER_RES, -1, -1};
	for (int y = 0; y < h; y++) {
		const uint8_t *ra = (const uint8_t *)a + (size_t)y * w * bpp, *rb = (const uint8_t *)b + (size_t)y * w * bpp;
		if (memcmp(ra, rb, (size_t)w * bpp) == 0) continue;
		int x0 = 0, x1 = w - 1;
		while (x0 < d.x1 - r.x1 && memcmp(ra + x0 * bpp, rb + x0 * bpp, bpp) == 0) x0++;
		while (x1 > d.x2 - r.x1 && memcmp(ra + x1 * bpp, rb + x1 * bpp, bpp) == 0) x1--;
		if (r.x1 + x0 < d.x1) d.x1 = r.x1 + x0;
		if (r.x1 + x1 > d.x2) d.x2 = r.x1 + x1;
		if (d.y1 > r.y1 + y) d.y1 = r.y1 + y;
		d.y2 = r.y1 + y;
	}
	return d;
}

/* This frame's eyes: moved ones are shifted, changed ones painted and shown. */
static void paint_both(const eye_geo_t *g)
{
	for (int i = 0; i < 2; i++) {
		eye_slot_t *e = &eye[i];
		pend_t p;
		int what = plan(e, &g[i], &p.r);
		if (what == P_SHIFT) show(e, P_SHIFT, &g[i], p.r, opaque, NULL);
		if (what != P_RENDER) continue;
		p.g = g[i];
		p.opaque = opaque;
		p.same_box = e->shown && e->opaque == opaque && memcmp(&e->rect, &p.r, sizeof(p.r)) == 0;
		if (p.same_box && opaque && p.r.x2 - p.r.x1 < EYE_INPLACE_W) {
			/* nothing reads the image meanwhile: LVGL draws in this same task */
			eye_render_over(&p.g, (uint16_t *)e->buf[e->front], p.r, &p.diff);
			e->geo = p.g;
			invalidate(p.diff);
			continue;
		}
		eye_render(&p.g, e->buf[!e->front], p.r, p.opaque);
		if (p.same_box) p.diff = changed(e->buf[!e->front], e->buf[e->front], p.r, p.opaque);
		show(e, P_RENDER, &p.g, p.r, p.opaque, p.same_box ? &p.diff : NULL);
	}
}

static void draw_cb(lv_event_t *ev)
{
	if (cur < 0) return;
	lv_layer_t *layer = lv_event_get_layer(ev);
	for (int i = 0; i < 2; i++) {
		eye_slot_t *e = &eye[i];
		if (!e->shown) continue;
		lv_draw_image_dsc_t d;
		lv_draw_image_dsc_init(&d);
		d.src = &e->img;
		lv_area_t a = {e->rect.x1, e->rect.y1 + OFF_Y, e->rect.x2, e->rect.y2 + OFF_Y};
		lv_draw_image(layer, &d, &a);
	}
}

/* ---------- the mark above the eyes ---------- */

static void show_mark(void)
{
	if (!mark) return;
	const emotion_t *e = cur >= 0 ? &list[cur] : NULL;
	if (!e || !e->mark[0] || !lay_mark) {
		lv_obj_add_flag(mark, LV_OBJ_FLAG_HIDDEN);
		return;
	}
	lv_label_set_text(mark, e->mark);
	lv_obj_set_style_text_color(mark, lv_color_hex(e->mark_color), 0);
	lv_obj_remove_flag(mark, LV_OBJ_FLAG_HIDDEN);
}

static void place_mark(const frame_t *f, float shake)
{
	if (!mark || lv_obj_has_flag(mark, LV_OBJ_FLAG_HIDDEN)) return;
	float top = fminf(eye[0].geo.ey - eye[0].geo.full_b, eye[1].geo.ey - eye[1].geo.full_b);
	float bob = shake > 0.1f ? rnd(-shake, shake) * 2 : sinf(breath_t * 3) * 6 * f->s;
	int x = (int)(f->cx - LV_HOR_RES / 2 + f->v[P_X] * f->s);
	int y = (int)(top - 18 * f->s + bob) - lv_obj_get_height(mark);
	if (y < 30) y = 30;
	lv_obj_align(mark, LV_ALIGN_TOP_MID, x, y);
}

void eyes_mark_font(const lv_font_t *font)
{
	if (mark) lv_obj_set_style_text_font(mark, font, 0);
}

/* ---------- the frame clock ---------- */


static int64_t next_frame;

static void tick_body(lv_timer_t *t)
{
	(void)t;
	int64_t now = esp_timer_get_time();
	/* eyes_fps() frames a second, on a fixed schedule (one frame late at most, never catching up in a burst) */
	if (now < next_frame) return;
	next_frame = now - next_frame > frame_us ? now + frame_us : next_frame + frame_us;
	/* up to a frame at the lowest rate (4 a second): slower frames, the same speed */
	float dt = clampf((now - last_us) / 1e6f, 0.001f, 0.3f);
	last_us = now;
	/* held while the home's page is away or moving (eyes_pan): their pictures only move */
	if (pan_y != 0) return;
	if (drop_state == DROP_HIDDEN) return;
	if (drop_state == DROP_FALLING) {
		drop_t += dt;
		float k = clampf(drop_t / DROP_S, 0, 1);
		/* out quickly, a little past its place, back onto it */
		float u = k - 1, e = 1 + 2.2f * u * u * u + 1.2f * u * u;
		int y = (int)lroundf(DROP_FROM * (1 - e));
		if (k >= 1) {
			y = 0;
			drop_state = DROP_NONE;
		}
		set_drop(y);
	}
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
	if (sip_look > 0) {
		tgx += (0 - tgx) * sip_look;
		tgy += (0.8f - tgy) * sip_look;
		target[P_CROSS] += (0.45f - target[P_CROSS]) * sip_look;
		target[P_BOTTOM] = fmaxf(target[P_BOTTOM], 0.2f * sip_look);
		target[P_TOP] *= 1 - sip_look;
	}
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
			z = fmaxf(0.6f, zeta);
		} else if (p == P_TEAR || p == P_SHAKE) {
			sp[p].x = goal;
			sp[p].v = 0;
			continue;
		} else if (em->bounce > 0) {
			omega = 11;
		}
		spring(&sp[p], goal, omega, z, dt);
	}
	spring(&lay_y, lay_ty - (home_layout ? 46 * sip_up : 0), 9, 1, dt);
	spring(&lay_s, lay_ts, 9, 1, dt);
	breath_t += dt;
	breath = sinf(breath_t * 2 * (float)M_PI / 4.2f) * 0.012f;

	/* Leaving and coming back (see eyes_leave): it looks where it is going and walks out past the edge, the pair bobbing
	 * with its steps; it walks in from the other side, slows down with a little overshoot, then looks around. */
	if (away == LEAVING) {
		away_t += dt;
		look_x = away_side * 0.9f;
		look_y = 0.05f;
		look_until = now + 200000;
		/* a moment to look, then off, faster and faster */
		float k = clampf((away_t - 0.3f) / (LEAVE_S - 0.3f), 0, 1);
		float x = leave_from + (away_side * WALK_OUT - leave_from) * k * k;
		drift.v = (x - drift.x) / dt;
		drift.x = x;
		if (k >= 1) away = GONE;
	} else if (away == ARRIVING) {
		away_t += dt;
		spring(&drift, 0, 6, 0.7f, dt);
		if (away_t < 0.7f) {
			/* looking where it walks */
			look_x = clampf(drift.v / 400, -0.9f, 0.9f);
			look_y = 0.05f;
			look_until = now + 150000;
		} else if (away_t - dt < 0.9f && away_t >= 0.9f) {
			/* there: a look back where it came from, as if checking the way */
			look_x = -away_side * 0.7f;
			look_y = -0.1f;
			look_until = now + 450000;
		}
		if (away_t >= ARRIVE_S) {
			away = HERE;
			drift.x = drift.v = 0;
		}
	}
	/* steps: the pair bobs while it walks, more the faster it goes */
	float pace = clampf(fabsf(drift.v) / 300, 0, 1);
	walk_t += dt * (2 + 3 * pace);
	float step = away == HERE ? 0 : -fabsf(sinf(walk_t * (float)M_PI)) * 14 * pace;

	frame_t f;
	float shake = clampf(sp[P_SHAKE].x, 0, HI[P_SHAKE]) * lay_s.x;
	f.cx = LV_HOR_RES / 2 + (shake > 0.1f ? rnd(-shake, shake) : 0);
	/* breathing: the pair rises and sinks a little */
	f.cy = lay_y.x + breath * 160 * lay_s.x + step * lay_s.x + (shake > 0.1f ? rnd(-shake, shake) * 0.6f : 0);
	f.s = lay_s.x;
	f.blink = blink_factor(dt, now);
	f.breath = breath;
	for (int p = 0; p < P_COUNT; p++) f.v[p] = clampf(sp[p].x, LO[p], HI[p]);
	fit(&f);
	/* after fit: walking past the edge must not shrink the pair */
	f.cx += drift.x * lay_s.x;

	if (away == GONE) {
		/* out of sight: nothing is drawn */
		for (int i = 0; i < 2; i++)
			if (eye[i].shown) {
				invalidate(eye[i].rect);
				eye[i].shown = false;
			}
		if (mark) lv_obj_add_flag(mark, LV_OBJ_FLAG_HIDDEN);
		return;
	}
	if (mark && away == HERE && drop_state == DROP_NONE && lv_obj_has_flag(mark, LV_OBJ_FLAG_HIDDEN)) show_mark();
	if (mark && drop_state != DROP_NONE) lv_obj_add_flag(mark, LV_OBJ_FLAG_HIDDEN);
	if (mark && away != HERE) lv_obj_add_flag(mark, LV_OBJ_FLAG_HIDDEN);

	eye_geo_t g[2];
	geometry(&f, -1, &g[0]);
	geometry(&f, 1, &g[1]);
	/* An opaque box would paint black over the other eye where the boxes overlap. */
	eye_rect_t r0 = eye_bounds(&g[0]), r1 = eye_bounds(&g[1]);
	const int m = 2 * BOX_ROOM;
	bool apart = r0.x2 + m < r1.x1 || r1.x2 + m < r0.x1 || r0.y2 + m < r1.y1 || r1.y2 + m < r0.y1;
	opaque = home_layout && apart;
	paint_both(g);
	place_mark(&f, shake);
}

/* The frame, timed when it painted anything (most calls only find it is not time yet). */
static void tick(lv_timer_t *t)
{
	int64_t t0 = esp_timer_get_time();
	static int64_t last_frame;
	tick_body(t);
	/* back exactly when the next frame is due */
	int64_t wait = next_frame - esp_timer_get_time();
	lv_timer_set_period(t, LV_CLAMP(1, (uint32_t)((LV_MAX(wait, 0) + 999) / 1000), 1000));
	if (last_us != last_frame) {
		last_frame = last_us;
		/* The eyes go to the screen in the same pass. The screen's refresh runs on a clock of its own: the two drifted
		 * against each other, some frames were never shown and the next one jumped twice as far. */
		lv_display_t *d = lv_display_get_default();
		lv_timer_t *rt = d ? lv_display_get_refr_timer(d) : NULL;
		if (rt && !paused) lv_timer_ready(rt);
		if (!paused) perf_add(&perf_eyes, esp_timer_get_time() - t0);
	}
}

void eyes_fps(int fps)
{
	frame_us = 1000000 / (fps < 1 ? 1 : fps);
	if (tick_timer) lv_timer_set_period(tick_timer, 1);
}

void eyes_layout(eyes_layout_t layout)
{
	lay_mark = true;
	home_layout = layout == EYES_FULL;
	switch (layout) {
	case EYES_TOP:
		lay_ty = 90;
		lay_ts = 0.78f;
		break;
	case EYES_MINI:
		lay_ty = 24;
		lay_ts = 0.3f;
		lay_mark = false;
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
	show_mark();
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

void eyes_leave(void)
{
	if (away == LEAVING || away == GONE) return;
	away = LEAVING;
	away_t = 0;
	/* towards the nearer edge when it is already on its way in, else either */
	away_side = fabsf(drift.x) > 1 ? (drift.x > 0 ? 1 : -1) : rnd(0, 1) < 0.5f ? -1 : 1;
	leave_from = drift.x;
}

bool eyes_gone(void) { return away == GONE; }

bool eyes_here(void) { return away == HERE; }

/* The pictures move: only the old and the new place of each eye are redrawn. */
static void set_drop(int y)
{
	if (y == drop_y) return;
	for (int i = 0; i < 2; i++)
		if (eye[i].shown) invalidate(eye[i].rect);
	drop_y = y;
	for (int i = 0; i < 2; i++)
		if (eye[i].shown) invalidate(eye[i].rect);
}

/* The pictures move, nothing is painted: only the old and the new place of each eye are redrawn. */
void eyes_pan(int y)
{
	if (y == pan_y) return;
	for (int i = 0; i < 2; i++)
		if (eye[i].shown) invalidate(eye[i].rect);
	pan_y = y;
	for (int i = 0; i < 2; i++)
		if (eye[i].shown) invalidate(eye[i].rect);
	/* the mark keeps clear of the top edge, so it would not go up with the page: hidden while the page is away */
	if (mark && pan_y != 0) lv_obj_add_flag(mark, LV_OBJ_FLAG_HIDDEN);
}

void eyes_hide(void)
{
	drop_state = DROP_HIDDEN;
	set_drop(-LV_VER_RES - 1);
	if (mark) lv_obj_add_flag(mark, LV_OBJ_FLAG_HIDDEN);
}

void eyes_drop_in(int delay_ms)
{
	/* the new layout's place and size at once; the face stays as it was (the emotion goes on, not from its start) */
	lay_y.x = lay_ty;
	lay_s.x = lay_ts;
	lay_y.v = lay_s.v = 0;
	last_us = esp_timer_get_time();
	/* still out of sight: their pictures are the old layout's (big ones on the home) until the next frame paints them
	 * anew, and that frame moves them to the edge */
	drop_state = DROP_FALLING;
	drop_t = -delay_ms / 1000.0f;
}

void eyes_settle(void)
{
	lay_y.x = lay_ty;
	lay_s.x = lay_ts;
	lay_y.v = lay_s.v = 0;
	if (cur >= 0) {
		float start[P_COUNT];
		sample(&list[cur].anims[0], 0, start);
		for (int p = 0; p < P_COUNT; p++) {
			sp[p].x = start[p];
			sp[p].v = 0;
		}
		etime = 0;
		anim = 0;
	}
	last_us = esp_timer_get_time();
}

void eyes_show(void)
{
	/* the face goes on as it was */
	lay_y.x = lay_ty;
	lay_s.x = lay_ts;
	lay_y.v = lay_s.v = 0;
	drift.x = drift.v = 0;
	look_until = 0;
	away = HERE;
	last_us = esp_timer_get_time();
}

void eyes_arrive(void)
{
	if (away == HERE || away == ARRIVING) return;
	if (away == GONE) {
		/* in from the other side than the one it left by */
		drift.x = -away_side * WALK_OUT;
		drift.v = 0;
	}
	away = ARRIVING;
	away_t = 0;
	blink_t = -1;
	next_blink = esp_timer_get_time() + 2500000;
}

void eyes_init(void)
{
	list = heap_caps_calloc(EYES_MAX, sizeof(emotion_t), MALLOC_CAP_SPIRAM);
	scratch = heap_caps_calloc(1, sizeof(emotion_t), MALLOC_CAP_SPIRAM);
	for (int i = 0; i < 4; i++) room(&eye[i / 2], i % 2, EYE_BUF);
	if (!list || !scratch) return;
	load_builtin(calm_json_start, calm_json_end);
	load_builtin(angry_json_start, angry_json_end);
	load_builtin(sad_json_start, sad_json_end);
	load_builtin(sleepy_json_start, sleepy_json_end);
	load_builtin(listening_json_start, listening_json_end);
	load_builtin(thinking_json_start, thinking_json_end);
	load_builtin(speaking_json_start, speaking_json_end);
	load_builtin(oops_json_start, oops_json_end);
	cur = find("calm");
	if (cur >= 0) {
		float start[P_COUNT];
		sample(&list[cur].anims[0], 0, start);
		for (int p = 0; p < P_COUNT; p++) sp[p].x = start[p];
	}
	lay_y.x = lay_ty;
	lay_s.x = lay_ts;
	/* at power on it is away until the first frame is on the panel; then it walks in (eyes_arrive) */
	away = GONE;
	int64_t now = esp_timer_get_time();
	last_us = now;
	next_blink = now + 1500000;
	next_glance = now + 2000000;

	obj = lv_obj_create(lv_layer_sys());
	lv_obj_remove_style_all(obj);
	lv_obj_set_size(obj, LV_HOR_RES, LV_VER_RES);
	lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_event_cb(obj, draw_cb, LV_EVENT_DRAW_MAIN, NULL);
	mark = lv_label_create(lv_layer_sys());
	lv_obj_add_flag(mark, LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(mark, LV_OBJ_FLAG_CLICKABLE);
	/* polled often, paced by tick() itself: a frame that takes long does not also push the next one back */
	tick_timer = lv_timer_create(tick, 10, NULL);
}
