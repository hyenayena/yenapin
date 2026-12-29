/* Asks: tool permissions and questions. */
#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "ui_int.h"

static struct {
	char id[64];
	lv_obj_t *overlay;
	cJSON *qs;
	cJSON *answers;
	int idx;
	lv_obj_t *opts[4];
	int opt_count;
	bool multi;
} ask;

static void ask_destroy(void)
{
	if (ask.overlay) lv_obj_delete_async(ask.overlay);
	ask.overlay = NULL;
	cJSON_Delete(ask.qs);
	cJSON_Delete(ask.answers);
	ask.qs = NULL;
	ask.answers = NULL;
	ask.id[0] = 0;
	eyes_layout(u_want_layout());
}

static void ask_send(const char *kind, cJSON *answers)
{
	cJSON *j = cJSON_CreateObject();
	cJSON_AddStringToObject(j, "t", "answer");
	cJSON_AddStringToObject(j, "id", ask.id);
	cJSON_AddStringToObject(j, "k", kind);
	if (answers) cJSON_AddItemToObject(j, "a", answers);
	app_post(EV_UI_ANSWER, 0, j);
}

static lv_obj_t *ask_overlay(void)
{
	lv_obj_t *o = lv_obj_create(lv_layer_top());
	lv_obj_set_size(o, SCR, SCR);
	lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_bg_color(o, lv_color_hex(C_BG), 0);
	lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
	lv_obj_set_style_border_color(o, lv_color_hex(C_ACCENT), 0);
	lv_obj_set_style_border_width(o, 3, 0);
	lv_obj_set_style_text_color(o, lv_color_hex(C_TEXT), 0);
	lv_obj_set_style_pad_all(o, 0, 0);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
	eyes_layout(EYES_MINI);
	return o;
}

static void tool_cb(lv_event_t *e)
{
	bool allow = (int)(intptr_t)lv_event_get_user_data(e) == 1;
	ask_send(allow ? "allow" : "deny", NULL);
	ask_destroy();
}

void ui_ask_tool(const char *id, const char *tool, const char *summary, const char *detail)
{
	u_lock();
	ask_destroy();
	strlcpy(ask.id, id, sizeof(ask.id));
	ask.overlay = ask_overlay();
	lv_obj_t *h = u_label(ask.overlay, "Allow?", u_f_small, C_ACCENT, 0);
	lv_obj_align(h, LV_ALIGN_TOP_MID, 0, 54);
	lv_obj_t *t = u_label(ask.overlay, tool, u_f_title, C_TEXT, 300);
	lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 78);

	lv_obj_t *box = lv_obj_create(ask.overlay);
	lv_obj_remove_style_all(box);
	lv_obj_set_size(box, 360, 186);
	lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 122);
	lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(box, 8, 0);
	lv_obj_set_scrollbar_mode(box, LV_SCROLLBAR_MODE_OFF);
	if (summary && summary[0]) {
		lv_obj_t *s = u_label(box, summary, u_f_body, C_TEXT, 360);
		lv_obj_set_style_text_align(s, LV_TEXT_ALIGN_LEFT, 0);
	}
	if (detail && detail[0]) {
		lv_obj_t *d = u_label(box, detail, u_f_small, C_DIM, 360);
		lv_obj_set_style_text_align(d, LV_TEXT_ALIGN_LEFT, 0);
	}

	lv_obj_t *deny = u_button(ask.overlay, "Deny", 144, 72, C_FAINT, C_BAD);
	lv_obj_align(deny, LV_ALIGN_TOP_MID, -78, 316);
	lv_obj_add_event_cb(deny, tool_cb, LV_EVENT_CLICKED, (void *)(intptr_t)0);
	lv_obj_t *allow = u_button(ask.overlay, "Allow", 144, 72, C_OK, C_BG);
	lv_obj_align(allow, LV_ALIGN_TOP_MID, 78, 316);
	lv_obj_add_event_cb(allow, tool_cb, LV_EVENT_CLICKED, (void *)(intptr_t)1);
	u_unlock();
	ui_wake();
}

static void question_render(void);

static void question_answer(const char *answer)
{
	const cJSON *q = cJSON_GetArrayItem(ask.qs, ask.idx);
	const cJSON *text = cJSON_GetObjectItemCaseSensitive(q, "q");
	cJSON_AddStringToObject(ask.answers, cJSON_IsString(text) ? text->valuestring : "", answer);
	ask.idx++;
	if (ask.idx >= cJSON_GetArraySize(ask.qs)) {
		cJSON *a = ask.answers;
		ask.answers = NULL;
		ask_send("answers", a);
		ask_destroy();
	} else {
		question_render();
	}
}

static void option_cb(lv_event_t *e)
{
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	if (ask.multi) return;
	const cJSON *q = cJSON_GetArrayItem(ask.qs, ask.idx);
	const cJSON *o = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(q, "o"), i);
	const cJSON *l = cJSON_GetObjectItemCaseSensitive(o, "l");
	question_answer(cJSON_IsString(l) ? l->valuestring : "");
}

static void multi_done_cb(lv_event_t *e)
{
	const cJSON *q = cJSON_GetArrayItem(ask.qs, ask.idx);
	const cJSON *opts = cJSON_GetObjectItemCaseSensitive(q, "o");
	char buf[512] = "";
	for (int i = 0; i < ask.opt_count; i++) {
		if (!lv_obj_has_state(ask.opts[i], LV_STATE_CHECKED)) continue;
		const cJSON *l = cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(opts, i), "l");
		if (!cJSON_IsString(l)) continue;
		if (buf[0]) strlcat(buf, ", ", sizeof(buf));
		strlcat(buf, l->valuestring, sizeof(buf));
	}
	if (buf[0]) question_answer(buf);
}

static void other_cb(lv_event_t *e)
{
	lv_obj_add_flag(ask.overlay, LV_OBJ_FLAG_HIDDEN);
	eyes_layout(u_want_layout());
	app_post(EV_UI_COMPOSE, 1, NULL);
}

static void dismiss_cb(lv_event_t *e)
{
	ask_send("deny", NULL);
	ask_destroy();
}

static void question_render(void)
{
	if (ask.overlay) lv_obj_delete_async(ask.overlay);
	ask.overlay = ask_overlay();
	const cJSON *q = cJSON_GetArrayItem(ask.qs, ask.idx);
	const cJSON *h = cJSON_GetObjectItemCaseSensitive(q, "h");
	const cJSON *text = cJSON_GetObjectItemCaseSensitive(q, "q");
	const cJSON *opts = cJSON_GetObjectItemCaseSensitive(q, "o");
	ask.multi = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(q, "m"));
	int total = cJSON_GetArraySize(ask.qs);

	lv_obj_t *col = lv_obj_create(ask.overlay);
	lv_obj_remove_style_all(col);
	lv_obj_set_size(col, SCR, SCR);
	lv_obj_center(col);
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_top(col, 56, 0);
	lv_obj_set_style_pad_bottom(col, 90, 0);
	lv_obj_set_style_pad_row(col, 10, 0);
	lv_obj_set_scrollbar_mode(col, LV_SCROLLBAR_MODE_OFF);

	char head[64];
	if (total > 1) snprintf(head, sizeof(head), "%s  %d/%d", cJSON_IsString(h) ? h->valuestring : "Question", ask.idx + 1, total);
	else snprintf(head, sizeof(head), "%s", cJSON_IsString(h) ? h->valuestring : "Question");
	u_label(col, head, u_f_small, C_ACCENT, 300);
	lv_obj_t *qt = u_label(col, cJSON_IsString(text) ? text->valuestring : "", u_f_body, C_TEXT, 330);
	lv_obj_set_style_pad_bottom(qt, 6, 0);

	ask.opt_count = 0;
	const cJSON *o;
	cJSON_ArrayForEach(o, opts)
	{
		if (ask.opt_count >= 4) break;
		const cJSON *l = cJSON_GetObjectItemCaseSensitive(o, "l");
		const cJSON *d = cJSON_GetObjectItemCaseSensitive(o, "d");
		lv_obj_t *b = lv_button_create(col);
		lv_obj_set_size(b, 330, LV_SIZE_CONTENT);
		lv_obj_set_style_radius(b, 18, 0);
		lv_obj_set_style_pad_ver(b, 12, 0);
		lv_obj_set_style_bg_color(b, lv_color_hex(C_FAINT), 0);
		lv_obj_set_style_bg_color(b, lv_color_hex(C_ACCENT), LV_STATE_PRESSED);
		lv_obj_set_style_bg_color(b, lv_color_hex(C_USER), LV_STATE_CHECKED);
		lv_obj_set_style_border_color(b, lv_color_hex(C_ACCENT), LV_STATE_CHECKED);
		lv_obj_set_style_border_width(b, 2, LV_STATE_CHECKED);
		lv_obj_set_style_shadow_width(b, 0, 0);
		lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
		if (ask.multi) lv_obj_add_flag(b, LV_OBJ_FLAG_CHECKABLE);
		u_label(b, cJSON_IsString(l) ? l->valuestring : "", u_f_body, C_TEXT, 300);
		if (cJSON_IsString(d) && d->valuestring[0]) u_label(b, d->valuestring, u_f_small, C_DIM, 300);
		lv_obj_add_event_cb(b, option_cb, LV_EVENT_CLICKED, (void *)(intptr_t)ask.opt_count);
		ask.opts[ask.opt_count++] = b;
	}
	if (ask.multi) {
		lv_obj_t *done = u_button(col, "Done", 200, 56, C_ACCENT, C_BG);
		lv_obj_add_event_cb(done, multi_done_cb, LV_EVENT_CLICKED, NULL);
	}
	if (u_voice_on) {
		u_label(col, "Or hold the lower key and say it", u_f_small, C_DIM, 300);
	} else {
		lv_obj_t *other = u_button(col, LV_SYMBOL_KEYBOARD "  Other", 200, 52, C_BG, C_DIM);
		lv_obj_add_event_cb(other, other_cb, LV_EVENT_CLICKED, NULL);
	}
	lv_obj_t *skip = u_button(col, "Dismiss", 160, 48, C_BG, C_DIM);
	lv_obj_add_event_cb(skip, dismiss_cb, LV_EVENT_CLICKED, NULL);
}

void ui_ask_question(const char *id, const cJSON *questions)
{
	u_lock();
	ask_destroy();
	strlcpy(ask.id, id, sizeof(ask.id));
	ask.qs = cJSON_Duplicate(questions, true);
	ask.answers = cJSON_CreateObject();
	ask.idx = 0;
	if (!ask.qs || cJSON_GetArraySize(ask.qs) == 0) {
		ask_destroy();
		u_unlock();
		return;
	}
	question_render();
	u_unlock();
	ui_wake();
}

void ui_ask_other(const char *text)
{
	u_lock();
	if (ask.overlay && ask.qs) {
		lv_obj_remove_flag(ask.overlay, LV_OBJ_FLAG_HIDDEN);
		eyes_layout(EYES_MINI);
		if (text && text[0]) question_answer(text);
	}
	u_unlock();
}

void ui_ask_resume(void)
{
	u_lock();
	if (ask.overlay) {
		lv_obj_remove_flag(ask.overlay, LV_OBJ_FLAG_HIDDEN);
		eyes_layout(EYES_MINI);
	}
	u_unlock();
}

void ui_ask_close(const char *id)
{
	u_lock();
	if (ask.id[0] && (!id || strcmp(ask.id, id) == 0)) ask_destroy();
	u_unlock();
}

/* An open ask is on the screen (not put aside for the keyboard). */
bool u_ask_shown(void) { return ask.overlay && !lv_obj_has_flag(ask.overlay, LV_OBJ_FLAG_HIDDEN); }

bool ui_ask_open(void) { return ask.id[0] != 0; }
bool ui_ask_is_question(void) { return ask.id[0] != 0 && ask.qs != NULL; }
