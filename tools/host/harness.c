#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "bsp/esp-bsp.h"
#include "app.h"
#include "ui.h"
#include "eyes.h"
#include "sip.h"
#include "cable.h"
#include "cJSON.h"
#include <dirent.h>

static int64_t now_us;
int64_t esp_timer_get_time(void) { return now_us; }
static int chance = -1; /* >= 0: what esp_random says */
uint32_t esp_random(void) { return chance >= 0 ? (uint32_t)chance : (uint32_t)random(); }
static uint32_t tick_cb(void) { return (uint32_t)(now_us / 1000); }
static int depth;
bool bsp_display_lock(uint32_t ms) { (void)ms; depth++; return true; }
void bsp_display_unlock(void) { depth--; }
static int panel_pct;
int bsp_display_brightness_set(int pct) { panel_pct = pct; return 0; }

static uint16_t fb[466 * 466];
static uint16_t buf[466 * 60];
static long flushes;
static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
	flushes++;
	int w = a->x2 - a->x1 + 1;
	uint16_t *src = (uint16_t *)px;
	for (int y = a->y1; y <= a->y2; y++)
		for (int x = a->x1; x <= a->x2; x++) {
			uint16_t v = src[(y - a->y1) * w + (x - a->x1)];
			fb[y * 466 + x] = v;
		}
	lv_display_flush_ready(d);
}
static int tx = -1, ty;
static void touch(lv_indev_t *i, lv_indev_data_t *d)
{
	(void)i;
	if (tx >= 0) {
		d->point.x = tx;
		d->point.y = ty;
		d->state = LV_INDEV_STATE_PRESSED;
	} else d->state = LV_INDEV_STATE_RELEASED;
}
lv_display_t *power_display_start(void)
{
	lv_init();
	lv_tick_set_cb(tick_cb);
	lv_display_t *d = lv_display_create(466, 466);
	lv_display_set_buffers(d, buf, NULL, sizeof(buf), LV_DISPLAY_RENDER_MODE_PARTIAL);
	lv_display_set_flush_cb(d, flush);
	lv_indev_t *in = lv_indev_create();
	lv_indev_set_type(in, LV_INDEV_TYPE_POINTER);
	lv_indev_set_read_cb(in, touch);
	return d;
}

typedef struct { app_event_type_t t; int i; } ev_t;
static ev_t evs[256];
static int nev;
void app_post(app_event_type_t type, int i, void *data)
{
	if (nev < 256) evs[nev++] = (ev_t){type, i};
	free(data);
}
char *app_strdup(const char *s) { return s ? strdup(s) : NULL; }

static void run(int ms)
{
	for (int t = 0; t < ms; t += 5) {
		now_us += 5000;
		lv_timer_handler();
	}
}
static void shot(const char *name)
{
	char path[64];
	snprintf(path, sizeof(path), "%s.ppm", name);
	FILE *f = fopen(path, "wb");
	fprintf(f, "P6 466 466 255\n");
	for (int i = 0; i < 466 * 466; i++) {
		uint16_t v = fb[i];
		unsigned char rgb[3] = {(unsigned char)((v >> 11) << 3), (unsigned char)(((v >> 5) & 63) << 2), (unsigned char)((v & 31) << 3)};
		fwrite(rgb, 1, 3, f);
	}
	fclose(f);
}
/* The panel's brightness, a number every ms_step, on one line. */
static void light(const char *what, int n, int ms_step)
{
	printf("light, %s:", what);
	for (int i = 0; i < n; i++) { run(ms_step); printf(" %d", panel_pct); }
	printf(" (home %d, dark %d)\n", ui_home_active(), ui_dark());
}
static void step(const char *what) { printf("-- %s (flushes %ld, events %d)\n", what, flushes, nev); fflush(stdout); }

static void swipe(int y)
{
	tx = 10; ty = y; run(40);
	for (int x = 10; x <= 300; x += 15) { tx = x; run(20); }
	tx = -1; run(600);
}

/* The PMIC of the matcha's test and the task that asks it (battery.c), on the eyes' screen. */
static struct { bool power, charging; int pct; } pmic;
static cable_t told;
static void live(int ms, bool ask)
{
	for (int t = 0; t < ms; t += 50) {
		bool plugged;
		if (ask && now_us / 1000 % CABLE_MS < 50 && cable_step(&told, pmic.power, pmic.charging, (uint32_t)(now_us / 1000), &plugged))
			ui_battery((battery_t){.known = true, .percent = pmic.pct, .power = told.power, .charging = told.charging, .plugged = plugged});
		run(50);
	}
}
static int bad;
static void drinks(const char *when, bool want)
{
	if (sip_drinking() == want) return;
	printf("matcha: %s: %s\n", when, want ? "it does not drink" : "it drinks");
	bad++;
}
static void matcha(void)
{
	ui_home(true); run(1500);
	pmic.pct = 60;
	for (int i = 0; i < 12; i++) { /* at any moment of the asking; the charging comes later than the cable */
		live(70 * i, true);
		pmic.power = true; live(1000, true); drinks("plugged in", true);
		live(500 * (i % 5), true); pmic.charging = true; live(12000, true); drinks("charging", true);
		if (i == 3) shot("matcha");
		pmic.power = pmic.charging = false; live(1000, true); drinks("unplugged", false);
		live(2000, true); drinks("long unplugged", false);
	}
	pmic.pct = 100; /* full: a few sips, then no more; again with the next cable */
	for (int i = 0; i < 2; i++) {
		pmic.power = true; live(1000, true); drinks("full, plugged in", true);
		live(5000, true); drinks("full, a few sips", true);
		live(5000, true); drinks("full, enough", false);
		pmic.power = false; live(1000, true); drinks("full, unplugged", false);
	}
	pmic.power = true; live(600, true); pmic.power = false; live(1000, true); drinks("in and out", false);
	pmic.power = true; live(1000, true); drinks("in again", true);
	pmic.power = false; live(3000, true);
	pmic.pct = 97; pmic.power = pmic.charging = true; live(3000, true); /* a status that flickers */
	for (int i = 0; i < 40; i++) { pmic.charging = i & 1; live(300, true); drinks("flickering", true); }
	pmic.power = pmic.charging = false; live(3000, true);
	/* the chat is open: once the eyes are back */
	ui_home(false); pmic.pct = 100; pmic.power = true; live(3000, true); drinks("in the chat", false);
	ui_home(true); live(1500, true); drinks("back from the chat", true);
	pmic.power = false; live(3000, true);
	/* another mood, over it and before it */
	pmic.pct = 50; pmic.power = pmic.charging = true; live(2000, true);
	eyes_mood("angry"); live(1000, true); drinks("in a mood", false);
	pmic.power = pmic.charging = false; live(1000, true); eyes_mood(NULL); live(1000, true); drinks("unplugged in a mood", false);
	eyes_mood("angry"); pmic.power = pmic.charging = true; live(1000, true); eyes_mood(NULL); live(1000, true); drinks("plugged in in a mood", true);
	pmic.power = pmic.charging = false; live(3000, true);
	/* on its way to sleep and in the dark: the cable wakes it */
	for (int i = 0; i < 2; i++) {
		chance = i; ui_wake(); live(85000, true);
		for (int k = 0; k < 200 && !ui_dark(); k++) live(100, true);
		if (!ui_dark()) { printf("matcha: not dark\n"); bad++; }
		pmic.power = true; live(6000, true); drinks("plugged in in the dark", true);
		if (ui_dark()) { printf("matcha: still dark\n"); bad++; }
		pmic.power = false; live(3000, true);
	}
	chance = -1;
	/* it slept, the cable came meanwhile: the first message after waking says so */
	told = (cable_t){0}; pmic.power = true; live(1500, true); drinks("plugged in asleep", true);
	pmic.power = false; live(3000, true);
	/* the cable was there all along, the battery full: nothing to tell */
	told = (cable_t){.power = true}; pmic.power = true;
	ui_battery((battery_t){.known = true, .percent = 100, .power = true}); live(3000, true); drinks("full all along", false);
	pmic.power = false; live(3000, true);
	ui_battery((battery_t){.known = true, .percent = 72});
	step("matcha");
}

int main(void)
{
	(void)fb;
	ui_init(60);
	ui_start();
	ui_battery((battery_t){.known = true, .percent = 72}); ui_battery_est((battery_est_t){320, 4000});
	step("init"); run(300);
	ui_home(true); run(1500); shot("home"); step("home");
	/* The home's Wi-Fi page: a swipe left, the states of the logo, a tap opens the networks, a swipe right back. */
	ui_wifi_state(WIFI_UI_JOINING, NULL);
	tx = 233; ty = 380; run(40);
	for (int y = 380; y >= 160; y -= 20) { ty = y; run(20); }
	shot("home_swiping");
	tx = -1; run(600); shot("home_wifi_joining"); step("home wifi page");
	ui_wifi_state(WIFI_UI_UP, "Home network"); run(300); shot("home_wifi_up");
	for (int k = 1; k <= 5; k++) { char nm[32]; run(700); snprintf(nm, sizeof nm, "home_wifi_up%d", k); shot(nm); }
	ui_wifi_state(WIFI_UI_OFF, NULL); run(300); shot("home_wifi_off");
	/* the paw under Wi-Fi: every step of the link to yena, a turn of it, a tap */
	ui_yena_state(-1, false, "No Yena server");
	tx = 233; ty = 380; run(40);
	for (int y = 380; y >= 160; y -= 20) { ty = y; run(20); }
	tx = -1; run(600);
	shot("home_yena_off");
	for (int l = 0; l <= 3; l++) { char nm[32]; ui_yena_state(l, true, "Connecting to Yena"); run(300); snprintf(nm, sizeof nm, "home_yena_%d", l); shot(nm); }
	run(400); shot("home_yena_blink");
	ui_yena_state(4, false, "Connected to Yena");
	for (int k = 1; k <= 8; k++) { char nm[32]; run(1000); snprintf(nm, sizeof nm, "home_yena_up%d", k); shot(nm); }
	step("yena page");
	/* the battery page under the paw, then the settings: the gear, several moments of its turn */
	tx = 233; ty = 380; run(40);
	for (int y = 380; y >= 160; y -= 20) { ty = y; run(20); }
	tx = -1; run(600);
	for (int k = 1; k <= 3; k++) { char nm[32]; run(700); snprintf(nm, sizeof nm, "home_bat%d", k); shot(nm); }
	ui_battery((battery_t){.known = true, .percent = 12}); run(700); shot("home_bat_low");
	ui_battery((battery_t){.known = true, .percent = 55, .power = true, .charging = true}); run(700); shot("home_bat_charging");
	ui_battery((battery_t){.known = true, .percent = 72, .mv = 3954}); ui_battery_est((battery_est_t){-1, -1}); ui_debug(true); run(700); shot("home_bat_learning"); ui_debug(false);
	tx = 233; ty = 380; run(40);
	for (int y = 380; y >= 160; y -= 20) { ty = y; run(20); }
	tx = -1; run(600);
	for (int k = 1; k <= 6; k++) { char nm[32]; run(650); snprintf(nm, sizeof nm, "home_gear%d", k); shot(nm); }
	tx = 233; ty = 100; run(40);
	for (int y = 100; y <= 400; y += 25) { ty = y; run(20); }
	tx = -1; run(600); step("back on the battery");
	tx = 233; ty = 100; run(40);
	for (int y = 100; y <= 400; y += 25) { ty = y; run(20); }
	tx = -1; run(600); step("back on yena");
	tx = 233; ty = 100; run(40);
	for (int y = 100; y <= 400; y += 25) { ty = y; run(20); }
	tx = -1; run(600); step("back on wifi");
	tx = 233; ty = 100; run(40);
	for (int y = 100; y <= 400; y += 25) { ty = y; run(20); }
	tx = -1; run(600); shot("home_back"); step("home eyes again");
	tx = 233; ty = 380; run(40);
	for (int y = 380; y >= 160; y -= 20) { ty = y; run(20); }
	tx = -1; run(600);
	int before = nev;
	tx = 233; ty = 170; run(40); tx = -1; run(60); shot("dive_dark");
	run(200);
	printf("wifi tap: %s, home %d\n", nev > before && evs[nev - 1].t == EV_UI_MENU && evs[nev - 1].i == MENU_WIFI ? "opens networks" : "NOTHING", ui_home_active());
	/* the app answers with the screen: it comes out of the dark, then the eyes come down from the top */
	ui_menu("0.2.0", 60, 70, 90, 30); run(90); shot("dive_menu1"); run(150); shot("dive_menu2"); run(180); shot("dive_menu3");
	run(700); shot("dive_menu4");
	ui_home(true); run(300); step("home again");
	/* a short quick flick (60 px in two samples) turns the page too */
	tx = 233; ty = 300; run(30); ty = 270; run(16); ty = 240; run(16); tx = -1; run(700); shot("flick_short");
	ui_home(true); run(300);
	/* the update page, the sixth: the pizza box shut, rattling, open with a pizza; then open and empty */
	for (int pass = 0; pass < 2; pass++) {
		for (int pg = 0; pg < 5; pg++) {
			tx = 233; ty = 380; run(40);
			for (int y = 380; y >= 160; y -= 20) { ty = y; run(20); }
			tx = -1; run(500);
		}
		if (!pass) { run(800); shot("box_shut"); }
		tx = 233; ty = 200; run(40); tx = -1; run(500);
		if (!pass) shot("box_shake1");
		run(400);
		if (!pass) shot("box_shake2");
		ui_update_box(pass ? UPDATE_NONE : UPDATE_FOUND, "0.4.1");
		run(700);
		shot(pass ? "box_open_empty1" : "box_open_pizza1");
		run(1500);
		shot(pass ? "box_open_empty2" : "box_open_pizza2");
		if (!pass) {
			int b0 = nev;
			tx = 233; ty = 200; run(40); tx = -1; run(100);
			printf("pizza tap: %s\n", nev > b0 && evs[nev - 1].t == EV_UI_UPDATE_GO ? "installs" : "NOTHING");
		}
		ui_home(true); run(300);
	}
	/* Every emotion of the module, on the home, as eyes_<name>.ppm (two moments of each). */
	const char *dir = getenv("EMOTIONS");
	DIR *dp = dir ? opendir(dir) : NULL;
	for (struct dirent *de; dp && (de = readdir(dp));) {
		size_t n = strlen(de->d_name);
		if (n < 6 || strcmp(de->d_name + n - 5, ".json")) continue;
		char path[512], name[64], shotname[96];
		snprintf(path, sizeof path, "%s/%s", dir, de->d_name);
		snprintf(name, sizeof name, "%.*s", (int)(n - 5), de->d_name);
		FILE *fp = fopen(path, "rb");
		static char buf[16384];
		size_t len = fread(buf, 1, sizeof buf - 1, fp);
		fclose(fp);
		buf[len] = 0;
		cJSON *j = cJSON_Parse(buf);
		ui_eyes_define(j);
		cJSON_Delete(j);
		ui_eyes_play(name);
		/* EYES_SHOTS: the wait before each of the three shots, in ms ("1100,730,730") */
		int wait[3] = {1100, 730, 730};
		if (getenv("EYES_SHOTS")) sscanf(getenv("EYES_SHOTS"), "%d,%d,%d", &wait[0], &wait[1], &wait[2]);
		for (int k = 0; k < 3; k++) {
			run(wait[k]);
			snprintf(shotname, sizeof shotname, "eyes_%s_%d", name, k);
			shot(shotname);
		}
	}
	if (dp) closedir(dp);
	/* A wink closing and opening, frame by frame: no sliver of eye may stay under the ^. */
	ui_eyes_play("calm");
	run(1500);
	{
		cJSON *w = cJSON_Parse("{\"name\":\"winktest\",\"bounce\":0.75,\"loop\":2,\"keys\":[{\"t\":0,\"wink\":1},{\"t\":2,\"wink\":1}]}");
		ui_eyes_define(w);
		cJSON_Delete(w);
		ui_eyes_play("winktest");
		for (int k = 0; k < 6; k++) {
			char nm[32];
			run(100);
			snprintf(nm, sizeof nm, "wink_%d", k);
			shot(nm);
		}
	}
	ui_eyes_play("calm");
	step("emotions on the home");
	ui_ask_tool("h1", "Bash", "ls", "d"); run(600); shot("home_ask"); ui_ask_close("h1"); run(600);
	ui_button(); run(800); step("button: ui"); ui_button(); run(800); step("button: home");
	matcha();
	if (bad) return 1;
	ui_home(false); run(300);
	/* The key: the chat fades into the dark, the eyes come out of it; pressed again at once it stays. */
	ui_chat_show(); run(600);
	ui_button(); light("key, chat to eyes", 14, 70); shot("fade_eyes");
	ui_button(); light("key, eyes to chat", 3, 70);
	ui_button(); run(100); ui_button(); light("key twice", 8, 70);
	ui_button(); run(100); ui_ask_tool("f1", "Bash", "ls", "d"); light("an ask while it fades", 8, 70); shot("fade_ask");
	ui_ask_close("f1"); run(500);
	/* Asleep with a fade and back; called back halfway; then the walk again. */
	ui_menu("0.7.0", 60, 70, 90, 30); run(300);
	ui_home(true); chance = 1; ui_wake(); run(85000);
	for (int i = 0; i < 100 && panel_pct == 60; i++) run(100);
	light("asleep", 12, 150); shot("fade_dark");
	ui_button(); run(60); shot("fade_wake"); light("awake", 10, 70);
	run(85000);
	for (int i = 0; i < 100 && panel_pct == 60; i++) run(100);
	run(400); ui_button(); light("called back", 10, 70);
	chance = 0; run(85000); light("walks off", 14, 500);
	ui_button(); light("walks in", 6, 300); shot("walk_in"); run(2000);
	chance = -1;
	{
		int faded = 0;
		for (int i = 0; i < 20; i++) { run(95000); if (!ui_dark()) printf("not asleep\n"); faded += ui_slept_fade(); ui_button(); run(3000); }
		printf("asleep 20 times: %d faded\n", faded);
		ui_debug(true); run(200000); if (ui_dark()) { printf("asleep in debug mode\n"); return 1; } ui_debug(false); ui_button(); run(300);
	}
	ui_home(false); run(300);
	/* Connecting: from the networks to the logo, on to the paw, the pairing code, the keyboard over it, the chat. */
	ui_wifi_list(NULL); run(300); shot("conn_list"); printf("networks: home %d\n", ui_home_active());
	ui_wifi_state(WIFI_UI_JOINING, "Home network"); ui_connect(HOME_WIFI, false); run(700); shot("conn_wifi");
	ui_wifi_state(WIFI_UI_UP, "Home network"); ui_yena_state(1, true, "Looking for Yena"); ui_connect(HOME_YENA, false); run(700); shot("conn_yena");
	ui_yena_state(2, true, "Pairing with Yena"); ui_pairing("ABCDEFGH2345", "https://yena.example.com/a/very/long/address", false); ui_connect(HOME_YENA, true); run(700); shot("conn_pairing");
	for (int i = 0; i < 40; i++) { ui_pairing("ABCDEFGH2345", "https://yena.example.com/a/very/long/address", false); ui_connect(HOME_YENA, false); run(10000); }
	shot("conn_pairing_400s"); printf("pairing after 400 s: dark %d\n", ui_dark());
	for (int k = 0; k < 6; k++) { run(43000); printf("idle %u ms, dark %d\n", (unsigned)lv_display_get_inactive_time(NULL), ui_dark()); }
	printf("pairing after 660 s: dark %d\n", ui_dark());
	tx = 233; ty = 440; run(60); tx = -1; run(1500); ui_connect(HOME_YENA, true); run(500);
	ui_button(); run(700); shot("conn_key_eyes"); ui_button(); run(700); shot("conn_key_back");
	ui_pairing("ABCDEFGH2345", "https://yena.example.com", true); run(300); shot("conn_pair_again");
	{
		int b0 = nev;
		tx = 233; ty = 120; run(40); tx = -1; run(300);
		printf("paw tap, pairing again: %s\n", nev > b0 && evs[nev - 1].t == EV_UI_MENU && evs[nev - 1].i == MENU_PAIR_CANCEL ? "cancels" : "NOTHING");
	}
	ui_pairing("ABCDEFGH2345", "https://yena.example.com", false); run(200);
	{
		int b0 = nev;
		tx = 233; ty = 120; run(40); tx = -1; run(300);
		printf("paw tap: %s\n", nev > b0 && evs[nev - 1].t == EV_UI_MENU && evs[nev - 1].i == MENU_SERVER ? "opens the server" : "NOTHING");
	}
	ui_text(TEXT_SERVER, "Yena server address", "https://", false); run(900); printf("server: home %d\n", ui_home_active());
	ui_connect(HOME_YENA, false); run(500);
	ui_pairing(NULL, NULL, false); ui_yena_state(4, false, "Connected to Yena"); ui_chat_show(); run(400); shot("conn_online");
	printf("online: home %d, ", ui_home_active()); run(1500); printf("then %d\n", ui_home_active());
	/* a page the user turned to stays */
	ui_connect(HOME_WIFI, false); run(400);
	tx = 233; ty = 380; run(40); for (int y = 380; y >= 160; y -= 20) { ty = y; run(20); } tx = -1; run(600);
	tx = 233; ty = 380; run(40); for (int y = 380; y >= 160; y -= 20) { ty = y; run(20); } tx = -1; run(600);
	ui_connect(HOME_YENA, false); ui_chat_show(); run(1600); shot("conn_other_page"); printf("another page: home %d\n", ui_home_active());
	ui_home(false); run(300);
	for (int i = 0; i < 20; i++) { ui_connect(i & 1 ? HOME_WIFI : HOME_YENA, false); if (i % 3 == 0) ui_chat_show(); if (i % 5 == 0) ui_wifi_list(NULL); run(i * 7); }
	ui_chat_show(); run(1500); ui_home(false); run(300);
	step("connecting");
	ui_chat_add(true, "hello 😀"); ui_chat_add(false, "hi there"); ui_chat_delta("writing"); run(300); shot("chat");
	ui_menu("0.2.0", 60, 70, 90, 30); run(300); shot("menu"); step("menu");
	{ /* the menu scrolled to its choice rows */
		lv_obj_t *scr = lv_screen_active(); lv_obj_t *l = lv_obj_get_child(scr, 0);
		for (uint32_t i = 0; i < lv_obj_get_child_count(scr); i++) if (lv_obj_get_child_count(lv_obj_get_child(scr, i)) > 5) l = lv_obj_get_child(scr, i);
		lv_obj_scroll_to_y(l, 260, LV_ANIM_OFF); run(300); shot("menu_fps");
		ui_fps(4); run(1000); ui_fps(30); run(300); step("fps");
		ui_debug(true); ui_home(true); run(2500); shot("debug"); ui_debug(false); run(100); ui_debug(true); step("debug");
	}
	ui_emotions(); run(300); step("emotions");
	ui_eyes_play("angry"); run(3000); shot("angry"); ui_eyes_play("sad"); run(3000); shot("sad"); ui_eyes_play("sleepy"); run(3000); shot("sleepy"); ui_eyes_play("calm"); run(2500); shot("calm"); step("emotions played");
	swipe(233); step("swipe on emotions");
	ui_text(TEXT_SERVER, "Yena server address", "https://", false); run(1200); shot("keyboard"); step("keyboard");
	swipe(233); step("swipe on keyboard");
	ui_ask_tool("a1", "Bash", "ls -la", "detail"); run(500); step("ask");
	ui_ask_close("a1"); run(500);
	ui_confirm(CONFIRM_FORGET, "Forget?", "Forget"); run(300); swipe(233); step("confirm swipe");
	for (int i = 0; i < 400; i++) run(250);
	step("100 s idle");
	printf("home after idle: %d\n", ui_home_active());
	tx = 200; ty = 300; run(100); tx = -1; run(500);
	step("wake");
	/* The Ukrainian keyboard: a letter with one-time shift, the last key of a row, the other language and back. */
	ui_kb_uk(true); ui_home(false); run(100);
	tx = 155; ty = 333; run(60); tx = -1; run(300); /* the confirmation left open above */
	ui_text(TEXT_MESSAGE, "Message", "", false); run(800); shot("kb_uk");
	tx = 60; ty = 285; run(60); tx = -1; run(200); shot("kb_uk_upper");
	tx = 233; ty = 285; run(60); shot("kb_uk_preview"); tx = -1; run(200); shot("kb_uk_typed");
	tx = 130; ty = 345; run(60); tx = -1; run(200); shot("kb_en");
	tx = 140; ty = 345; run(60); tx = -1; run(200); shot("kb_uk_again");
	tx = 75; ty = 345; run(60); tx = -1; run(200); shot("kb_num"); step("ukrainian keyboard");
	ui_chat_show(); run(500);
	/* Talking: with voice the chat screen never shows, whatever leads to it. */
	ui_home(false); run(300); printf("chat before voice: home %d\n", ui_home_active());
	ui_voice(true); run(600); shot("voice_idle"); printf("voice on: home %d\n", ui_home_active());
	ui_button(); run(300); printf("voice, key: home %d\n", ui_home_active());
	ui_menu("0.6.0", 60, 70, 90, 30); run(200); ui_home(false); run(300); shot("voice_menu"); printf("voice, menu: home %d\n", ui_home_active());
	ui_chat_show(); run(300); printf("voice, back: home %d\n", ui_home_active());
	ui_busy(true);
	const char *moods[] = {"listening", "thinking", "speaking"};
	for (int m = 0; m < 3; m++) for (int k = 0; k < 2; k++) {
		char nm[40];
		if (!k) ui_mood(moods[m]);
		run(1300);
		snprintf(nm, sizeof nm, "voice_%s_%d", moods[m], k);
		shot(nm);
	}
	for (int i = 0; i < 400; i++) run(250);
	shot("voice_busy"); printf("current emotion: %s\n", eyes_current());
	ui_busy(false);
	ui_mood(NULL);
	ui_toast("The voice service is not ready: run yena voice setup to download its models"); run(1200); shot("voice_toast");
	ui_toast("Nothing was heard"); run(500); shot("voice_toast_short"); run(5000); shot("voice_after_toast"); step("toasts");
	{
		cJSON *q = cJSON_Parse("[{\"q\":\"Який колір?\",\"h\":\"Колір\",\"o\":[{\"l\":\"Синій\"},{\"l\":\"Жовтий\"}]}]");
		ui_ask_question("q1", q); cJSON_Delete(q); run(800); shot("voice_question");
		printf("question: open %d, question %d\n", ui_ask_open(), ui_ask_is_question());
		ui_mood("listening"); run(800); shot("voice_question_listening"); ui_mood(NULL);
		ui_ask_other("Зелений"); run(500); shot("voice_question_said");
		ui_ask_close("q1"); run(500); printf("answered: home %d\n", ui_home_active());
	}
	ui_ask_tool("t1", "Bash", "rm -rf build", "d"); run(600); ui_toast("Allow or deny first"); run(300); shot("voice_ask"); ui_ask_close("t1"); run(3500);
	ui_voice(false); run(300); ui_home(false); run(300); shot("voice_off_chat"); printf("voice gone: home %d\n", ui_home_active()); step("voice");
	ui_ota(0); run(300); shot("ota_0");
	for (int p = 1; p <= 55; p++) { ui_ota(p); run(30); }
	run(400); shot("ota_55"); step("ota");
	for (int p = 56; p < 100; p++) { ui_ota(p); run(30); }
	run(400); shot("ota_99");
	tx = 200; ty = 300; run(100); tx = -1; run(300); step("ota ignores touch");
	ui_ota(100); run(2500); shot("ota_done"); step("ota done");
	ui_ota_fail("The download was cut short"); run(300); shot("ota_fail"); step("ota fail");
	ui_empty(4); run(300); shot("empty"); step("battery empty");
	printf("events:"); for (int i = 0; i < nev; i++) printf(" %d/%d", evs[i].t, evs[i].i); printf("\n");
	printf("OK\n");
	return 0;
}
