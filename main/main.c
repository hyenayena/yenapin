#include <ctype.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_app_desc.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_sleep.h"
#include "esp_wifi.h"
#include "cJSON.h"
#include "lvgl.h"
#include "app.h"
#include "store.h"
#include "proto.h"
#include "wifi.h"
#include "link.h"
#include "ota.h"
#include "ui.h"
#include "eyes.h"
#include "power.h"
#include "plog.h"
#include "audio.h"
#include "talk_key.h"

static const char *TAG = "app";

typedef enum {
	S_BOOT,
	S_WIFI_LIST,
	S_WIFI_JOIN,
	S_TEXT,
	S_LINK,
	S_PAIRING,
	S_CHAT,
	S_MENU,
	S_OTA,
	S_EYES,
} screen_t;

#define ASK_MAX 8

static QueueHandle_t queue;
static screen_t screen = S_BOOT;
static char server[128];
RTC_DATA_ATTR static bool slept_fade; /* how it fell asleep: it wakes the same way */
static char pending_ssid[33];
static char *draft;
static char pair_code[PROTO_CODE_LEN + 1];
static bool online = false;
static chat_state_t chat_state = CHAT_NONE;
static int brightness;
static int screen_off; /* seconds */
static int fps;
static cJSON *asks[ASK_MAX];
static int ask_count = 0;
static bool ask_shown = false;
static struct {
	char ver[32];
	char url[160];
	char sha[65];
	size_t size;
	bool box;      /* asked by the pizza box: its answer goes to ui_update_box */
	bool box_wait; /* the box asked while yena was not connected (just woken, reconnecting): asked once it is */
} update;
static esp_timer_handle_t retry_timer;
static bool joining = false; /* a picked network is being joined (pending_ssid) */
static bool have_net = false; /* a network is remembered: Wi-Fi keeps looking for it while it is not up */
static bool sleep_wanted = false; /* the screen went dark; the pin sleeps as soon as nothing keeps it up */

#define EMPTY_SHOW_MS 2500
#define OTA_FAIL_SHOW_MS 4000
/* An update downloads: the pin takes no input and runs nothing else; it ends in a restart, failed or not. */
static bool updating = false;

/* ---------- talking: state ---------- */

/* What yena can do about voice (its `voice` message), kept over restarts so a woken pin shows the right chat at once. */
typedef enum {
	VOICE_NONE, /* no voice module: the chat is written on the keyboard */
	VOICE_ON,   /* the chat is only the eyes */
	VOICE_OFF,  /* there is a module, but it cannot work now (voice_why): still only the eyes */
} voice_t;
static voice_t voice;
static char voice_why[164];
static bool voice_told; /* on this connection; a yena that cannot do voice sends no `voice` */
static int volume;

static struct {
	bool held;       /* the lower key is down for a recording */
	bool recording;  /* until the recording is all sent */
	bool drop;       /* a tap: the recording is not wanted */
	int found;       /* what the press found of the speech (SPEECH_*) */
	bool next;       /* the key went down again before the last recording was all sent, and is still down */
	uint32_t no;     /* the number of the recording; yena's `heard` carries it */
	bool waited;     /* the press came while yena turned the one before into text */
	bool answer;     /* for the open question, not for the chat */
	bool hearing;    /* yena turns the recording into text */
	bool turn;       /* the chat works on what was said */
	bool speaking;
	int64_t since;   /* the last step of all that, µs */
	int64_t news;    /* the last message from yena */
	int64_t down_at;
	int64_t cut_at;  /* the last press that silenced a speech */
} talk;

/* A shorter press is a tap: it silences the speech, or stops the answer being written. */
#define TAP_US (300 * 1000)
/* Presses that follow one that silenced a speech this fast only mean the same: they do not stop the work too. */
#define SAME_US (500 * 1000)
/* An answer that takes longer no longer keeps the screen on; the pin stays up, dark, and lights up when it speaks. */
#define TALK_LIT_US (3LL * 60 * 1000000)
/* Without a message from yena for this long (an ask nobody answers, say) the answer is no longer waited for. */
#define TALK_WAIT_US (30LL * 60 * 1000000)

char *app_strdup(const char *s)
{
	if (!s) return NULL;
	size_t n = strlen(s) + 1;
	char *d = malloc(n);
	if (d) memcpy(d, s, n);
	return d;
}

/* The queue keeps room for the interface. Its task (on its own core) holds the display lock while it posts, and
 * this task takes that lock for every ui_* call: when yena's messages filled the queue (a burst of emotions on
 * connecting), a tap waited for room that only this task could make, this task waited for the lock, and after a
 * second the tap was dropped (the update box got no answer). So the interface never waits (the reserve is its),
 * and everyone else waits while the queue is nearly full. */
#define QUEUE_LEN 48
#define QUEUE_RESERVE 12

void app_post(app_event_type_t type, int i, void *data)
{
	app_event_t ev = {.type = type, .i = i, .data = data};
	bool ui = xPortGetCoreID() == CORE_UI;
	if (!ui)
		for (int w = 0; w < 500 && uxQueueSpacesAvailable(queue) <= QUEUE_RESERVE; w++) vTaskDelay(pdMS_TO_TICKS(10));
	if (xQueueSend(queue, &ev, ui ? 0 : pdMS_TO_TICKS(1000)) != pdTRUE) {
		ESP_LOGW(TAG, "event queue full, dropped %d", type);
		if (type == EV_LINK_MSG || type == EV_UI_ANSWER) cJSON_Delete(data);
		else free(data);
	}
}

static void retry_cb(void *arg) { app_post(EV_UI_MENU, MENU_RETRY, NULL); }

static const char *fw(void) { return esp_app_get_description()->version; }

static void send_simple(const char *type)
{
	cJSON *j = cJSON_CreateObject();
	cJSON_AddStringToObject(j, "t", type);
	if (!link_send(j)) ESP_LOGW(TAG, "%s: not sent", type);
	cJSON_Delete(j);
}

static const char *jstr(const cJSON *j, const char *key)
{
	const cJSON *v = cJSON_GetObjectItemCaseSensitive(j, key);
	return cJSON_IsString(v) ? v->valuestring : "";
}

/* The last part of the transfer under way: lines logged while it runs wait for the next one. */
static uint32_t logs_upto;

static void send_log_part(void)
{
	cJSON *p = plog_part(logs_upto);
	if (!p) return;
	if (!link_send(p)) ESP_LOGW(TAG, "logs: not sent");
	cJSON_Delete(p);
}

/* The download is appended to the server address: only yena's own path, so it cannot point at another host ("@evil"). */
static bool fw_path_ok(const char *p)
{
	static const char prefix[] = "/pin/fw/";
	if (strncmp(p, prefix, sizeof(prefix) - 1) != 0 || strlen(p) != sizeof(prefix) - 1 + 32) return false;
	for (const char *c = p + sizeof(prefix) - 1; *c; c++)
		if (!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'f'))) return false;
	return true;
}

/* ---------- talking ---------- */

static void send_rec(bool on, bool cancel)
{
	cJSON *j = cJSON_CreateObject();
	cJSON_AddStringToObject(j, "t", "rec");
	cJSON_AddBoolToObject(j, "on", on);
	if (on) cJSON_AddNumberToObject(j, "n", talk.no);
	if (on && talk.answer) cJSON_AddTrueToObject(j, "answer");
	if (cancel) cJSON_AddTrueToObject(j, "cancel");
	if (!link_send(j)) ESP_LOGW(TAG, "rec: not sent");
	cJSON_Delete(j);
}

/* The eyes and the screen follow the talk; after every event. */
static void show_talk(void)
{
	int64_t now = esp_timer_get_time();
	bool lit = now - talk.since <= TALK_LIT_US;
	if (!lit) talk.hearing = false;
	if (now - (talk.news > talk.since ? talk.news : talk.since) > TALK_WAIT_US) talk.turn = false;
	bool waits = talk.hearing || talk.turn;
	ui_mood(talk.held ? "listening" : talk.speaking ? "speaking" : waits || (voice != VOICE_NONE && online && chat_state == CHAT_RUNNING) ? "thinking" : NULL);
	ui_busy(talk.held || talk.speaking || (waits && lit));
}

static bool talking(void) { return talk.held || talk.recording || talk.speaking || talk.hearing || talk.turn; }

static void end_talk(void)
{
	if (talk.recording) audio_rec_stop(true);
	audio_hush();
	talk.held = talk.next = talk.hearing = talk.turn = false;
	talk.drop = true;
}

static void set_voice(voice_t v, const char *why)
{
	strlcpy(voice_why, why, sizeof(voice_why));
	if (v == voice) return;
	if ((v == VOICE_NONE) != (voice == VOICE_NONE)) store_set_i32("voice", v != VOICE_NONE);
	voice = v;
	ui_voice(v != VOICE_NONE);
	if (v != VOICE_ON) end_talk();
}

static void show_main(void);

/* Why the key cannot be used now; NULL when it can, "" when there is nothing to say. */
static const char *talk_blocked(void)
{
	if (screen != S_CHAT && screen != S_LINK && screen != S_WIFI_JOIN && screen != S_MENU && screen != S_EYES) return ""; /* something is being set up */
	if (!online) return "Not connected to Yena yet";
	if (voice != VOICE_ON) return voice == VOICE_NONE ? "To talk, install the voice module in Yena" : voice_why;
	if (ui_ask_open() && !ui_ask_is_question()) return "Allow or deny first";
	return NULL;
}

/* The key is down: the microphone first, then all that may take a while (the screen, the network). */
static void talk_start(void)
{
	talk.next = false;
	talk.answer = ui_ask_open();
	talk.held = talk.recording = true;
	talk.drop = false;
	talk.waited = talk.hearing;
	talk.hearing = false;
	talk.since = esp_timer_get_time();
	talk.no = talk.no % 1000000 + 1;
	int found = audio_rec_start();
	if (found > talk.found) talk.found = found;
	show_talk();
	ui_wake();
	if (screen == S_MENU || screen == S_EYES) show_main();
	send_rec(true, false); /* stops the speech on yena's side too */
	audio_rec_send();
}

/* found: what the press found of the speech; one that sounded is silent by now. */
static void talk_down(int found)
{
	bool cut = found == SPEECH_SOUNDS;
	talk.down_at = esp_timer_get_time();
	if (talk.cut_at && talk.down_at - talk.cut_at < SAME_US) found = SPEECH_SOUNDS;
	if (found == SPEECH_SOUNDS) talk.cut_at = talk.down_at;
	if (!talk.recording || found > talk.found) talk.found = found; /* a tap that still ends did not find less */
	const char *why = talk_blocked();
	if (!why && !talk.recording) return talk_start();
	if (cut && online) send_simple("hush"); /* the rest is not wanted, whatever else the press can do */
	if (!why) {
		talk.next = true; /* the last recording still goes out */
		return;
	}
	ui_wake();
	if (screen == S_MENU || screen == S_EYES) show_main();
	if (why[0]) ui_toast(why);
}

static void talk_up(void)
{
	talk.next = false;
	if (!talk.held) return;
	talk.held = false;
	talk.drop = talk.drop || esp_timer_get_time() - talk.down_at < TAP_US;
	if (!talk.drop) talk.hearing = true;
	talk.since = esp_timer_get_time();
	audio_rec_stop(talk.drop);
}

/* All of the recording is sent (EV_REC_DONE); also at its longest, with the key still held. */
static void rec_done(bool failed)
{
	bool tap = talk.drop && !talk.held;
	if (talk.held) {
		talk.held = false;
		talk.hearing = !failed;
	}
	talk.recording = false;
	if (!online) {
		talk.hearing = false;
		return;
	}
	if (!talk.drop && !failed) audio_expect(talk.no);
	send_rec(false, talk.drop || failed);
	if (failed) {
		talk.hearing = false;
		ui_toast("The microphone does not work");
	} else if (tap && talk.found != SPEECH_SOUNDS && !talk.next) {
		if ((chat_state == CHAT_RUNNING || talk.waited) && !talk.answer) {
			send_simple("stop");
			ui_toast("Stopped");
		} else if (talk.found == SPEECH_NONE) ui_toast("Hold the key while you speak");
	}
	if (talk.next) {
		if (talk_blocked()) talk.next = false;
		else talk_start();
	}
}

/* no: the recording it is of, 0 when yena does not say. */
static void on_heard(const char *text, uint32_t no)
{
	if (no && no != talk.no) {
		/* the one before: it went to the chat while the key was down again */
		if (text[0]) talk.turn = true;
		return;
	}
	if (!talk.hearing) return;
	talk.hearing = false;
	talk.since = esp_timer_get_time();
	if (!text[0]) {
		if (!talk.drop) ui_toast("Nothing was heard");
	} else if (talk.answer) {
		if (ui_ask_is_question()) ui_ask_other(text);
	} else talk.turn = true;
}

/* ---------- screens ---------- */

static void show_wifi_list(void)
{
	screen = S_WIFI_LIST;
	ui_wifi_list(NULL);
	wifi_scan();
}

static void show_chat(void)
{
	screen = S_CHAT;
	ui_chat_state(chat_state, NULL, online);
	ui_chat_show();
}

static void show_link(void)
{
	screen = S_LINK;
	ui_connect(HOME_YENA, false);
}

static void show_main(void)
{
	if (!wifi_is_up()) {
		screen = S_WIFI_JOIN;
		ui_connect(HOME_WIFI, false);
	} else if (!server[0]) {
		screen = S_TEXT;
		ui_text(TEXT_SERVER, "Yena server address", "https://", false);
	} else if (online) {
		show_chat();
	} else if (pair_code[0] && link_pairing(NULL)) {
		screen = S_PAIRING;
		ui_connect(HOME_YENA, false);
	} else {
		show_link();
	}
}

static void show_next_ask(void)
{
	if (ask_shown || ask_count == 0) return;
	cJSON *a = asks[0];
	const char *id = jstr(a, "id");
	if (strcmp(jstr(a, "k"), "tool") == 0) {
		ui_ask_tool(id, jstr(a, "tool"), jstr(a, "x"), jstr(a, "d"));
	} else {
		ui_ask_question(id, cJSON_GetObjectItemCaseSensitive(a, "qs"));
	}
	ask_shown = true;
}

static void drop_ask(const char *id)
{
	for (int i = 0; i < ask_count; i++) {
		if (strcmp(jstr(asks[i], "id"), id) != 0) continue;
		if (i == 0 && ask_shown) {
			ui_ask_close(id);
			ask_shown = false;
		}
		cJSON_Delete(asks[i]);
		memmove(&asks[i], &asks[i + 1], sizeof(cJSON *) * (ask_count - i - 1));
		ask_count--;
		break;
	}
	show_next_ask();
}

static void drop_all_asks(void)
{
	if (ask_shown) ui_ask_close(NULL);
	ask_shown = false;
	for (int i = 0; i < ask_count; i++) cJSON_Delete(asks[i]);
	ask_count = 0;
}

/* ---------- server address ---------- */

static bool normalize_server(const char *in, char *out, size_t len)
{
	if (!in) return false;
	while (*in && isspace((unsigned char)*in)) in++;
	char buf[128];
	strlcpy(buf, in, sizeof(buf));
	size_t n = strlen(buf);
	while (n > 0 && (isspace((unsigned char)buf[n - 1]) || buf[n - 1] == '/')) buf[--n] = 0;
	const char *host = buf;
	if (strncmp(buf, "https://", 8) == 0) host = buf + 8;
	else if (strncmp(buf, "http://", 7) == 0) host = buf + 7;
	if (!host[0] || strchr(host, '/') || strchr(host, ' ')) return false;
	if (host == buf) snprintf(out, len, "https://%s", buf);
	else strlcpy(out, buf, len);
	return true;
}

static void connect_server(void)
{
	online = false;
	drop_all_asks();
	link_start(server);
}

/* ---------- sleep ---------- */

/* Idle: nothing is kept running. No Wi-Fi, no connection to yena, the panel and the touch asleep; only the top button
 * (PWR) wakes the pin, which then starts again and joins Wi-Fi and yena in the background behind its eyes. */
static void maybe_sleep(void)
{
	if (!ui_dark()) {
		sleep_wanted = false; /* woken meanwhile */
		return;
	}
	/* An update downloads or waits for yena to confirm it (a restart before that rolls it back); a talk is under way:
	 * these keep the pin up, dark, until they end. (A pairing code keeps the screen lit for as long as it lives: ui.c;
	 * when it goes dark after that, nobody is typing the code any more.) */
	if (screen == S_OTA || ota_running() || ota_pending() || talking()) return;
	ESP_LOGI(TAG, "idle: sleeping");
	link_stop();
	slept_fade = ui_slept_fade();
	power_sleep();
}

/* The battery is at its cutoff without USB power: a sad face and the battery for a moment, then the power goes off;
 * every press of the button shows them again until the pin is plugged in. */
static void go_empty(const battery_t *b)
{
	ESP_LOGW(TAG, "battery empty: %d %%, %d mV", b->percent, b->mv);
	link_stop();
	ui_empty(b->percent);
	vTaskDelay(pdMS_TO_TICKS(EMPTY_SHOW_MS));
	power_off();
}

/* ---------- link messages ---------- */

static void on_message(cJSON *j)
{
	talk.news = esp_timer_get_time();
	const char *t = jstr(j, "t");
	if (strcmp(t, "voice") == 0) {
		const char *m = jstr(j, "mode");
		voice_told = true;
		set_voice(strcmp(m, "on") == 0 ? VOICE_ON : strcmp(m, "off") == 0 ? VOICE_OFF : VOICE_NONE, jstr(j, "why"));
	} else if (strcmp(t, "heard") == 0) {
		const cJSON *no = cJSON_GetObjectItemCaseSensitive(j, "n");
		on_heard(jstr(j, "x"), cJSON_IsNumber(no) ? (uint32_t)no->valuedouble : 0);
	} else if (strcmp(t, "ready") == 0) {
		const cJSON *dbg = cJSON_GetObjectItemCaseSensitive(j, "debug");
		if (cJSON_IsBool(dbg)) app_post(EV_UI_DEBUG, cJSON_IsTrue(dbg), NULL);
		if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "logs"))) {
			logs_upto = plog_cut();
			send_log_part();
		}
	} else if (strcmp(t, "logs-ok") == 0) {
		const cJSON *id = cJSON_GetObjectItemCaseSensitive(j, "id");
		if (cJSON_IsNumber(id) && id->valuedouble > 0) {
			plog_ack((uint32_t)id->valuedouble);
			send_log_part();
		}
	} else if (strcmp(t, "chat") == 0) {
		const char *st = jstr(j, "state");
		chat_state_t was = chat_state;
		chat_state = strcmp(st, "running") == 0 ? CHAT_RUNNING : strcmp(st, "idle") == 0 ? CHAT_IDLE : CHAT_NONE;
		if (was == CHAT_RUNNING && chat_state != CHAT_RUNNING) talk.turn = false;
		const cJSON *title = cJSON_GetObjectItemCaseSensitive(j, "title");
		ui_chat_state(chat_state, cJSON_IsString(title) ? title->valuestring : NULL, online);
	} else if (strcmp(t, "history") == 0) {
		/* it comes before the chat, or never */
		if (!voice_told) set_voice(VOICE_NONE, "");
		ui_chat_clear();
		const cJSON *it;
		cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(j, "items"))
		{
			ui_chat_add(strcmp(jstr(it, "r"), "u") == 0, jstr(it, "x"));
		}
	} else if (strcmp(t, "msg") == 0) {
		ui_chat_add(strcmp(jstr(j, "r"), "u") == 0, jstr(j, "x"));
	} else if (strcmp(t, "delta") == 0) {
		ui_chat_delta(jstr(j, "x"));
	} else if (strcmp(t, "act") == 0) {
		ui_chat_activity(jstr(j, "x"));
	} else if (strcmp(t, "ask") == 0) {
		if (ask_count < ASK_MAX && jstr(j, "id")[0]) {
			asks[ask_count++] = cJSON_Duplicate(j, true);
			show_next_ask();
		}
	} else if (strcmp(t, "asked") == 0) {
		drop_ask(jstr(j, "id"));
	} else if (strcmp(t, "err") == 0) {
		ESP_LOGI(TAG, "%s", jstr(j, "x"));
		/* the reason came: the empty `heard` after it adds nothing */
		if (talk.hearing) talk.drop = true;
		ui_toast(jstr(j, "x"));
	} else if (strcmp(t, "emotion") == 0) {
		/* An emotion from Yena's editor (new or changed); the one chosen on the pin keeps playing. */
		ui_eyes_define(cJSON_GetObjectItemCaseSensitive(j, "e"));
	} else if (strcmp(t, "emotions") == 0) {
		ui_eyes_keep(cJSON_GetObjectItemCaseSensitive(j, "names"));
		char em[EYES_NAME + 1];
		if (store_get_str("emote", em, sizeof(em))) ui_eyes_play(em);
		if (screen == S_EYES) ui_emotions();
	} else if (strcmp(t, "emote") == 0) {
		ui_eyes_play(jstr(j, "name"));
	} else if (strcmp(t, "update") == 0) {
		const char *ver = jstr(j, "ver");
		ESP_LOGI(TAG, "box: update message, ver '%s', mine %s, asked by the box %d", ver, fw(), update.box);
		const cJSON *size = cJSON_GetObjectItemCaseSensitive(j, "size");
		if (!ver[0] || strcmp(ver, fw()) == 0 || !cJSON_IsNumber(size) || !fw_path_ok(jstr(j, "url"))) {
			update.ver[0] = 0;
			if (update.box) ui_update_box(UPDATE_NONE, NULL);
		} else {
			strlcpy(update.ver, ver, sizeof(update.ver));
			strlcpy(update.url, jstr(j, "url"), sizeof(update.url));
			strlcpy(update.sha, jstr(j, "sha"), sizeof(update.sha));
			update.size = (size_t)size->valuedouble;
			if (update.box) ui_update_box(UPDATE_FOUND, update.ver);
			else ESP_LOGI(TAG, "A firmware update is available");
		}
		update.box = false;
		update.box_wait = false;
	}
}

static void on_link_state(link_state_t st, char *text)
{
	switch (st) {
	case LINK_CONNECTING:
		/* while pairing, the code stays on screen through a reconnect: the link offers the same one again */
		if (pair_code[0] && link_pairing(NULL)) break;
		if (screen != S_CHAT && screen != S_MENU && screen != S_TEXT) show_link();
		break;
	case LINK_PAIRING: {
		bool fresh = strcmp(pair_code, text ? text : "") != 0;
		strlcpy(pair_code, text ? text : "", sizeof(pair_code));
		if (screen != S_TEXT && (screen != S_MENU || ui_home_active()) && (fresh || screen != S_WIFI_LIST)) {
			screen = S_PAIRING;
			ui_connect(HOME_YENA, fresh); /* a new code has to be seen */
		}
		break;
	}
	case LINK_PAIRED:
		pair_code[0] = 0;
		ESP_LOGI(TAG, "Paired with Yena");
		break;
	case LINK_ONLINE:
		pair_code[0] = 0;
		audio_new_link();
		online = true;
		voice_told = false;
		ota_confirm();
		send_simple("sync");
		if (update.box_wait) {
			update.box_wait = false;
			send_simple("update?");
		}
		if (screen != S_TEXT && screen != S_MENU && screen != S_OTA) show_chat();
		else ui_chat_state(chat_state, NULL, true);
		break;
	case LINK_OFFLINE:
		if (talk.held || talk.hearing || talk.turn) ui_toast("The connection to Yena was lost");
		online = false;
		end_talk();
		drop_all_asks();
		ui_chat_state(chat_state, NULL, false);
		if (screen == S_LINK || screen == S_PAIRING) show_main();
		break;
	case LINK_UNPAIRED:
		online = false;
		ESP_LOGI(TAG, "Yena does not know this pin; pair it again");
		esp_timer_stop(retry_timer);
		esp_timer_start_once(retry_timer, 1500 * 1000);
		break;
	case LINK_ERROR:
		online = false;
		ESP_LOGI(TAG, "%s", text ? text : "Connection error");
		esp_timer_stop(retry_timer);
		esp_timer_start_once(retry_timer, 3000 * 1000);
		break;
	default:
		break;
	}
}

/* ---------- UI events ---------- */

static void on_text_cancel(text_purpose_t purpose);

static void on_text_done(text_purpose_t purpose, char *text)
{
	switch (purpose) {
	case TEXT_WIFI_PASS:
		screen = S_WIFI_JOIN;
		joining = true;
		ui_connect(HOME_WIFI, false);
		wifi_connect(pending_ssid, text, true);
		break;
	case TEXT_SERVER: {
		char next[128];
		if (!normalize_server(text, next, sizeof(next))) {
			ESP_LOGI(TAG, "Enter an address like https://yena.example.com");
			ui_text(TEXT_SERVER, "Yena server address", text, false);
			break;
		}
		if (strcmp(next, server) == 0) {
			/* the same address (spaces and a last slash aside): OK is Cancel, the connection goes on */
			on_text_cancel(purpose);
			break;
		}
		strlcpy(server, next, sizeof(server));
		store_set_str("server", server);
		pair_code[0] = 0;
		if (link_paired()) link_forget();
		show_link();
		if (wifi_is_up()) connect_server();
		break;
	}
	case TEXT_MESSAGE:
		free(draft);
		draft = NULL;
		if (text && text[0]) {
			cJSON *j = cJSON_CreateObject();
			cJSON_AddStringToObject(j, "t", "send");
			cJSON_AddStringToObject(j, "x", text);
			if (!link_send(j)) {
				draft = app_strdup(text);
				ESP_LOGI(TAG, "Not connected; the message is kept");
				ui_toast("Not connected; the message is kept");
			}
			cJSON_Delete(j);
		}
		show_chat();
		break;
	case TEXT_ANSWER:
		show_chat();
		ui_ask_other(text);
		break;
	}
}

static void on_text_cancel(text_purpose_t purpose)
{
	switch (purpose) {
	case TEXT_WIFI_PASS:
		show_wifi_list();
		break;
	case TEXT_SERVER:
		if (server[0]) show_main();
		else show_wifi_list();
		break;
	case TEXT_MESSAGE:
	case TEXT_ANSWER:
		show_chat();
		if (purpose == TEXT_ANSWER) ui_ask_resume();
		break;
	}
}

static void on_menu(menu_item_t item)
{
	switch (item) {
	case MENU_OPEN:
		screen = S_MENU;
		ui_menu(fw(), brightness, volume, screen_off, fps);
		break;
	case MENU_BACK:
	case MENU_CHAT:
		show_main();
		break;
	case MENU_EMOTIONS:
		screen = S_EYES;
		ui_emotions();
		break;
	case MENU_WIFI:
		show_wifi_list();
		break;
	case MENU_SERVER:
		screen = S_TEXT;
		ui_text(TEXT_SERVER, "Yena server address", server[0] ? server : "https://", false);
		break;
	case MENU_NEW_CHAT:
		ui_confirm(CONFIRM_NEW_CHAT, "Start a new chat?", "New chat");
		break;
	case MENU_PAIR:
	case MENU_PAIR_CANCEL:
		if (!server[0] || !wifi_is_up()) {
			show_main();
			break;
		}
		end_talk();
		pair_code[0] = 0;
		link_stop();
		link_pair_again(item == MENU_PAIR);
		show_link();
		connect_server();
		break;
	case MENU_FORGET:
		ui_confirm(CONFIRM_FORGET, "Forget the pairing with Yena?", "Forget");
		break;
	case MENU_RETRY:
		if (wifi_is_up() && server[0]) connect_server();
		break;
	}
}

/* Everything that would compete with the download stops: the link to yena (its TLS session), its retries, Wi-Fi's
 * power saving; the UI drops the eyes, the props and the input (ui_ota). Nothing of it is brought back: the update
 * ends in a restart either way. */
static void start_update(const char *url)
{
	updating = true;
	screen = S_OTA;
	esp_timer_stop(retry_timer);
	end_talk();
	link_stop();
	online = false;
	drop_all_asks();
	esp_wifi_set_ps(WIFI_PS_NONE);
	ui_ota(0);
	ota_start(url, update.size, update.sha);
}

static void on_confirm(confirm_t what)
{
	switch (what) {
	case CONFIRM_FORGET:
		if (online) send_simple("forget");
		link_forget();
		connect_server();
		break;
	case CONFIRM_NEW_CHAT:
		if (online) {
			send_simple("new");
			ui_chat_clear();
		}
		show_chat();
		break;
	case CONFIRM_UPDATE: {
		if (!update.ver[0]) break;
		char url[300];
		snprintf(url, sizeof(url), "%s%s", server, update.url);
		start_update(url);
		break;
	}
	}
}

/* While updating only the download's own events (and the battery, which may still cut the power) are handled. */
static bool update_drops(app_event_t *ev)
{
	if (!updating) return false;
	switch (ev->type) {
	case EV_OTA_PROGRESS:
	case EV_OTA_FAIL:
	case EV_BATTERY:
		return false;
	case EV_LINK_MSG:
		cJSON_Delete(ev->data);
		return true;
	default:
		free(ev->data);
		return true;
	}
}

/* The logo on the home. */
static void show_wifi(void)
{
	if (joining) ui_wifi_state(WIFI_UI_JOINING, pending_ssid);
	else if (wifi_is_up()) ui_wifi_state(WIFI_UI_UP, wifi_ssid());
	else ui_wifi_state(have_net ? WIFI_UI_JOINING : WIFI_UI_OFF, NULL);
}

/* The paw on the home: its toes are the steps of the link (ui.h); under it the pairing code while there is one. */
static void show_yena(void)
{
	bool by_user;
	bool pairing = link_pairing(&by_user);
	ui_pairing(wifi_is_up() && pairing ? pair_code : NULL, server, by_user);
	if (!server[0]) ui_yena_state(-1, false, "No Yena server");
	else if (!wifi_is_up()) ui_yena_state(0, have_net, "Waiting for Wi-Fi");
	else if (link_online()) ui_yena_state(4, false, "Connected to Yena");
	else if (pairing && link_step() == 2) ui_yena_state(2, true, "Pairing with Yena");
	else ui_yena_state(LV_MAX(1, link_step()), true, link_step() < 2 ? "Looking for Yena" : "Connecting to Yena");
}

static void handle(app_event_t *ev)
{
	if (update_drops(ev)) return;
	switch (ev->type) {
	case EV_UI_WIFI_PICK: {
		const char *ssid = ev->data;
		strlcpy(pending_ssid, ssid, sizeof(pending_ssid));
		if (ev->i) {
			screen = S_TEXT;
			ui_text(TEXT_WIFI_PASS, ssid, "", true);
		} else {
			store_net_t nets[STORE_MAX_NETS];
			int n = store_nets(nets, STORE_MAX_NETS);
			const char *pass = "";
			for (int k = 0; k < n; k++) {
				if (strcmp(nets[k].ssid, ssid) == 0) pass = nets[k].pass;
			}
			screen = S_WIFI_JOIN;
			joining = true;
			ui_connect(HOME_WIFI, false);
			wifi_connect(ssid, pass, true);
		}
		break;
	}
	case EV_UI_WIFI_RESCAN:
		show_wifi_list();
		break;
	case EV_UI_TEXT_DONE:
		on_text_done((text_purpose_t)ev->i, ev->data);
		break;
	case EV_UI_TEXT_CANCEL:
		on_text_cancel((text_purpose_t)ev->i);
		break;
	case EV_UI_ANSWER:
		link_send(ev->data);
		cJSON_Delete(ev->data);
		ev->data = NULL;
		if (ask_count > 0) {
			ask_shown = false;
			cJSON_Delete(asks[0]);
			memmove(&asks[0], &asks[1], sizeof(cJSON *) * (ask_count - 1));
			ask_count--;
		}
		show_next_ask();
		break;
	case EV_UI_MENU:
		on_menu((menu_item_t)ev->i);
		break;
	case EV_UI_COMPOSE:
		screen = S_TEXT;
		if (ev->i == 1) ui_text(TEXT_ANSWER, "Your answer", "", false);
		else ui_text(TEXT_MESSAGE, "Message to Yena", draft, false);
		break;
	case EV_UI_VOLUME:
		volume = ev->i;
		store_set_i32("volume", volume);
		audio_volume(volume);
		break;
	case EV_UI_KB_UK:
		store_set_i32("kbuk", ev->i);
		break;
	case EV_TALK:
		if (ev->i) talk_down(ev->i - 1);
		else talk_up();
		break;
	case EV_REC_DONE:
		rec_done(ev->i != 0);
		break;
	case EV_SPEECH:
		talk.speaking = ev->i != 0;
		talk.since = esp_timer_get_time();
		break;
	case EV_UI_STOP:
		send_simple("stop");
		break;
	case EV_UI_BACK:
		/* A swipe from the left edge: one step back. */
		if (screen == S_EYES) on_menu(MENU_OPEN);
		else if (screen != S_OTA && screen != S_CHAT) show_main();
		break;
	case EV_UI_EMOTION:
		if (ev->data) store_set_str("emote", ev->data);
		break;
	case EV_UI_BRIGHTNESS:
		brightness = ev->i;
		store_set_i32("bright", brightness);
		ui_brightness(brightness);
		break;
	case EV_UI_SCREEN_OFF:
		screen_off = ev->i;
		store_set_i32("screenoff", screen_off);
		ui_screen_off(screen_off);
		break;
	case EV_UI_FPS:
		fps = ev->i;
		store_set_i32("fps", fps);
		ui_fps(fps);
		break;
	case EV_UI_DEBUG:
		store_set_i32("debug", ev->i);
		ui_debug(ev->i);
		break;
	case EV_UI_UPDATE_CHECK:
		ESP_LOGI(TAG, "box: check (online %d)", online);
		/* the box keeps shaking meanwhile and gives up on its own (ui.c): no "offline" at once, the link is often
		 * only coming back after a wake */
		update.box = true;
		if (online) {
			send_simple("update?");
			ESP_LOGI(TAG, "Checking for updates");
		} else {
			update.box_wait = true;
			ESP_LOGI(TAG, "Checking for updates once Yena is connected");
		}
		break;
	case EV_UI_UPDATE_GO:
		on_confirm(CONFIRM_UPDATE);
		break;
	case EV_UI_CONFIRM:
		on_confirm((confirm_t)ev->i);
		break;
	case EV_WIFI_SCAN:
		if (screen == S_WIFI_LIST) ui_wifi_list(ev->data);
		break;
	case EV_WIFI_UP:
		joining = false;
		have_net = true;
		ESP_LOGI(TAG, "Wi-Fi connected");
		if (!server[0]) show_main();
		else {
			if (screen == S_WIFI_JOIN || screen == S_WIFI_LIST) show_link();
			connect_server();
		}
		break;
	case EV_WIFI_DOWN:
		online = false;
		end_talk();
		link_stop();
		drop_all_asks();
		ui_chat_state(chat_state, NULL, false);
		if (screen == S_LINK || screen == S_PAIRING) show_main();
		break;
	case EV_WIFI_FAIL:
		joining = false;
		ESP_LOGI(TAG, "%s", ev->i == 15 || ev->i == 202 || ev->i == 204 ? "Wrong password" : "Could not connect");
		show_wifi_list();
		break;
	case EV_LINK_STATE:
		on_link_state((link_state_t)ev->i, ev->data);
		break;
	case EV_LINK_STEP:
		break; /* shown below */
	case EV_LINK_MSG:
		on_message(ev->data);
		cJSON_Delete(ev->data);
		ev->data = NULL;
		break;
	case EV_OTA_PROGRESS:
		screen = S_OTA;
		ui_ota(ev->i);
		break;
	case EV_BUTTON:
		/* The top key (PWR); the lower one (BOOT) is EV_TALK. */
		ui_button();
		break;
	case EV_BATTERY: {
		battery_t b = battery_unpack(ev->i);
		if (battery_empty(&b)) go_empty(&b);
		ui_battery(b);
		ui_battery_est(battery_estimate(b.percent));
		break;
	}
	case EV_UI_DARK:
		sleep_wanted = true;
		break;
	case EV_OTA_FAIL:
		/* the reason for a moment, then a restart brings back all that the update stopped */
		ESP_LOGW(TAG, "%s", ev->data ? ev->data : "Update failed");
		ui_ota_fail(ev->data);
		plog_flush();
		vTaskDelay(pdMS_TO_TICKS(OTA_FAIL_SHOW_MS));
		esp_restart();
		break;
	}
	free(ev->data);
	show_wifi();
	show_yena();
	show_talk();
}

void app_main(void)
{
	/* up from 1 (under the panel's sender, 7, which mostly waits on the bus): busy moments on this core left it no
	 * time to take the display lock when LVGL's task let it go (ui.c) */
	vTaskPrioritySet(NULL, 6);
	queue = xQueueCreate(QUEUE_LEN, sizeof(app_event_t));
	store_init();
	plog_init();
	ESP_ERROR_CHECK(esp_event_loop_create_default());
	if (!proto_init()) ESP_LOGE(TAG, "libsodium init failed");
	brightness = store_get_i32("bright", 80);
	battery_init();
	battery_t bat;
	bool empty = battery_read(&bat) && battery_empty(&bat);
	store_get_str("server", server, sizeof(server));
	store_net_t nets[1];
	have_net = store_nets(nets, 1) > 0;

	/* The pin starts on its eyes: the panel lights on them and the character walks in; the button opens the rest. */
	ui_init(brightness);
	battery_start();
	if (empty) go_empty(&bat);
	screen_off = store_get_i32("screenoff", SCREEN_OFF_DEFAULT);
	ui_screen_off(screen_off);
	ui_wake_fade(slept_fade);
	fps = store_get_i32("fps", FPS_DEFAULT);
	ui_fps(fps);
	ui_debug(store_get_i32("debug", 0) != 0);
	/* until yena says it is on, the key tells why it cannot be used */
	voice = store_get_i32("voice", 0) ? VOICE_OFF : VOICE_NONE;
	ui_voice(voice != VOICE_NONE);
	ui_kb_uk(store_get_i32("kbuk", 1) != 0);
	volume = store_get_i32("volume", 70);
	audio_init(volume);
	char em[EYES_NAME + 1];
	if (store_get_str("emote", em, sizeof(em))) ui_eyes_play(em);
	ui_start();
	/* Wi-Fi only once it is in: starting the radio and joining while it walks made its steps stutter. */
	for (int i = 0; i < 60 && !ui_arrived(); i++) vTaskDelay(pdMS_TO_TICKS(50));
	const esp_timer_create_args_t t = {.callback = retry_cb, .name = "link_retry"};
	esp_timer_create(&t, &retry_timer);
	link_init();
	wifi_init();
	talk_key_init();
	ESP_LOGI(TAG, "yenapin %s (reset %d, wake causes 0x%lx)", fw(), esp_reset_reason(), (unsigned long)esp_sleep_get_wakeup_causes());

	show_wifi();
	show_yena();
	if (have_net) {
		screen = S_WIFI_JOIN;
		ui_connect(HOME_WIFI, !server[0]);
		wifi_auto();
	} else {
		ui_home(false);
		show_wifi_list();
	}

	app_event_t ev;
	for (;;) {
		if (xQueueReceive(queue, &ev, pdMS_TO_TICKS(10000)) != pdTRUE) {
			show_talk(); /* a talk without news from yena ends by time */
			if (sleep_wanted) maybe_sleep();
			continue;
		}
		handle(&ev);
		if (sleep_wanted) maybe_sleep();
	}
}
