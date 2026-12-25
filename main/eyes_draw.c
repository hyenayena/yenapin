#include "eyes_draw.h"
#ifdef ESP_PLATFORM
#include "esp_attr.h"
/* The hot code runs from internal RAM: from flash it shares the cache with the PSRAM the images are painted into, and
 * misses there cost more than the arithmetic. */
#define HOT IRAM_ATTR
#else
#define HOT
#endif
#include <math.h>
#include <stdbool.h>
#include <string.h>

/* Every part of an eye is a signed distance (pixels, negative inside), so its edge is antialiased by the distance
 * itself and parts meet without seams. The ESP32-S3 has no hardware divide or square root: per pixel there are only
 * multiplies, compares and a reciprocal square root by the bit trick (two Newton steps, far below a colour step). */

#define SCREEN 466
#define TILE 16

static inline float mx(float a, float b) { return a > b ? a : b; }
static inline float mn(float a, float b) { return a < b ? a : b; }
static inline float ab(float a) { return a < 0 ? -a : a; }
static inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static inline float rsqrt(float x)
{
	union {
		float f;
		uint32_t i;
	} u = {x};
	u.i = 0x5F375A86u - (u.i >> 1);
	float y = u.f;
	y *= 1.5f - 0.5f * x * y * y;
	y *= 1.5f - 0.5f * x * y * y;
	return y;
}
static inline float len(float x, float y)
{
	float q = x * x + y * y;
	return q > 1e-12f ? q * rsqrt(q) : 0;
}
/* Coverage of a pixel by a shape at distance d. */
static inline float cov(float d) { return clamp01(0.5f - d); }

static inline float sd_rbox(float x, float y, float a, float b, float rr)
{
	float qx = ab(x) - (a - rr), qy = ab(y) - (b - rr);
	return len(mx(qx, 0), mx(qy, 0)) + mn(mx(qx, qy), 0) - rr;
}

/* An ellipse, approximately: never more than the true distance, so tiles judged far from an edge really are. */
static inline float sd_ellipse(float x, float y, float irx, float iry, float rmin)
{
	return (len(x * irx, y * iry) - 1) * rmin;
}

static inline float sd_seg(float x, float y, float ax, float ay, float bx, float by, float ibb)
{
	float px = x - ax, py = y - ay, dx = bx - ax, dy = by - ay;
	float h = clamp01((px * dx + py * dy) * ibb);
	return len(px - dx * h, py - dy * h);
}

/* A heart 1.207 wide and 1.104 tall, its point at the origin, y up. */
static inline float sd_heart(float x, float y)
{
	x = ab(x);
	if (y + x > 1) return len(x - 0.25f, y - 0.75f) - 0.35355f;
	float d1 = x * x + (y - 1) * (y - 1);
	float m = 0.5f * mx(x + y, 0);
	float d2 = (x - m) * (x - m) + (y - m) * (y - m);
	float d = mn(d1, d2);
	return (d > 1e-12f ? d * rsqrt(d) : 0) * (x > y ? 1 : -1);
}

/* A five-pointed star of outer radius r, pointing up (y up). */
static inline float sd_star(float x, float y, float r)
{
	const float k1x = 0.809017f, k1y = -0.587785f, k2x = -0.809017f, k2y = -0.587785f;
	const float rf = 0.45f;
	x = ab(x);
	float d = mx(k1x * x + k1y * y, 0);
	x -= 2 * d * k1x;
	y -= 2 * d * k1y;
	d = mx(k2x * x + k2y * y, 0);
	x -= 2 * d * k2x;
	y -= 2 * d * k2y;
	x = ab(x);
	y -= r;
	const float bax = rf * -k1y, bay = rf * k1x - 1, ibb = 1 / (bax * bax + bay * bay);
	float h = mn(mx((x * bax + y * bay) * ibb, 0), r);
	float l = len(x - bax * h, y - bay * h);
	return (y * bax - x * bay) > 0 ? l : -l;
}

typedef struct {
	float r, g, b, a; /* premultiplied, 0..255 */
} px_t;


/* pupil, heart, star, tear, water on the lid, veins */
static const float F_PUPILC[3] = {0, 0, 0}, F_HEARTC[3] = {255, 61, 110}, F_STARC[3] = {255, 201, 60}, F_TEARC[3] = {110, 198, 255},
		   F_WATERC[3] = {143, 211, 255}, F_VEINC[3] = {224, 48, 58};

static inline void overf(px_t *p, const float *c, float a)
{
	if (a <= 0) return;
	if (a >= 1) {
		p->r = c[0];
		p->g = c[1];
		p->b = c[2];
		p->a = 255;
		return;
	}
	float k = 1 - a;
	p->r = c[0] * a + p->r * k;
	p->g = c[1] * a + p->g * k;
	p->b = c[2] * a + p->b * k;
	p->a = 255 * a + p->a * k;
}

static inline void mixf(float *c, const float *to, float a)
{
	if (a <= 0) return;
	if (a >= 1) {
		c[0] = to[0];
		c[1] = to[1];
		c[2] = to[2];
		return;
	}
	c[0] += (to[0] - c[0]) * a;
	c[1] += (to[1] - c[1]) * a;
	c[2] += (to[2] - c[2]) * a;
}


/* Everything worked out once per frame. */
typedef struct {
	const eye_geo_t *g;
	float cr, sr;             /* rotation */
	float body_a, body_b, rr; /* the white (shrunk while it turns into a heart) */
	bool body;
	float kt;                 /* taper per pixel of v */
	float cphi;               /* 1 / sqrt(1 + slope^2) */
	float ll_vc, ll_irx, ll_iry, ll_rmin;
	float p_irx, p_iry, p_rmin, p_round;
	float hl_u, hl_v, hl_r, hl_a;
	float star_r;
	float heart_s, heart_sq, heart_isq, heart_is, heart_hu, heart_hv, heart_hirx, heart_hiry, heart_hrmin;
	float mk_ko, mk_wink, mk_l, mk_r, mk_ibb_x, mk_ibb_w;
	float t_x, t_y, t_r, t_opa, t_ik;
	float w_lv; /* the water line (v), when wet */
	float vein_w, vein[3][4], vein_ibb[3];
	float ctint[3]; /* the white's colour as floats */
} prep_t;

static HOT void prepare(const eye_geo_t *g, prep_t *s)
{
	memset(s, 0, sizeof(*s));
	s->g = g;
	s->cr = cosf(g->rot);
	s->sr = sinf(g->rot);
	s->ctint[0] = g->cr;
	s->ctint[1] = g->cg;
	s->ctint[2] = g->cb;
	s->body_a = g->a * (1 - g->heart);
	s->body_b = g->b * (1 - g->heart);
	s->body = s->body_a > 1.5f && s->body_b > 1.5f;
	s->rr = g->r * mn(s->body_a, s->body_b);
	s->kt = g->full_b > 1 ? 0.5f * g->taper / g->full_b : 0;
	s->cphi = 1 / sqrtf(1 + g->slope * g->slope);
	if (g->bottom > 0.01f) {
		float rx = 1.5f * g->a, ry = 1.2f * g->b;
		s->ll_vc = g->b - g->bottom * 2 * g->b + ry;
		s->ll_irx = 1 / rx;
		s->ll_iry = 1 / ry;
		s->ll_rmin = mn(rx, ry);
	}
	float prx = g->prx * (1 - g->star), pry = g->pry * (1 - g->star);
	s->p_round = prx > 0.5f && pry > 0.5f;
	if (s->p_round) {
		s->p_irx = 1 / prx;
		s->p_iry = 1 / pry;
		s->p_rmin = mn(prx, pry);
	}
	s->star_r = g->prx * 1.35f * g->star;
	float shine = g->shine * clamp01(1 - g->star * 1.5f);
	if (shine > 0.02f && g->prx > 4) {
		s->hl_u = g->pu + 0.36f * g->prx;
		s->hl_v = g->pv - 0.4f * g->pry;
		s->hl_r = 0.34f * g->prx;
		s->hl_a = clamp01(shine * 1.6f);
	}
	if (g->heart > 0.01f) {
		float hw = 2 * g->a * 1.1f * g->heart;
		s->heart_s = hw / 1.207f;
		s->heart_is = 1 / s->heart_s;
		s->heart_sq = g->full_b > 1 ? mx(g->b / g->full_b, 0.05f) : 1;
		s->heart_isq = 1 / s->heart_sq;
		s->heart_hu = -0.24f * hw;
		s->heart_hv = -0.22f * hw * 0.92f * s->heart_sq;
		s->heart_hirx = 1 / (0.08f * hw);
		s->heart_hiry = 1 / (0.064f * hw * s->heart_sq);
		s->heart_hrmin = 0.064f * hw * s->heart_sq;
	}
	s->mk_ko = g->ko;
	s->mk_wink = clamp01((g->wink - 0.4f) / 0.4f);
	s->mk_r = g->mark_w * 0.5f;
	if (s->mk_ko > 0.02f) {
		s->mk_l = g->mark_len * g->ko;
		s->mk_ibb_x = s->mk_l > 0.1f ? 1 / (8 * s->mk_l * s->mk_l) : 0;
	}
	if (s->mk_wink > 0) {
		float cw = g->mark_len, ch = cw * 0.45f;
		s->mk_ibb_w = 1 / (cw * cw + ch * ch);
	}
	if (g->tear > 0.02f && g->tear < 0.98f) {
		float fb = g->full_b;
		s->t_r = g->a * 0.2f * (0.5f + 0.5f * mn(1, g->tear * 4));
		s->t_x = g->tear_x;
		s->t_y = g->ey + fb * 0.6f + g->tear * fb * 2.2f;
		s->t_opa = g->tear > 0.75f ? (1 - g->tear) / 0.25f : 1;
		s->t_ik = 1 / (0.7f * s->t_r);
	}
	if (g->wet > 0.01f && g->full_b > 1) {
		s->w_lv = g->full_b * (1 - 0.6f * g->wet);
	}
	if (g->veins > 0.01f) {
		static const float V[3][4] = {{-0.97f, -0.12f, -0.6f, -0.02f}, {-0.6f, -0.02f, -0.42f, 0.16f}, {0.95f, 0.28f, 0.58f, 0.16f}};
		for (int i = 0; i < 3; i++) {
			s->vein[i][0] = V[i][0] * g->a * -g->side;
			s->vein[i][1] = V[i][1] * g->b;
			s->vein[i][2] = V[i][2] * g->a * -g->side;
			s->vein[i][3] = V[i][3] * g->b;
			float dx = s->vein[i][2] - s->vein[i][0], dy = s->vein[i][3] - s->vein[i][1];
			s->vein_ibb[i] = 1 / mx(dx * dx + dy * dy, 1e-3f);
		}
		s->vein_w = mx(0.8f, g->a * 0.022f);
	}
}

/* The parts of an eye. A tile works out which of them cross it; its pixels then work out only those, and take the
 * others' coverage from the tile. */
enum { F_TEAR, F_BODY, F_VEIN0, F_VEIN1, F_VEIN2, F_WET, F_PUPIL, F_STAR, F_HL, F_HEART, F_HHL, F_KO, F_WINK, F_N };
#define INNER (1u << F_VEIN0 | 1u << F_VEIN1 | 1u << F_VEIN2 | 1u << F_WET | 1u << F_PUPIL | 1u << F_STAR | 1u << F_HL)

/* Which parts this eye has at all. */
static HOT uint32_t present(const prep_t *s)
{
	const eye_geo_t *g = s->g;
	uint32_t m = 0;
	if (s->t_r > 0) m |= 1u << F_TEAR;
	if (s->body) {
		m |= 1u << F_BODY;
		if (s->vein_w > 0) m |= 1u << F_VEIN0 | 1u << F_VEIN1 | 1u << F_VEIN2;
		if (g->wet > 0.01f && g->full_b > 1) m |= 1u << F_WET;
		if (s->p_round) m |= 1u << F_PUPIL;
		if (s->star_r > 1) m |= 1u << F_STAR;
		if (s->hl_a > 0) m |= 1u << F_HL;
	}
	if (s->heart_s > 0) {
		m |= 1u << F_HEART;
		if (g->shine > 0.02f) m |= 1u << F_HHL;
	}
	if (s->mk_ko > 0.02f) m |= 1u << F_KO;
	if (s->mk_wink > 0) m |= 1u << F_WINK;
	return m;
}

/* Coverage (0..1) of the parts in mask at a screen point, and their distances when d is given. */
static HOT void eval(const prep_t *s, float X, float Y, uint32_t mask, float *c, float *d)
{
	const eye_geo_t *g = s->g;
	float dist[F_N];
	float dx = X - g->ex, dy = Y - g->ey;
	float u = s->cr * dx + s->sr * dy, v = -s->sr * dx + s->cr * dy;
	if (mask & 1u << F_TEAR) {
		float d1 = len(X - s->t_x, Y - s->t_y) - s->t_r;
		float d2 = len(X - s->t_x, Y - (s->t_y - 1.15f * s->t_r)) - 0.3f * s->t_r;
		float h = clamp01(0.5f + 0.5f * (d2 - d1) * s->t_ik);
		dist[F_TEAR] = d2 + (d1 - d2) * h - 0.7f * s->t_r * h * (1 - h);
	}
	if (mask & 1u << F_BODY) {
		float ut = u * (1 - s->kt * v + s->kt * s->kt * v * v);
		float b = sd_rbox(ut, v, s->body_a, s->body_b, s->rr);
		b = mx(b, (-g->b + g->top * 2 * g->b + g->slope * u - v) * s->cphi);
		if (s->ll_irx > 0) b = mx(b, -sd_ellipse(ut, v - s->ll_vc, s->ll_irx, s->ll_iry, s->ll_rmin));
		dist[F_BODY] = b;
	}
	for (int i = 0; i < 3 && (mask & (1u << F_VEIN0 | 1u << F_VEIN1 | 1u << F_VEIN2)); i++)
		if (mask & 1u << (F_VEIN0 + i))
			dist[F_VEIN0 + i] = sd_seg(u, v, s->vein[i][0], s->vein[i][1], s->vein[i][2], s->vein[i][3], s->vein_ibb[i]) - s->vein_w;
	if (mask & 1u << F_WET) dist[F_WET] = s->w_lv - v; /* water below a level line: an edge like the others */

	float pu = u - g->pu, pv = v - g->pv;
	if (mask & 1u << F_PUPIL) dist[F_PUPIL] = sd_ellipse(pu, pv, s->p_irx, s->p_iry, s->p_rmin);
	if (mask & 1u << F_STAR) dist[F_STAR] = sd_star(pu, -pv, s->star_r);
	if (mask & 1u << F_HL) dist[F_HL] = len(u - s->hl_u, v - s->hl_v) - s->hl_r;
	if (mask & 1u << F_HEART) dist[F_HEART] = sd_heart(u * s->heart_is, 0.552f - v * s->heart_isq * s->heart_is) * s->heart_s * mn(1, s->heart_sq);
	if (mask & 1u << F_HHL) dist[F_HHL] = sd_ellipse(u - s->heart_hu, v - s->heart_hv, s->heart_hirx, s->heart_hiry, s->heart_hrmin);
	if (mask & 1u << F_KO) {
		float l = s->mk_l;
		dist[F_KO] = mn(sd_seg(u, v, -l, -l, l, l, s->mk_ibb_x), sd_seg(u, v, -l, l, l, -l, s->mk_ibb_x)) - s->mk_r;
	}
	if (mask & 1u << F_WINK) {
		float cw = g->mark_len, ch = cw * 0.45f;
		dist[F_WINK] = mn(sd_seg(u, v, -cw, ch * 0.5f, 0, -ch * 0.5f, s->mk_ibb_w), sd_seg(u, v, 0, -ch * 0.5f, cw, ch * 0.5f, s->mk_ibb_w)) - s->mk_r;
	}
	for (uint32_t m = mask; m; m &= m - 1) {
		int f = __builtin_ctz(m);
		c[f] = cov(dist[f]);
		if (d) d[f] = dist[f];
	}
}

/* The colour from the parts' coverage. */
static HOT px_t compose(const prep_t *s, uint32_t has, const float *c)
{
	const eye_geo_t *g = s->g;
	px_t p = {0, 0, 0, 0};
	if (has & 1u << F_TEAR) overf(&p, F_TEARC, c[F_TEAR] * s->t_opa);
	if ((has & 1u << F_BODY) && c[F_BODY] > 0) {
		float k[3] = {s->ctint[0], s->ctint[1], s->ctint[2]};
		if (has & 1u << F_VEIN0)
			for (int i = 0; i < 3; i++) mixf(k, F_VEINC, c[F_VEIN0 + i] * g->veins * 0.85f);
		if (has & 1u << F_WET) mixf(k, F_WATERC, c[F_WET] * 0.6f * g->wet);
		if (has & 1u << F_PUPIL) mixf(k, F_PUPILC, c[F_PUPIL]);
		if (has & 1u << F_STAR) mixf(k, F_STARC, c[F_STAR]);
		if (has & 1u << F_HL) mixf(k, s->ctint, c[F_HL] * s->hl_a);
		overf(&p, k, c[F_BODY]);
	}
	if (has & 1u << F_HEART) {
		overf(&p, F_HEARTC, c[F_HEART]);
		if (has & 1u << F_HHL) overf(&p, s->ctint, c[F_HHL] * c[F_HEART] * clamp01(g->shine * 1.6f) * 0.86f * g->heart);
	}
	if (has & 1u << F_KO) overf(&p, s->ctint, c[F_KO]);
	if (has & 1u << F_WINK) overf(&p, s->ctint, c[F_WINK] * s->mk_wink);
	return p;
}

static inline uint32_t pack(px_t p)
{
	if (p.a < 0.5f) return 0;
	if (p.a > 254.5f) return 0xFF000000u | (uint32_t)(p.r + 0.5f) << 16 | (uint32_t)(p.g + 0.5f) << 8 | (uint32_t)(p.b + 0.5f);
	float k = 255 / p.a;
	return (uint32_t)(p.a + 0.5f) << 24 | (uint32_t)mn(255, p.r * k + 0.5f) << 16 | (uint32_t)mn(255, p.g * k + 0.5f) << 8 |
	       (uint32_t)mn(255, p.b * k + 0.5f);
}

/* On black, premultiplied colour is the colour. */
static inline uint16_t pack565(px_t p)
{
	uint32_t r = (uint32_t)(p.r + 0.5f), g = (uint32_t)(p.g + 0.5f), b = (uint32_t)(p.b + 0.5f);
	return (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
}

eye_rect_t eye_bounds(const eye_geo_t *g)
{
	float c = ab(cosf(g->rot)), s = ab(sinf(g->rot));
	float A = mx(g->a * (1 + 0.5f * ab(g->taper)), g->a * 1.1f * g->heart), B = mx(g->full_b, g->a * 1.1f * g->heart * 0.6f);
	/* the X and the ^ only while they show: a box no bigger than the eye is less to send to the screen */
	if (g->ko > 0.02f) {
		A = mx(A, g->mark_len * g->ko + g->mark_w);
		B = mx(B, g->mark_len * g->ko + g->mark_w);
	}
	if (g->wink > 0.4f) {
		A = mx(A, g->mark_len + g->mark_w);
		B = mx(B, g->mark_len * 0.23f + g->mark_w);
	}
	A += 2;
	B += 2;
	float ex = c * A + s * B, ey = s * A + c * B;
	float x1 = g->ex - ex, x2 = g->ex + ex, y1 = g->ey - ey, y2 = g->ey + ey;
	if (g->tear > 0.02f && g->tear < 0.98f) {
		/* where the drop is now (as prepare() places it), not its whole path: a smaller box to send */
		float tr = g->a * 0.2f, ty = g->ey + g->full_b * 0.6f + g->tear * g->full_b * 2.2f;
		x1 = mn(x1, g->tear_x - tr - 2);
		x2 = mx(x2, g->tear_x + tr + 2);
		y1 = mn(y1, ty - 1.45f * tr - 2);
		y2 = mx(y2, ty + tr + 2);
	}
	eye_rect_t r = {(int)floorf(x1), (int)floorf(y1), (int)ceilf(x2), (int)ceilf(y2)};
	if (r.x1 < 0) r.x1 = 0;
	if (r.y1 < 0) r.y1 = 0;
	if (r.x2 > SCREEN - 1) r.x2 = SCREEN - 1;
	if (r.y2 > SCREEN - 1) r.y2 = SCREEN - 1;
	return r;
}

typedef struct {
	const prep_t *s;
	void *buf;
	eye_rect_t rect;
	int w;
	bool opaque;
	uint32_t has;  /* the parts this eye has */
	float margin;  /* extra distance the taper may hide */
} job_t;

static inline void put(const job_t *j, int x, int y, px_t c)
{
	if (j->opaque) ((uint16_t *)j->buf)[y * j->w + x] = pack565(c);
	else ((uint32_t *)j->buf)[y * j->w + x] = pack(c);
}

static HOT void fill(const job_t *j, int x0, int y0, int tw, int th, px_t c)
{
	if (j->opaque) {
		uint16_t v = pack565(c);
		for (int y = 0; y < th; y++) {
			uint16_t *row = (uint16_t *)j->buf + (y0 + y) * j->w + x0;
			if (v == 0) memset(row, 0, tw * 2);
			else
				for (int x = 0; x < tw; x++) row[x] = v;
		}
	} else {
		uint32_t v = pack(c);
		for (int y = 0; y < th; y++) {
			uint32_t *row = (uint32_t *)j->buf + (y0 + y) * j->w + x0;
			if (v == 0) memset(row, 0, tw * 4);
			else
				for (int x = 0; x < tw; x++) row[x] = v;
		}
	}
}

/* A few pixels crossed by the edge of one part (nearly every edge there is). The colour changes evenly with that
 * part's coverage, so it is worked out twice, without the part and with it, and each pixel lies between the two:
 * whole numbers only. d and c as in tile(). */
static HOT void edge(const job_t *j, int x0, int y0, int tw, int th, uint32_t part, const float *d, float *c)
{
	int f = __builtin_ctz(part);
	float cx = j->rect.x1 + x0 + tw * 0.5f, cy = j->rect.y1 + y0 + th * 0.5f;
	float t[F_N], dR[F_N], dD[F_N];
	eval(j->s, cx + 1, cy, part, t, dR);
	eval(j->s, cx, cy + 1, part, t, dD);
	c[f] = 0;
	px_t p0 = compose(j->s, j->has, c);
	c[f] = 1;
	px_t p1 = compose(j->s, j->has, c);
	const int r0 = (int)(p0.r * 256) + 128, g0 = (int)(p0.g * 256) + 128, b0 = (int)(p0.b * 256) + 128;
	const int r1 = (int)(p1.r - p0.r), g1 = (int)(p1.g - p0.g), b1 = (int)(p1.b - p0.b);
	/* coverage in 1/256 with 8 more bits for the steps */
	const int gx = (int)((dR[f] - d[f]) * -65536), gy = (int)((dD[f] - d[f]) * -65536);
	int row = (int)((0.5f - d[f]) * 65536) + (int)(gx * (0.5f - tw * 0.5f)) + (int)(gy * (0.5f - th * 0.5f));
	for (int y = 0; y < th; y++, row += gy) {
		uint16_t *o = (uint16_t *)j->buf + (y0 + y) * j->w + x0;
		int v = row;
		for (int x = 0; x < tw; x++, v += gx) {
			int k = v >> 8;
			k = k < 0 ? 0 : k > 256 ? 256 : k;
			int r = r0 + r1 * k, g = g0 + g1 * k, b = b0 + b1 * k;
			o[x] = (uint16_t)((r >> 11) << 11 | (g >> 10) << 5 | (b >> 11));
		}
	}
}

/* A square of the image. live: the parts that may cross it (the others' coverage is in c already). Parts whose edge is
 * farther from the centre than the square reaches are settled for the whole square; when none is left the square is
 * one colour, else it is split in four, down to pixels. */
static HOT void tile(const job_t *j, int x0, int y0, int tw, int th, int size, uint32_t live, const float *parent)
{
	float c[F_N], d[F_N];
	memcpy(c, parent, sizeof(c));
	eval(j->s, j->rect.x1 + x0 + tw * 0.5f, j->rect.y1 + y0 + th * 0.5f, live, c, d);
	float reach = size * 0.7072f + 1.5f + j->margin;
	uint32_t still = 0;
	for (uint32_t m = live; m; m &= m - 1) {
		int f = __builtin_ctz(m);
		if (d[f] > reach || d[f] < -reach) {
			c[f] = d[f] < 0 ? 1 : 0;
		} else {
			still |= 1u << f;
		}
	}
	/* outside the white entirely: what is inside it does not matter */
	if (!(still & 1u << F_BODY) && c[F_BODY] == 0) still &= ~INNER;
	if (!still) {
		fill(j, x0, y0, tw, th, compose(j->s, j->has, c));
		return;
	}
	if (size > 4) {
		int h = size / 2;
		for (int y = 0; y < th; y += h)
			for (int x = 0; x < tw; x += h) tile(j, x0 + x, y0 + y, tw - x < h ? tw - x : h, th - y < h ? th - y : h, h, still, c);
		return;
	}
	if (j->opaque && !(still & (still - 1))) {
		edge(j, x0, y0, tw, th, still, d, c);
		return;
	}
	/* A few pixels across, an edge is straight: the distances at the centre and one pixel right and down give each
	 * pixel's by a plane, without working them out again. */
	float cx = j->rect.x1 + x0 + tw * 0.5f, cy = j->rect.y1 + y0 + th * 0.5f;
	float cR[F_N], dR[F_N], cD[F_N], dD[F_N];
	eval(j->s, cx + 1, cy, still, cR, dR);
	eval(j->s, cx, cy + 1, still, cD, dD);
	float d0[F_N], gx[F_N], gy[F_N];
	int idx[F_N], nl = 0;
	for (int f = 0; f < F_N; f++) {
		if (!(still & 1u << f)) continue;
		idx[nl++] = f;
		d0[f] = d[f];
		gx[f] = dR[f] - d[f];
		gy[f] = dD[f] - d[f];
	}
	for (int y = 0; y < th; y++) {
		float oy = y0 + y + 0.5f - (y0 + th * 0.5f);
		for (int x = 0; x < tw; x++) {
			float ox = x0 + x + 0.5f - (x0 + tw * 0.5f);
			for (int i = 0; i < nl; i++) {
				int f = idx[i];
				float v = d0[f] + gx[f] * ox + gy[f] * oy;
				c[f] = cov(v);
			}
			put(j, x0 + x, y0 + y, compose(j->s, j->has, c));
		}
	}
}

HOT void eye_render(const eye_geo_t *g, void *buf, eye_rect_t rect, bool opaque)
{
	int w = rect.x2 - rect.x1 + 1, h = rect.y2 - rect.y1 + 1;
	if (w <= 0 || h <= 0) return;
	prep_t s;
	prepare(g, &s);
	job_t j = {&s, buf, rect, w, opaque, present(&s), g->taper != 0 ? 3 : 0};
	float c[F_N] = {0};
	for (int ty = 0; ty < h; ty += TILE)
		for (int tx = 0; tx < w; tx += TILE) tile(&j, tx, ty, w - tx < TILE ? w - tx : TILE, h - ty < TILE ? h - ty : TILE, TILE, j.has, c);
}

/* A row of tiles in internal RAM. */
static uint16_t strip[TILE * EYE_INPLACE_W];

HOT void eye_render_over(const eye_geo_t *g, uint16_t *img, eye_rect_t rect, eye_rect_t *diff)
{
	int w = rect.x2 - rect.x1 + 1, h = rect.y2 - rect.y1 + 1;
	int dx1 = w, dy1 = h, dx2 = -1, dy2 = -1;
	prep_t s;
	prepare(g, &s);
	job_t j = {&s, strip, rect, w, true, present(&s), g->taper != 0 ? 3 : 0};
	float c[F_N] = {0};
	for (int ty = 0; ty < h; ty += TILE) {
		int th = h - ty < TILE ? h - ty : TILE;
		j.rect.y1 = rect.y1 + ty;
		for (int tx = 0; tx < w; tx += TILE) tile(&j, tx, 0, w - tx < TILE ? w - tx : TILE, th, TILE, j.has, c);
		for (int y = 0; y < th; y++) {
			const uint16_t *n = strip + y * w;
			uint16_t *o = img + (ty + y) * w;
			int a = 0, b = w - 1;
			while (a < w && n[a] == o[a]) a++;
			if (a == w) continue;
			while (n[b] == o[b]) b--;
			memcpy(o + a, n + a, (size_t)(b - a + 1) * 2);
			if (a < dx1) dx1 = a;
			if (b > dx2) dx2 = b;
			if (dy1 == h) dy1 = ty + y;
			dy2 = ty + y;
		}
	}
	*diff = (eye_rect_t){rect.x1 + dx1, rect.y1 + dy1, rect.x1 + dx2, rect.y1 + dy2};
}
