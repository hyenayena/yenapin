/* The home's page of the updates: a pizza box. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ui_int.h"

/* ---------- the home's update page: a pizza box ----------
 * A closed cardboard pizza box turning slowly. A tap asks yena for an update and the box rattles, harder and harder,
 * like a loot box about to open; then its lid flips up: a pizza inside when there is an update (a tap on it installs
 * it), an empty box with a cobweb in a corner when there is none. Without an answer it stays shut. */
static const prop_paint_t BOX_CARD = {0x3A2410, 0xE0AA6C, 0xB97D42, 0x6E4520, 0xF6D6A6};
static const prop_paint_t BOX_INSIDE = {0x3A2410, 0xC99159, 0xA36B36, 0x6E4520, 0xE9C08E};
static const prop_paint_t BOX_PRINT = {0xB8281E, 0xB8281E, 0xB8281E, 0xB8281E, 0xB8281E};
static const prop_paint_t PIZZA_CRUST = {0x4A2508, 0xE8A54B, 0xC77F2A, 0x8A5214, 0xFFE0A8};
static const prop_paint_t PIZZA_CHEESE = {0x8A5200, 0xFFD54A, 0xE8B020, 0xA87810, 0xFFF6C0};
static const prop_paint_t PIZZA_PEP = {0x4A0A08, 0xD8332A, 0xA82018, 0x6E120E, 0xFF9A90};
static const prop_paint_t BOX_WEB = {0xC8D0DA, 0xEEF2F6, 0xC8D0DA, 0x9098A4, 0xFFFFFF};
/* the box at 0.85, its picture from the screen's top edge (the lid open reaches past it) to under the tray, from
 * left of the box to the lid's far corner on the right: (0, 0) of the box at (BOX_OX, BOX_OY) of it */
#define BOX_SCALE 0.85f
#define BOX_PROP_W 316
#define BOX_PROP_H 341
#define BOX_OX 137
#define BOX_OY 219
#define BOX_S 200     /* the tray, square */
#define BOX_WALL 9
#define BOX_H 34      /* the tray's height */
#define BOX_TOP (-8)  /* its rim (y down) */
#define BOX_LID 7     /* the lid's thickness */
#define BOX_FLOOR 5
#define BOX_O 5       /* outlines */
#define BOX_TILT (-0.72f)
#define BOX_YAW (-0.5f)
#define BOX_OPEN (1.95f) /* the lid open: up and a little back (radians) */
#define BOX_MIN_SHAKE 1.4f
#define BOX_WAIT 15.0f   /* no answer by then: it stays shut */
#define BOX_ASK_AGAIN 6.0f /* no answer by then: asked once more (a message lost on a link going down) */
enum { BOX_SHUT, BOX_SHAKING, BOX_OPENING, BOX_OPENED, BOX_CLOSING };
/* parts: the pepperoni and the cobweb are never in the box together, they take turns in one (P_TOPPING); a line
 * of the lettering each */
enum { P_TRAY, P_FLOOR, P_CRUST, P_CHEESE, P_TOPPING, P_LID, P_PRINT1, P_PRINT2 };
static prop_t *box_prop;
static lv_obj_t *box_title, *box_hint;
static lv_timer_t *box_timer;
static int box_state = BOX_SHUT;
static int box_result = -1; /* update_box_t once yena answered */
static char box_ver[24];
static float box_t;          /* seconds in this state */
static float box_lid;        /* the lid's angle, open from shut */
static int64_t box_last_us;
static bool box_asked_again; /* this check asked twice already */
/* the shapes of the contents, shown or taken out (in PSRAM) */
static struct {
	prop_poly_t crust[2], cheese[2], pep[2], web;
} *bx;
static const prop_poly_t box_none;
static float box_floor_y;

static void box_text(const char *title, const char *hint)
{
	if (box_title && strcmp(lv_label_get_text(box_title), title) != 0) lv_label_set_text(box_title, title);
	if (box_hint && strcmp(lv_label_get_text(box_hint), hint) != 0) lv_label_set_text(box_hint, hint);
}

/* the lid, its hinge at the back of the rim, and the words printed on it, a hair above its face */
static void box_place_lid(float open)
{
	float a = (float)M_PI / 2 + open;
	const float hy = BOX_TOP - BOX_LID, hz = -(BOX_S / 2 + 2);
	prop_part_place(box_prop, P_LID, a, 0, 0, hy, hz);
	prop_part_place(box_prop, P_PRINT1, a, 0, 0, hy - 1.2f * sinf(a), hz + 1.2f * cosf(a));
	prop_part_place(box_prop, P_PRINT2, a, 0, 0, hy - 1.2f * sinf(a), hz + 1.2f * cosf(a));
}

static void box_contents(int what)
{
	if (!bx) return;
	bool pizza = what == UPDATE_FOUND, web = what == UPDATE_NONE;
	prop_shape(box_prop, P_CRUST, pizza ? &bx->crust[0] : &box_none, pizza ? &bx->crust[1] : &box_none, NULL);
	prop_shape(box_prop, P_CHEESE, pizza ? &bx->cheese[0] : &box_none, pizza ? &bx->cheese[1] : &box_none, NULL);
	if (web) {
		prop_shape(box_prop, P_TOPPING, &bx->web, &bx->web, NULL);
		prop_paint(box_prop, P_TOPPING, &BOX_WEB);
		prop_part_place(box_prop, P_TOPPING, (float)M_PI / 2, 0, 0, box_floor_y - 1.5f, 0);
		prop_part_depth(box_prop, P_TOPPING, 1.5f);
	} else {
		prop_shape(box_prop, P_TOPPING, pizza ? &bx->pep[0] : &box_none, pizza ? &bx->pep[1] : &box_none, NULL);
		prop_paint(box_prop, P_TOPPING, &PIZZA_PEP);
		prop_part_place(box_prop, P_TOPPING, (float)M_PI / 2, 0, 0, box_floor_y - 11, 0);
		prop_part_depth(box_prop, P_TOPPING, 2);
	}
}

static void box_stop_timer(void)
{
	if (box_timer) lv_timer_delete(box_timer);
	box_timer = NULL;
}

static void box_shut_now(void)
{
	box_stop_timer();
	box_state = BOX_SHUT;
	box_lid = 0;
	if (!box_prop) return;
	box_place_lid(0);
	box_contents(-1);
	prop_wobble(box_prop, 0, 0);
	prop_aim(box_prop, false, 0);
}

/* out of the eased path: past the end a little and back (a lid flung open) */
static float ease_back(float k)
{
	float u = k - 1;
	return 1 + 2.6f * u * u * u + 1.6f * u * u;
}

/* The box's animation, a frame at a time; the timer only runs while something moves. */
static void box_frame(lv_timer_t *t)
{
	(void)t;
	int64_t now = esp_timer_get_time();
	float dt = LV_CLAMP(0.0f, (now - box_last_us) / 1e6f, 0.1f);
	box_last_us = now;
	box_t += dt;
	switch (box_state) {
	case BOX_SHAKING: {
		/* a slow sway, and every so often a hop with the lid lifting off the rim, both growing: smooth curves only (a
		 * shake at 9 a second was three frames a swing, a jerk) */
		float e = box_t, k = LV_MIN(1.0f, e / 2.0f);
		k = k * k * (3 - 2 * k);
		float sway = (0.02f + 0.045f * k) * sinf(e * 2 * (float)M_PI * 1.6f);
		const float HOP = 0.8f, UP = 0.34f; /* a hop each HOP seconds, in the air UP of them */
		float u = fmodf(e + 0.25f, HOP) / UP;
		float hop = u < 1 ? sinf((float)M_PI * u) : 0;
		prop_wobble(box_prop, sway * (1 - 0.5f * hop), -hop * (5 + 11 * k));
		box_lid = hop * hop * (0.05f + 0.16f * k);
		box_place_lid(box_lid);
		if (box_result < 0 && !box_asked_again && e > BOX_ASK_AGAIN) {
			box_asked_again = true;
			app_post(EV_UI_UPDATE_CHECK, 0, NULL);
		}
		if (box_result < 0 && e > BOX_WAIT) box_result = UPDATE_OFFLINE;
		if (box_result >= 0 && e >= BOX_MIN_SHAKE) {
			if (box_result == UPDATE_OFFLINE) {
				box_shut_now();
				box_text("No answer from Yena", "Tap to try again");
				return;
			}
			box_contents(box_result);
			if (box_result == UPDATE_FOUND) {
				char tt[48];
				snprintf(tt, sizeof(tt), "Update %s", box_ver);
				box_text(tt, "Tap the pizza to install");
			} else {
				box_text("Up to date", "Nothing new inside");
			}
			box_state = BOX_OPENING;
			box_t = 0;
		}
		break;
	}
	case BOX_OPENING: {
		float k = LV_MIN(1.0f, box_t / 0.55f);
		box_lid = BOX_OPEN * ease_back(k);
		box_place_lid(box_lid);
		/* a hop as it bursts open, settling */
		prop_wobble(box_prop, 0, -18 * sinf((float)M_PI * LV_MIN(1.0f, box_t / 0.3f)));
		if (k >= 1) {
			prop_wobble(box_prop, 0, 0);
			box_state = BOX_OPENED;
			box_stop_timer();
		}
		break;
	}
	case BOX_CLOSING: {
		float k = LV_MIN(1.0f, box_t / 0.3f);
		box_lid = BOX_OPEN * (1 - k * k);
		box_place_lid(box_lid);
		if (k >= 1) {
			box_shut_now();
			box_text("Updates", "Tap to check");
		}
		break;
	}
	default:
		box_stop_timer();
	}
}

/* the home opens or closes: the box shut again, nothing moving */
void u_box_reset(void)
{
	if (box_state != BOX_SHUT) {
		box_shut_now();
		box_text("Updates", "Tap to check");
	}
}

static void box_go(int state)
{
	box_state = state;
	box_t = 0;
	box_last_us = esp_timer_get_time();
	if (!box_timer) box_timer = lv_timer_create(box_frame, 1000 / 60, NULL);
}

static void box_cb(lv_event_t *e)
{
	(void)e;
	switch (box_state) {
	case BOX_SHUT:
		box_result = -1;
		box_asked_again = false;
		prop_aim(box_prop, true, BOX_YAW);
		box_text("Checking", "");
		box_go(BOX_SHAKING);
		app_post(EV_UI_UPDATE_CHECK, 0, NULL);
		break;
	case BOX_OPENED:
		if (box_result == UPDATE_FOUND) {
			app_post(EV_UI_UPDATE_GO, 0, NULL);
		} else {
			box_contents(box_result); /* stays as it is while it shuts */
			box_go(BOX_CLOSING);
		}
		break;
	default:
		break;
	}
}

void ui_update_box(update_box_t what, const char *ver)
{
	u_lock();
	ESP_LOGI("ui", "box: answer %d in state %d (result %d)", what, box_state, box_result);
	if (box_state == BOX_SHAKING && box_result < 0) {
		box_result = what;
		strlcpy(box_ver, ver ? ver : "", sizeof(box_ver));
	}
	u_unlock();
}

/* The cobweb lying in the back left corner of the floor: threads fanning out of the corner, crossed by three rings;
 * the holes between them are the cells. */
static void box_make_web(prop_poly_t *o)
{
	const float c = -(BOX_S / 2 - BOX_WALL) + 1, R[4] = {0, 28, 50, 74}, w = 2.0f;
	const int NA = 4; /* threads, the walls' two included */
	memset(o, 0, sizeof(*o));
	/* the outside: the corner and the outer ring */
	o->p[o->n++] = (prop_pt_t){c, c};
	for (int i = 0; i < NA; i++) {
		float a = (float)M_PI / 2 * i / (NA - 1);
		o->p[o->n++] = (prop_pt_t){c + R[3] * cosf(a), c + R[3] * sinf(a)};
	}
	o->ends[o->nc++] = o->n;
	/* the cells, each drawn in towards its middle by the thread's width */
	for (int r = 0; r < 3; r++)
		for (int i = 0; i < NA - 1; i++) {
			float a0 = (float)M_PI / 2 * i / (NA - 1), a1 = (float)M_PI / 2 * (i + 1) / (NA - 1);
			prop_pt_t q[4] = {{c + R[r] * cosf(a0), c + R[r] * sinf(a0)}, {c + R[r] * cosf(a1), c + R[r] * sinf(a1)},
				{c + R[r + 1] * cosf(a1), c + R[r + 1] * sinf(a1)}, {c + R[r + 1] * cosf(a0), c + R[r + 1] * sinf(a0)}};
			int n = r == 0 ? 3 : 4;
			prop_pt_t m = {0, 0};
			prop_pt_t pts[4];
			if (r == 0) {
				pts[0] = q[0];
				pts[1] = q[2];
				pts[2] = q[3];
			} else {
				memcpy(pts, q, sizeof(q));
			}
			for (int k = 0; k < n; k++) {
				m.x += pts[k].x / n;
				m.y += pts[k].y / n;
			}
			for (int k = 0; k < n; k++) {
				float dx = m.x - pts[k].x, dy = m.y - pts[k].y, l = sqrtf(dx * dx + dy * dy);
				float s = l > w * 1.5f ? w * 1.5f / l : 0.5f;
				o->p[o->n++] = (prop_pt_t){pts[k].x + dx * s, pts[k].y + dy * s};
			}
			o->ends[o->nc++] = o->n;
		}
}

/* Blocky letters on a 5 x 7 grid, strokes a unit wide, each an outline with its holes (fewer points than a
 * rectangle per stroke): only those the lid needs. Contours end at a NAN x. */
#define LETTER_END {NAN, 0}
static const struct {
	char c;
	prop_pt_t p[16];
} BOX_FONT[] = {
	{'U', {{0, 0}, {1, 0}, {1, 6}, {4, 6}, {4, 0}, {5, 0}, {5, 6}, {4, 7}, {1, 7}, {0, 6}, LETTER_END}},
	{'P', {{0, 0}, {4, 0}, {5, 1}, {5, 3}, {4, 4}, {1, 4}, {1, 7}, {0, 7}, LETTER_END, {1, 1}, {4, 1}, {4, 3}, {1, 3}, LETTER_END}},
	{'D', {{0, 0}, {4, 0}, {5, 1}, {5, 6}, {4, 7}, {0, 7}, LETTER_END, {1, 1}, {4, 1}, {4, 6}, {1, 6}, LETTER_END}},
	{'A', {{0, 1}, {1, 0}, {4, 0}, {5, 1}, {5, 7}, {4, 7}, {4, 4.5f}, {1, 4.5f}, {1, 7}, {0, 7}, LETTER_END, {1, 1}, {4, 1}, {4, 3.5f}, {1, 3.5f}, LETTER_END}},
	{'T', {{0, 0}, {5, 0}, {5, 1}, {3, 1}, {3, 7}, {2, 7}, {2, 1}, {0, 1}, LETTER_END}},
	{'E', {{0, 0}, {5, 0}, {5, 1}, {1, 1}, {1, 3}, {4, 3}, {4, 4}, {1, 4}, {1, 6}, {5, 6}, {5, 7}, {0, 7}, LETTER_END}},
	{'I', {{0, 0}, {5, 0}, {5, 1}, {3, 1}, {3, 6}, {5, 6}, {5, 7}, {0, 7}, {0, 6}, {2, 6}, {2, 1}, {0, 1}, LETTER_END}},
	{'Z', {{0, 0}, {5, 0}, {5, 1}, {1.4f, 6}, {5, 6}, {5, 7}, {0, 7}, {0, 6}, {3.6f, 1}, {0, 1}, LETTER_END}},
};

/* A line of them into o (anew), centred on (cx, top y), a grid unit px wide. */
static void box_line(prop_poly_t *o, const char *text, float cx, float y, float px)
{
	memset(o, 0, sizeof(*o));
	int n = (int)strlen(text);
	float x0 = cx - (n * 6 - 1) * px / 2;
	for (int i = 0; i < n; i++)
		for (size_t f = 0; f < sizeof(BOX_FONT) / sizeof(BOX_FONT[0]); f++) {
			if (BOX_FONT[f].c != text[i]) continue;
			const prop_pt_t *q = BOX_FONT[f].p;
			for (int k = 0; k < 16; k++) {
				if (isnan(q[k].x)) {
					if (o->nc >= PROP_CONTOURS) return;
					o->ends[o->nc++] = o->n;
					/* the letter ends where no contour follows (the rest of the table is zeros) */
					if (k + 1 >= 16 || (q[k + 1].x == 0 && q[k + 1].y == 0)) break;
					continue;
				}
				if (o->n >= PROP_PTS) return;
				o->p[o->n++] = (prop_pt_t){x0 + (i * 6 + q[k].x) * px, y + q[k].y * px};
			}
		}
}

void u_build_update_page(void)
{
	u_upd_page = lv_obj_create(u_home_obj);
	lv_obj_remove_style_all(u_upd_page);
	lv_obj_set_size(u_upd_page, SCR, SCR);
	lv_obj_remove_flag(u_upd_page, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	prop_poly_t *sh = u_shapes3();
	bx = heap_caps_calloc(1, sizeof(*bx), MALLOC_CAP_SPIRAM);
	box_prop = sh && bx ? prop_create(u_upd_page, BOX_PROP_W, BOX_PROP_H, BOX_H) : NULL;
	if (box_prop) {
		/* the shapes: in each part's own plane, laid flat by prop_part_place (their y towards the viewer) */
		prop_poly_t *line = &sh[0], *body = &sh[1], *glint = &sh[2];
		const float S = BOX_S, I = BOX_S - 2 * BOX_WALL, O = BOX_O;
		const float flat = (float)M_PI / 2;
		const float floor_y = BOX_TOP + BOX_H - BOX_FLOOR;
		box_floor_y = floor_y;
		/* the tray: a square ring, as high as the box */
		prop_rrect(line, 0, 0, S + 2 * O, S + 2 * O, 8 + O);
		prop_rrect_hole(line, 0, 0, I - 2 * O, I - 2 * O, 2);
		prop_rrect(body, 0, 0, S, S, 8);
		prop_rrect_hole(body, 0, 0, I, I, 4);
		prop_add_part(box_prop, line, body, NULL, &BOX_CARD);
		prop_part_place(box_prop, P_TRAY, flat, 0, 0, BOX_TOP, 0);
		/* its floor */
		prop_rrect(body, 0, 0, I + 2, I + 2, 4);
		prop_add_part(box_prop, body, body, NULL, &BOX_INSIDE);
		prop_part_place(box_prop, P_FLOOR, flat, 0, 0, floor_y, 0);
		prop_part_depth(box_prop, P_FLOOR, BOX_FLOOR);
		/* the pizza: a crust, the cheese on it, four slices of pepperoni (empty until there is an update) */
		prop_disc(&bx->crust[0], 0, 0, 78 + O);
		prop_disc(&bx->crust[1], 0, 0, 78);
		prop_disc(&bx->cheese[0], 0, 0, 66 + 3);
		prop_disc(&bx->cheese[1], 0, 0, 66);
		/* one more contour each (prop_disc starts a shape over; the slices are apart, so even-odd fills them all) */
		const float px[4] = {-30, 30, -26, 28}, py[4] = {-28, -24, 30, 28};
		for (int i = 0; i < 4; i++) {
			if (!i) {
				prop_disc(&bx->pep[0], px[i], py[i], 13 + 3);
				prop_disc(&bx->pep[1], px[i], py[i], 13);
			} else {
				prop_hole(&bx->pep[0], px[i], py[i], 13 + 3);
				prop_hole(&bx->pep[1], px[i], py[i], 13);
			}
		}
		box_make_web(&bx->web);
		prop_add_part(box_prop, &box_none, &box_none, NULL, &PIZZA_CRUST);
		prop_part_place(box_prop, P_CRUST, flat, 0, 0, floor_y - 7, 0);
		prop_part_depth(box_prop, P_CRUST, 7);
		prop_add_part(box_prop, &box_none, &box_none, NULL, &PIZZA_CHEESE);
		prop_part_place(box_prop, P_CHEESE, flat, 0, 0, floor_y - 9, 0);
		prop_part_depth(box_prop, P_CHEESE, 2);
		prop_add_part(box_prop, &box_none, &box_none, NULL, &PIZZA_PEP); /* the pepperoni or the cobweb */
		/* the lid, from its hinge (y = 0 here) to the front, a little over the tray */
		const float L = S + 4;
		prop_rrect(line, 0, L / 2, L + 2 * O, L + 2 * O, 8 + O);
		prop_rrect(body, 0, L / 2, L, L, 8);
		prop_rrect(glint, -30, 20, 100, 7, 3.5f); /* along the back, clear of the words */
		prop_add_part(box_prop, line, body, glint, &BOX_CARD);
		prop_part_depth(box_prop, P_LID, BOX_LID);
		/* printed on it, reading from the hinge towards the front: a line a part */
		const float U = 4.6f, GAP = 10, top = L / 2 + 4 - (14 * U + GAP) / 2;
		box_line(body, "UPDATE", 0, top, U);
		prop_add_part(box_prop, body, body, NULL, &BOX_PRINT);
		prop_part_depth(box_prop, P_PRINT1, 1);
		box_line(body, "PIZZA", 0, top + 7 * U + GAP, U);
		prop_add_part(box_prop, body, body, NULL, &BOX_PRINT);
		prop_part_depth(box_prop, P_PRINT2, 1);
		box_contents(-1);
		box_place_lid(0);
		prop_tilt(box_prop, BOX_TILT);
		prop_scale(box_prop, BOX_SCALE);
		prop_origin(box_prop, BOX_OX, BOX_OY);
		prop_spin(box_prop, 0.55f);
		lv_obj_t *o = prop_obj(box_prop);
		lv_obj_set_pos(o, SCR / 2 - BOX_OX, (SCR / 2 - 14) - BOX_OY);
		lv_obj_add_event_cb(o, box_cb, LV_EVENT_CLICKED, NULL);
	}
	box_title = u_label(u_upd_page, "Updates", u_f_title, C_TEXT, 0);
	lv_obj_align(box_title, LV_ALIGN_TOP_MID, 0, 350);
	box_hint = u_label(u_upd_page, "Tap to check", u_f_small, C_DIM, 0);
	lv_obj_align(box_hint, LV_ALIGN_TOP_MID, 0, 390);
	u_set_pan(u_pan);
}
