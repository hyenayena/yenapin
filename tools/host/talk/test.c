/* A talk with the pin, played against the real main.c and audio.c in real time. Every sample yena sends carries the
 * number of its answer, every sample of the microphone the moment it was heard, so what reached the ear and what
 * reached yena can be told exactly. The speaker is modelled with its DMA: 90 ms that a stop leaves there, and that sound
 * first when it starts again, as the I2S driver does. */
#include "stubs.h"
#include <errno.h>
#include <sys/time.h>
#include <unistd.h>

#define app_main pin_main
#include "../../../main/main.c"
#undef app_main
#define TAG AUDIO_TAG
#define volume audio_level /* both have one */
#include "../../../main/audio.c"
#undef TAG
#undef volume

/* ---------- FreeRTOS on threads ---------- */

struct sim_mutex {
	pthread_mutex_t m;
};
struct sim_task {
	pthread_t th;
	pthread_mutex_t m;
	pthread_cond_t c;
	uint32_t n;
	void (*f)(void *);
	void *arg;
};
struct sim_buf {
	pthread_mutex_t m;
	pthread_cond_t c;
	uint8_t *d;
	size_t size, len, item;
};
static _Thread_local struct sim_task *self;

static int64_t clock_us(void)
{
	struct timeval t;
	gettimeofday(&t, NULL);
	return t.tv_sec * 1000000LL + t.tv_usec;
}
static int64_t started;
int64_t esp_timer_get_time(void) { return clock_us() - started; }
static int now_ms(void) { return (int)(esp_timer_get_time() / 1000); }

/* until `end` (clock_us), or for ever */
static bool cond_wait(pthread_cond_t *c, pthread_mutex_t *m, TickType_t ms, int64_t end)
{
	if (ms == portMAX_DELAY) return pthread_cond_wait(c, m) == 0;
	struct timespec t = {.tv_sec = end / 1000000, .tv_nsec = end % 1000000 * 1000};
	return pthread_cond_timedwait(c, m, &t) != ETIMEDOUT;
}
static void *task_run(void *arg)
{
	self = arg;
	self->f(self->arg);
	return NULL;
}
int xTaskCreatePinnedToCore(void (*f)(void *), const char *name, int stack, void *arg, int prio, TaskHandle_t *t, int core)
{
	struct sim_task *k = calloc(1, sizeof(*k));
	pthread_mutex_init(&k->m, NULL);
	pthread_cond_init(&k->c, NULL);
	k->f = f;
	k->arg = arg;
	if (t) *t = k;
	return pthread_create(&k->th, NULL, task_run, k) == 0;
}
void vTaskDelay(TickType_t ms) { usleep(ms * 1000); }
void xTaskNotifyGive(TaskHandle_t t)
{
	pthread_mutex_lock(&t->m);
	t->n++;
	pthread_cond_signal(&t->c);
	pthread_mutex_unlock(&t->m);
}
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ms)
{
	int64_t end = clock_us() + ms * 1000LL;
	pthread_mutex_lock(&self->m);
	while (!self->n && cond_wait(&self->c, &self->m, ms, end)) {}
	uint32_t n = self->n;
	if (n) self->n = clear ? 0 : n - 1;
	pthread_mutex_unlock(&self->m);
	return n;
}
SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
	SemaphoreHandle_t m = calloc(1, sizeof(*m));
	pthread_mutex_init(&m->m, NULL);
	return m;
}
int xSemaphoreTake(SemaphoreHandle_t m, TickType_t ms) { return pthread_mutex_lock(&m->m) == 0; }
void xSemaphoreGive(SemaphoreHandle_t m) { pthread_mutex_unlock(&m->m); }

static struct sim_buf *buf_new(size_t n, size_t item)
{
	struct sim_buf *b = calloc(1, sizeof(*b));
	pthread_mutex_init(&b->m, NULL);
	pthread_cond_init(&b->c, NULL);
	b->d = malloc(n * item);
	b->size = n * item;
	b->item = item;
	return b;
}
static size_t buf_put(struct sim_buf *b, const void *data, size_t n)
{
	pthread_mutex_lock(&b->m);
	if (n > b->size - b->len) n = b->size - b->len;
	memcpy(b->d + b->len, data, n);
	b->len += n;
	pthread_cond_signal(&b->c);
	pthread_mutex_unlock(&b->m);
	return n;
}
static size_t buf_get(struct sim_buf *b, void *data, size_t n, TickType_t ms)
{
	int64_t end = clock_us() + ms * 1000LL;
	pthread_mutex_lock(&b->m);
	while (!b->len && n && cond_wait(&b->c, &b->m, ms, end)) {}
	if (n > b->len) n = b->len;
	memcpy(data, b->d, n);
	memmove(b->d, b->d + n, b->len - n);
	b->len -= n;
	pthread_mutex_unlock(&b->m);
	return n;
}
StreamBufferHandle_t xStreamBufferCreateWithCaps(size_t n, size_t trigger, int caps) { return buf_new(n, 1); }
size_t xStreamBufferSend(StreamBufferHandle_t b, const void *data, size_t n, TickType_t ms) { return buf_put(b, data, n); }
size_t xStreamBufferReceive(StreamBufferHandle_t b, void *data, size_t n, TickType_t ms) { return buf_get(b, data, n, ms); }
void xStreamBufferReset(StreamBufferHandle_t b)
{
	pthread_mutex_lock(&b->m);
	b->len = 0;
	pthread_mutex_unlock(&b->m);
}
QueueHandle_t xQueueCreate(size_t n, size_t item) { return buf_new(n, item); }
int xQueueSend(QueueHandle_t q, const void *item, TickType_t ms) { return buf_put(q, item, q->item) == q->item; }
int xQueueReceive(QueueHandle_t q, void *item, TickType_t ms) { return buf_get(q, item, q->item, ms) == q->item; }
size_t uxQueueSpacesAvailable(QueueHandle_t q)
{
	pthread_mutex_lock(&q->m);
	size_t n = (q->size - q->len) / q->item;
	pthread_mutex_unlock(&q->m);
	return n;
}

/* ---------- the speaker and the microphone ---------- */

#define DMA 1440 /* frames */
struct sim_codec {
	bool open;
	int vol;
};
static struct sim_codec speaker, microphone;
static pthread_mutex_t ear = PTHREAD_MUTEX_INITIALIZER;
static int16_t dma[DMA]; /* what sounds next first; a stop leaves it */
static int dma_free;     /* pieces at the end that a write may fill */
static int64_t dma_at;   /* played up to here, µs */
static struct {
	int first, last, ms; /* when the answer sounded, and for how long */
} sounds[256];
static int mic_opened, mic_fail;

/* under `ear`: the clock moved on */
static void dma_play(void)
{
	int64_t now = esp_timer_get_time();
	int n = (int)((now - dma_at) * 16 / 1000);
	if (!speaker.open || n <= 0) return;
	dma_at += n * 1000LL / 16;
	for (int i = 0; i < n && i < DMA; i++) {
		int id = dma[i];
		if (!id || !speaker.vol) continue;
		if (!sounds[id].ms) sounds[id].first = now_ms();
		sounds[id].last = now_ms();
		sounds[id].ms++; /* frames; made ms when asked */
	}
	if (n > DMA) n = DMA;
	memmove(dma, dma + n, (DMA - n) * sizeof(dma[0]));
	memset(dma + DMA - n, 0, n * sizeof(dma[0])); /* auto_clear */
	dma_free = dma_free + n > DMA ? DMA : dma_free + n;
}
esp_codec_dev_handle_t bsp_audio_codec_speaker_init(void) { return &speaker; }
esp_codec_dev_handle_t bsp_audio_codec_microphone_init(void) { return &microphone; }
int esp_codec_dev_open(esp_codec_dev_handle_t d, esp_codec_dev_sample_info_t *fs)
{
	if (d == &microphone && mic_fail) return -1;
	usleep(5000);
	pthread_mutex_lock(&ear);
	if ((d == &speaker ? microphone : speaker).open) {
		fprintf(stderr, "both codecs are open\n");
		abort();
	}
	d->open = true;
	if (d == &speaker) {
		dma_at = esp_timer_get_time();
		dma_free = 0;
	} else mic_opened = now_ms();
	pthread_mutex_unlock(&ear);
	return 0;
}
int esp_codec_dev_close(esp_codec_dev_handle_t d)
{
	pthread_mutex_lock(&ear);
	if (d == &speaker) dma_play();
	d->open = false;
	pthread_mutex_unlock(&ear);
	usleep(3000);
	return 0;
}
int esp_codec_dev_write(esp_codec_dev_handle_t d, void *data, int n)
{
	const int16_t *s = data;
	for (int left = n / 4; left > 0;) {
		pthread_mutex_lock(&ear);
		dma_play();
		int k = left < dma_free ? left : dma_free;
		for (int i = 0; i < k; i++, s += 2) dma[DMA - dma_free + i] = *s;
		dma_free -= k;
		left -= k;
		pthread_mutex_unlock(&ear);
		if (left) usleep(1000);
	}
	return 0;
}
int esp_codec_dev_read(esp_codec_dev_handle_t d, void *data, int n)
{
	static int64_t due;
	int16_t *s = data;
	int64_t now = esp_timer_get_time();
	if (now - due > 100000) due = now; /* a new recording */
	due += n / 64 * 1000;
	if (due > now) usleep((useconds_t)(due - now));
	for (int i = 0; i < n / 2; i++) s[i] = (int16_t)(now_ms() / 4); /* never 0 here */
	return 0;
}
int esp_codec_dev_set_out_vol(esp_codec_dev_handle_t d, int vol)
{
	pthread_mutex_lock(&ear);
	dma_play();
	d->vol = vol;
	pthread_mutex_unlock(&ear);
	return 0;
}
int esp_codec_dev_set_vol_curve(esp_codec_dev_handle_t d, esp_codec_dev_vol_curve_t *curve) { return 0; }
int esp_codec_dev_set_in_gain(esp_codec_dev_handle_t d, float db) { return 0; }
esp_err_t bsp_i2c_init(void) { return 0; }
esp_err_t bsp_audio_init(const i2s_std_config_t *cfg) { return 0; }

/* ---------- the screen, and yena at the other end ---------- */

static char mood_now[16], toast_now[64];
static int mood_at;
static bool asks_open, asks_question;
static char answer_given[64];
void ui_mood(const char *m)
{
	if (strcmp(mood_now, m ? m : "")) mood_at = now_ms();
	strlcpy(mood_now, m ? m : "", sizeof(mood_now));
}
void ui_busy(bool on) {}
void ui_toast(const char *t) { strlcpy(toast_now, t, sizeof(toast_now)); }
void ui_wake(void) {}
bool ui_ask_open(void) { return asks_open; }
bool ui_ask_is_question(void) { return asks_open && asks_question; }
void ui_ask_other(const char *t) { strlcpy(answer_given, t, sizeof(answer_given)); }
void ui_chat_state(chat_state_t s, const char *title, bool on) {}
void ui_chat_show(void) {}
void ui_wifi_state(wifi_ui_t s, const char *ssid) {}
void ui_yena_state(int step, bool busy, const char *text) {}
void ui_pairing(const char *code, const char *srv, bool by_user) {}
bool wifi_is_up(void) { return true; }
const char *wifi_ssid(void) { return "net"; }
bool link_online(void) { return online; }
bool link_pairing(bool *by_user)
{
	if (by_user) *by_user = false;
	return false;
}
int link_step(void) { return 4; }
void ota_confirm(void) {}
void ui_voice(bool on) {}
void ui_ask_close(const char *id) {}
void store_set_i32(const char *key, int32_t v) {}

/* What yena got: r(ec), e(nd), c(ancel), h(ush), s(top), and the audio of each recording. */
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static char got[256];
static int rec_n[64], recs, rec_bytes[64], rec_first[64], stray;
static int slow_ms; /* the network takes this long for every send */
static bool rec_open;
static void note(char c)
{
	size_t n = strlen(got);
	if (n < sizeof(got) - 1) got[n] = c, got[n + 1] = 0;
}
bool link_send(const cJSON *j)
{
	if (slow_ms) usleep(slow_ms * 1000);
	pthread_mutex_lock(&mu);
	const char *t = jstr(j, "t");
	if (strcmp(t, "rec") == 0) {
		rec_open = cJSON_IsTrue(cJSON_GetObjectItem(j, "on"));
		if (rec_open) {
			rec_n[++recs] = cJSON_GetObjectItem(j, "n")->valueint;
			note('r');
		} else note(cJSON_IsTrue(cJSON_GetObjectItem(j, "cancel")) ? 'c' : 'e');
	} else if (strcmp(t, "hush") == 0) note('h');
	else if (strcmp(t, "stop") == 0) note('s');
	pthread_mutex_unlock(&mu);
	return true;
}
bool link_send_audio(const uint8_t *pcm, size_t len)
{
	if (slow_ms) usleep(slow_ms * 1000);
	pthread_mutex_lock(&mu);
	if (!rec_open) stray++;
	if (!rec_bytes[recs]) rec_first[recs] = *(const int16_t *)(const void *)pcm * 4;
	rec_bytes[recs] += len;
	pthread_mutex_unlock(&mu);
	return true;
}

/* ---------- the steps of a test ---------- */

static int fails;
static const char *name;
#define CHECK(ok, ...)                                                                                       \
	do {                                                                                                     \
		if (!(ok)) fails++, printf("FAIL %s, line %d: %s; ", name, __LINE__, #ok), printf(__VA_ARGS__), printf("\n"); \
	} while (0)

static void msg(const char *json) { app_post(EV_LINK_MSG, 0, cJSON_Parse(json)); }
/* as link.c: the gate first, then the app; n 0: a yena that does not say which */
static void heard(int n)
{
	char s[80];
	if (n) snprintf(s, sizeof(s), "{\"t\":\"heard\",\"x\":\"word %d\",\"n\":%d}", n, n);
	else strcpy(s, "{\"t\":\"heard\",\"x\":\"word\"}");
	audio_heard(n);
	msg(s);
}
static void speech(int id, int ms)
{
	static int16_t pcm[1600];
	for (int i = 0; i < 1600; i++) pcm[i] = (int16_t)id;
	for (; ms > 0; ms -= 100) audio_speech((uint8_t)id, (const uint8_t *)pcm, 3200);
}
static void speech_end(int id) { audio_speech((uint8_t)id, NULL, 0); }
static void sleep_ms(int ms) { usleep(ms * 1000); }
/* as talk_key.c */
static int press(void)
{
	int t = now_ms();
	app_post(EV_TALK, 1 + audio_interrupt(), NULL);
	return t;
}
static void let_go(void) { app_post(EV_TALK, 0, NULL); }
static void tap(void)
{
	press();
	sleep_ms(80);
	let_go();
}
static int sounded(int id) /* ms */
{
	pthread_mutex_lock(&ear);
	dma_play();
	int ms = sounds[id].ms / 16;
	pthread_mutex_unlock(&ear);
	return ms;
}
/* Says something; the recording's number. */
static int say(void)
{
	press();
	sleep_ms(400);
	let_go();
	sleep_ms(120);
	return rec_n[recs];
}
static void begin(const char *n)
{
	name = n;
	asks_open = asks_question = false;
	slow_ms = 0;
	msg("{\"t\":\"chat\",\"state\":\"idle\",\"title\":\"\"}");
	app_post(EV_LINK_STATE, LINK_ONLINE, NULL);
	msg("{\"t\":\"voice\",\"mode\":\"on\"}");
	sleep_ms(200);
	got[0] = toast_now[0] = answer_given[0] = 0;
	memset(sounds, 0, sizeof(sounds));
	printf("%s\n", n);
}

static void app_run(void *arg)
{
	app_event_t ev;
	for (;;)
		if (xQueueReceive(queue, &ev, 1000) == pdTRUE) handle(&ev);
}

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	started = clock_us() - 1000000;
	queue = xQueueCreate(QUEUE_LEN, sizeof(app_event_t));
	strcpy(server, "https://yena.example");
	screen = S_CHAT;
	audio_init(70);
	TaskHandle_t t;
	xTaskCreatePinnedToCore(app_run, "app", 0, NULL, 0, &t, 0);

	begin("a hold in the middle of an answer silences and records in one press");
	heard(say());
	speech(1, 3000);
	sleep_ms(1000);
	CHECK(sounded(1) > 500, "%d ms", sounded(1));
	CHECK(!strcmp(mood_now, "speaking"), "%s", mood_now);
	int at = press();
	sleep_ms(30);
	CHECK(!strcmp(mood_now, "listening") && mood_at - at <= 30, "%s after %d ms", mood_now, mood_at - at);
	speech(1, 500); /* on its way when the key went down */
	sleep_ms(470);
	CHECK(sounds[1].last - at <= 45, "sounded %d ms on", sounds[1].last - at);
	CHECK(mic_opened - at <= 60, "the microphone after %d ms", mic_opened - at);
	printf("  silent after %d ms, records after %d ms\n", sounds[1].last - at, mic_opened - at);
	let_go();
	speech(1, 300);
	sleep_ms(150);
	CHECK(!strcmp(got, "rere"), "%s", got);
	CHECK(rec_bytes[recs] >= 420 * 32 && rec_bytes[recs] <= 520 * 32, "%d ms", rec_bytes[recs] / 32);
	CHECK(rec_first[recs] - at <= 90, "from %d ms", rec_first[recs] - at);
	int was = sounded(1);
	heard(rec_n[recs]);
	speech(1, 300); /* even later */
	speech_end(1);
	speech(2, 500);
	speech_end(2);
	sleep_ms(1200);
	CHECK(sounded(1) == was, "%d ms of the old answer more", sounded(1) - was);
	CHECK(sounded(2) >= 480, "%d ms", sounded(2));
	CHECK(!strcmp(mood_now, "thinking"), "%s", mood_now);

	begin("a press before the first word: nothing of that answer is ever heard");
	heard(say());
	press();
	sleep_ms(100);
	speech(3, 600);
	speech_end(3);
	sleep_ms(300);
	let_go();
	sleep_ms(120);
	speech(3, 600);
	speech(4, 600); /* one the pin has not seen begin */
	sleep_ms(500);
	CHECK(!sounded(3) && !sounded(4), "%d, %d ms", sounded(3), sounded(4));
	heard(rec_n[recs]);
	speech(5, 400);
	speech_end(5);
	sleep_ms(900);
	CHECK(sounded(5) >= 380 && !sounded(3) && !sounded(4), "%d ms", sounded(5));

	begin("a press before the speaker has enough to start");
	heard(say());
	speech(6, 200);
	sleep_ms(100);
	tap();
	speech(6, 600);
	sleep_ms(500);
	CHECK(!sounded(6), "%d ms", sounded(6));
	CHECK(!strcmp(got, "rerc") && !toast_now[0], "%s, %s", got, toast_now);

	begin("a press at the very end of an answer");
	heard(say());
	speech(7, 400);
	speech_end(7);
	sleep_ms(480);
	CHECK(sounded(7) > 200, "%d ms", sounded(7));
	at = press();
	sleep_ms(500);
	let_go();
	sleep_ms(150);
	CHECK(sounds[7].last - at <= 45, "%d ms on", sounds[7].last - at);
	CHECK(rec_bytes[recs] >= 420 * 32, "%d ms", rec_bytes[recs] / 32);
	was = sounded(7);
	heard(rec_n[recs]);
	speech(8, 400);
	speech_end(8);
	sleep_ms(1000);
	CHECK(sounded(7) == was, "the DMA kept %d ms of the old answer", sounded(7) - was);
	CHECK(sounded(8) >= 380, "%d ms", sounded(8));

	begin("a tap while the chat works on: the speech ends, the work does not");
	heard(say());
	msg("{\"t\":\"chat\",\"state\":\"running\",\"title\":\"\"}");
	speech(9, 1500);
	sleep_ms(600);
	at = press();
	sleep_ms(80);
	let_go();
	sleep_ms(300);
	CHECK(sounds[9].last - at <= 45, "%d ms on", sounds[9].last - at);
	CHECK(!strcmp(got, "rerc") && !toast_now[0], "%s, %s", got, toast_now);
	speech(9, 500);
	sleep_ms(400);
	CHECK(sounds[9].last - at <= 45, "%d ms on", sounds[9].last - at);
	tap(); /* nothing sounds now: this one stops the answer, as before */
	sleep_ms(150);
	CHECK(!strcmp(got, "rercrcs") && !strcmp(toast_now, "Stopped"), "%s, %s", got, toast_now);

	begin("a hold while the chat works stops nothing");
	msg("{\"t\":\"chat\",\"state\":\"running\",\"title\":\"\"}");
	say();
	CHECK(!strcmp(got, "re") && !toast_now[0], "%s, %s", got, toast_now);

	begin("a tap with nothing to stop");
	sleep_ms(10);
	talk.hearing = talk.turn = false;
	tap();
	sleep_ms(150);
	CHECK(!strcmp(got, "rc") && strstr(toast_now, "Hold the key"), "%s, %s", got, toast_now);

	begin("a tap at once followed by a hold records the hold");
	heard(say());
	speech(10, 2000);
	sleep_ms(500);
	msg("{\"t\":\"chat\",\"state\":\"running\",\"title\":\"\"}");
	press();
	sleep_ms(40);
	let_go();
	sleep_ms(5);
	at = press();
	sleep_ms(500);
	CHECK(!strcmp(mood_now, "listening"), "%s", mood_now);
	let_go();
	sleep_ms(150);
	CHECK(!strcmp(got, "rercre"), "%s", got);
	CHECK(rec_first[recs] - at <= 140 && rec_bytes[recs] >= 340 * 32, "from %d ms, %d ms", rec_first[recs] - at, rec_bytes[recs] / 32);

	begin("many quick presses: each recording begins and ends once, nothing is stopped or spoken");
	heard(say());
	msg("{\"t\":\"chat\",\"state\":\"running\",\"title\":\"\"}");
	speech(11, 2000);
	sleep_ms(500);
	srandom(1);
	press();
	sleep_ms(30);
	let_go();
	for (int i = 0; i < 6; i++) {
		sleep_ms(1 + random() % 15);
		press();
		sleep_ms(1 + random() % 15);
		let_go();
		speech(11, 100);
	}
	sleep_ms(300);
	was = sounded(11);
	for (char *c = got; *c; c += 2) CHECK(c[0] == 'r' && (c[1] == 'c' || c[1] == 'e'), "%s", got);
	CHECK(!strchr(got, 's') && !toast_now[0], "%s, %s", got, toast_now);
	CHECK(!talk.held && !talk.recording && !talk.next, "held %d, recording %d", talk.held, talk.recording);
	heard(say());
	speech(12, 400);
	speech_end(12);
	sleep_ms(1000);
	CHECK(sounded(11) == was && sounded(12) >= 380, "%d, %d ms", sounded(11) - was, sounded(12));

	begin("a slow network holds up neither the silence nor the microphone");
	heard(say());
	speech(13, 3000);
	sleep_ms(500);
	slow_ms = 700;
	at = press();
	sleep_ms(900);
	CHECK(sounds[13].last - at <= 45 && mic_opened - at <= 60, "%d, %d ms", sounds[13].last - at, mic_opened - at);
	let_go();
	slow_ms = 0;
	sleep_ms(1000);
	CHECK(rec_first[recs] - at <= 90 && rec_bytes[recs] >= 800 * 32, "from %d ms, %d ms", rec_first[recs] - at, rec_bytes[recs] / 32);

	begin("the heard of the recording before does not let its answer in");
	int first = say();
	press();
	sleep_ms(400);
	let_go();
	sleep_ms(120);
	heard(first); /* a stall of the network: both were let go before it came */
	speech(14, 500);
	sleep_ms(500);
	CHECK(!sounded(14), "%d ms", sounded(14));
	CHECK(talk.hearing && talk.turn, "hearing %d, turn %d", talk.hearing, talk.turn);
	heard(rec_n[recs]);
	speech(15, 400);
	speech_end(15);
	sleep_ms(900);
	CHECK(sounded(15) >= 380 && !sounded(14), "%d, %d ms", sounded(15), sounded(14));

	begin("a yena that does not number its heard");
	say();
	heard(0);
	speech(16, 1500);
	sleep_ms(600);
	press();
	sleep_ms(100);
	heard(0); /* of the one before */
	speech(16, 300);
	sleep_ms(300);
	let_go();
	sleep_ms(120);
	was = sounded(16);
	heard(0);
	speech(16, 300);
	speech(17, 400);
	speech_end(17);
	sleep_ms(1000);
	CHECK(sounded(16) == was && sounded(17) >= 380, "%d, %d ms", sounded(16) - was, sounded(17));

	begin("a permission is not given by voice, but the press still silences");
	heard(say());
	speech(18, 2000);
	sleep_ms(500);
	asks_open = true;
	at = press();
	sleep_ms(400);
	let_go();
	sleep_ms(100);
	CHECK(sounds[18].last - at <= 45, "%d ms on", sounds[18].last - at);
	CHECK(!strcmp(got, "reh") && !strcmp(toast_now, "Allow or deny first"), "%s, %s", got, toast_now);

	begin("a refused press leaves an answer that has not begun alone");
	heard(say());
	asks_open = true;
	tap();
	speech(19, 400);
	speech_end(19);
	sleep_ms(900);
	CHECK(sounded(19) >= 380, "%d ms", sounded(19));

	begin("a question is answered by voice, with the words of its own recording");
	first = say();
	asks_open = asks_question = true;
	press();
	sleep_ms(400);
	let_go();
	sleep_ms(120);
	heard(first);
	sleep_ms(30);
	CHECK(!answer_given[0], "%s", answer_given);
	heard(rec_n[recs]);
	sleep_ms(30);
	CHECK(!strncmp(answer_given, "word", 4) && atoi(answer_given + 5) == rec_n[recs], "%s", answer_given);

	begin("the microphone does not start");
	mic_fail = 1;
	say();
	mic_fail = 0;
	CHECK(!strcmp(got, "rc") && strstr(toast_now, "microphone"), "%s, %s", got, toast_now);

	begin("the connection goes while the key is down, and comes back");
	press();
	sleep_ms(400);
	app_post(EV_LINK_STATE, LINK_OFFLINE, NULL);
	sleep_ms(200);
	CHECK(!talk.held && !talk.recording && !talk.next, "held %d, recording %d", talk.held, talk.recording);
	let_go();
	begin("the first talk of a new connection");
	heard(say());
	speech(1, 400);
	speech_end(1);
	sleep_ms(900);
	CHECK(sounded(1) >= 380, "%d ms", sounded(1));

	CHECK(!stray, "%d pieces of audio outside a recording", stray);
	printf(fails ? "%d FAILED\n" : "all passed\n", fails);
	return fails != 0;
}
