#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "bsp/esp-bsp.h"
#include "app.h"
#include "audio.h"
#include "link.h"

static const char *TAG = "audio";

#define BYTES_PER_MS (AUDIO_RATE / 1000 * 2)
/* What one frame to yena carries. */
#define REC_CHUNK (100 * BYTES_PER_MS)
/* The recording waits here while the network is slow. */
#define REC_BUF (8000 * BYTES_PER_MS)
/* yena sends at most 4 s ahead of the speaker. */
#define PLAY_BUF (12000 * BYTES_PER_MS)
/* The speaker starts with this much at hand, so a late packet makes no gap. */
#define PLAY_FIRST (300 * BYTES_PER_MS)
#define STEP_MS 20
#define STEP (STEP_MS * BYTES_PER_MS)
/* The I2S driver's DMA holds 90 ms (6 pieces of 240 frames, its default). After a cut they still hold the old speech
 * and the bus plays them first when it starts again: that many steps of silence at no volume push them out. */
#define FLUSH_STEPS 5

/* The working buffers live in PSRAM: internal RAM is short, and an update needs a piece of it (ota.c). */
static struct {
	int16_t mic_in[STEP], mic_out[STEP / 2], spk_in[STEP / 2], spk_out[STEP]; /* a step, on both sides or one */
	uint8_t chunk[REC_CHUNK];
} *bufs;

static esp_codec_dev_handle_t spk, mic;
static SemaphoreHandle_t codec;   /* one of the two runs at a time: they share the I2S clocks */
static volatile int volume = 70;

/* The recording: the mic's task fills rec_buf, the sender's empties it into the link. */
static StreamBufferHandle_t rec_buf;
static TaskHandle_t mic_task, send_task;
static volatile bool rec_on, rec_filled, rec_failed, rec_drop;

/* The speech: a ring of PCM under play_mu (held for a copy only). */
static SemaphoreHandle_t play_mu;
static TaskHandle_t play_task;
static uint8_t *ring;
static size_t ring_at, ring_len;
static bool play_ended;            /* all of the speech is in the ring */
static uint8_t play_id;            /* the speech in the ring; 0 none */
static uint8_t cut_id;             /* the last one that was cut */
static volatile uint32_t cuts;     /* a speaker that started before the last cut stops */
static volatile bool sounding;     /* the speaker runs */
/* yena speaks only after it has heard a recording, and all comes in order: from a cut to the `heard` of the recording
 * that followed, every piece belongs to an old answer, also of one the pin has not seen begin. */
static bool gate;
static uint32_t rec_no;            /* the recording whose `heard` opens the gate; 0 none */

static bool start_bus(void)
{
	static bool up;
	if (up) return true;
	const i2s_std_config_t cfg = {
		.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_RATE),
		.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
		.gpio_cfg = {.mclk = BSP_I2S_MCLK, .bclk = BSP_I2S_SCLK, .ws = BSP_I2S_LCLK, .dout = BSP_I2S_DOUT, .din = BSP_I2S_DSIN},
	};
	if (bsp_i2c_init() != ESP_OK || bsp_audio_init(&cfg) != ESP_OK) {
		ESP_LOGE(TAG, "the audio bus does not start");
		return false;
	}
	up = true;
	return true;
}

/* The codec library takes an even number of channels only: both microphones, and the speech on both sides. */
static bool codec_open(esp_codec_dev_handle_t *dev, esp_codec_dev_handle_t (*make)(void))
{
	if (!start_bus()) return false;
	if (!*dev) *dev = make();
	esp_codec_dev_sample_info_t fs = {.sample_rate = AUDIO_RATE, .channel = 2, .bits_per_sample = 16};
	if (*dev && esp_codec_dev_open(*dev, &fs) == ESP_CODEC_DEV_OK) return true;
	ESP_LOGE(TAG, "the %s does not start", dev == &mic ? "microphone" : "speaker");
	if (*dev) esp_codec_dev_close(*dev);
	return false;
}

/* ---------- recording ---------- */

static void mic_run(void *arg)
{
	(void)arg;
	int16_t *in = bufs->mic_in, *out = bufs->mic_out;
	for (;;) {
		ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
		xSemaphoreTake(codec, portMAX_DELAY);
		bool ok = codec_open(&mic, bsp_audio_codec_microphone_init);
		if (ok) esp_codec_dev_set_in_gain(mic, 30);
		bool lost = false;
		for (int ms = 0; ok && rec_on && ms < AUDIO_REC_MAX_MS; ms += STEP_MS) {
			if (esp_codec_dev_read(mic, in, 2 * STEP) != ESP_CODEC_DEV_OK) {
				ok = false;
				break;
			}
			for (int i = 0; i < STEP / 2; i++) out[i] = (int16_t)((in[2 * i] + in[2 * i + 1]) / 2);
			if (xStreamBufferSend(rec_buf, out, STEP, 0) != STEP) lost = true;
		}
		if (mic) esp_codec_dev_close(mic);
		xSemaphoreGive(codec);
		if (lost) ESP_LOGW(TAG, "the network was too slow for the recording");
		rec_failed = !ok;
		rec_on = false; /* also at its longest: speech may come again */
		rec_filled = true;
	}
}

static void send_run(void *arg)
{
	(void)arg;
	uint8_t *chunk = bufs->chunk;
	for (;;) {
		ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
		size_t have = 0;
		bool sent = true;
		for (;;) {
			bool last = rec_filled; /* before the read: what is in the buffer after it is all there will be */
			size_t n = xStreamBufferReceive(rec_buf, chunk + have, REC_CHUNK - have, last ? 0 : pdMS_TO_TICKS(50));
			have += n;
			if (rec_drop) have = 0; /* a tap: nobody wants it */
			if (have == REC_CHUNK || (last && n == 0 && have > 0)) {
				/* offline meanwhile: the rest is thrown away, not waited for */
				sent = sent && link_send_audio(chunk, have);
				have = 0;
			} else if (last && n == 0) break;
		}
		app_post(EV_REC_DONE, rec_failed ? 1 : 0, NULL);
	}
}

int audio_rec_start(void)
{
	int was = audio_hush();
	xStreamBufferReset(rec_buf);
	rec_filled = rec_failed = rec_drop = false;
	rec_on = true;
	xTaskNotifyGive(mic_task);
	return was;
}

void audio_rec_send(void) { xTaskNotifyGive(send_task); }

void audio_rec_stop(bool drop)
{
	if (drop) rec_drop = true;
	rec_on = false;
}

/* ---------- speech ---------- */

void audio_speech(uint8_t id, const uint8_t *pcm, size_t len)
{
	if (!ring || !id) return;
	xSemaphoreTake(play_mu, portMAX_DELAY);
	bool take = gate && id != cut_id;
	if (take) {
		if (id != play_id) {
			play_id = id;
			ring_at = ring_len = 0;
			play_ended = false;
		}
		if (len == 0) play_ended = true;
		len &= ~(size_t)1;
		if (len > PLAY_BUF - ring_len) {
			ESP_LOGW(TAG, "speech comes faster than it plays");
			len = PLAY_BUF - ring_len;
		}
		size_t to = (ring_at + ring_len) % PLAY_BUF, first = PLAY_BUF - to;
		if (first > len) first = len;
		memcpy(ring + to, pcm, first);
		memcpy(ring, pcm + first, len - first);
		ring_len += len;
	}
	xSemaphoreGive(play_mu);
	if (take) xTaskNotifyGive(play_task);
}

/* Under play_mu. */
static int speech_now(void)
{
	return sounding || ring_len > 0 ? SPEECH_SOUNDS : play_id && !play_ended ? SPEECH_PAUSES : SPEECH_NONE;
}

/* Under play_mu. */
static void cut(void)
{
	if (play_id) cut_id = play_id;
	play_id = 0;
	ring_at = ring_len = 0;
	gate = false;
	rec_no = 0;
	cuts++;
}

int audio_hush(void)
{
	if (!ring) return SPEECH_NONE;
	xSemaphoreTake(play_mu, portMAX_DELAY);
	int was = speech_now();
	cut();
	xSemaphoreGive(play_mu);
	return was;
}

int audio_interrupt(void)
{
	if (!ring) return SPEECH_NONE;
	xSemaphoreTake(play_mu, portMAX_DELAY);
	int was = speech_now();
	if (was == SPEECH_SOUNDS) cut();
	xSemaphoreGive(play_mu);
	return was;
}

void audio_expect(uint32_t no)
{
	if (!ring) return;
	xSemaphoreTake(play_mu, portMAX_DELAY);
	rec_no = no;
	xSemaphoreGive(play_mu);
}

void audio_heard(uint32_t no)
{
	if (!ring) return;
	xSemaphoreTake(play_mu, portMAX_DELAY);
	/* a yena before pin 0.11.7 does not say which recording it heard */
	if (rec_no && (!no || no == rec_no)) gate = true;
	xSemaphoreGive(play_mu);
}

void audio_new_link(void)
{
	audio_hush();
	if (!ring) return;
	xSemaphoreTake(play_mu, portMAX_DELAY);
	cut_id = 0;
	xSemaphoreGive(play_mu);
}

/* Up to n bytes of the speech; *over: nothing more will come. */
static size_t ring_take(uint8_t *out, size_t n, bool *over)
{
	xSemaphoreTake(play_mu, portMAX_DELAY);
	if (n > ring_len) n = ring_len;
	size_t first = PLAY_BUF - ring_at;
	if (first > n) first = n;
	memcpy(out, ring + ring_at, first);
	memcpy(out + first, ring, n - first);
	ring_at = (ring_at + n) % PLAY_BUF;
	ring_len -= n;
	*over = play_ended && ring_len == 0;
	xSemaphoreGive(play_mu);
	return n;
}

/* *cut_no: `cuts` as this speech begins. */
static bool play_ready(uint32_t *cut_no)
{
	xSemaphoreTake(play_mu, portMAX_DELAY);
	*cut_no = cuts;
	bool r = ring_len >= PLAY_FIRST || (ring_len > 0 && play_ended);
	xSemaphoreGive(play_mu);
	return r;
}

static void play_run(void *arg)
{
	(void)arg;
	int16_t *mono = bufs->spk_in, *out = bufs->spk_out;
	bool stale = false; /* the DMA holds the end of a speech that was cut */
	uint32_t mine;
	for (;;) {
		ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
		if (!play_ready(&mine)) continue;
		xSemaphoreTake(codec, portMAX_DELAY);
		/* a recording held the codec: what waited may be cut by now */
		if (!play_ready(&mine)) {
			xSemaphoreGive(codec);
			continue;
		}
		bool ok = codec_open(&spk, bsp_audio_codec_speaker_init);
		int vol = -1;
		if (ok) {
			sounding = true;
			/* the library's curve ends at 0 dB, too quiet for this speaker: 70 (the default) is its old top, the rest
			 * is gain that clips the loudest speech */
			esp_codec_dev_vol_map_t map[] = {{.vol = 0, .db_value = -40.0f}, {.vol = 70, .db_value = 0.0f}, {.vol = 100, .db_value = 12.0f}};
			esp_codec_dev_set_vol_curve(spk, &(esp_codec_dev_vol_curve_t){.vol_map = map, .count = 3});
			app_post(EV_SPEECH, 1, NULL);
		} else audio_hush();
		if (ok && stale) {
			esp_codec_dev_set_out_vol(spk, 0);
			memset(out, 0, 2 * STEP);
			for (int i = 0; i < FLUSH_STEPS && cuts == mine; i++) esp_codec_dev_write(spk, out, 2 * STEP);
			stale = false;
		}
		/* a pause in the speech (yena works on) of over half a second lets the speaker go */
		for (int quiet = 0; ok && cuts == mine && quiet < 500;) {
			if (vol != volume) esp_codec_dev_set_out_vol(spk, vol = volume);
			bool over;
			size_t n = ring_take((uint8_t *)mono, STEP, &over);
			memset((uint8_t *)mono + n, 0, STEP - n);
			for (int i = 0; i < STEP / 2; i++) out[2 * i] = out[2 * i + 1] = mono[i];
			if (esp_codec_dev_write(spk, out, 2 * STEP) != ESP_CODEC_DEV_OK) break;
			quiet = n ? 0 : quiet + STEP_MS;
			if (over && quiet >= 100) break; /* the last of it has left the DMA */
		}
		if (ok && cuts != mine) {
			/* the codec keeps this volume when it opens again, until the DMA is flushed */
			esp_codec_dev_set_out_vol(spk, 0);
			stale = true;
		}
		if (spk) esp_codec_dev_close(spk);
		sounding = false;
		xSemaphoreGive(codec);
		if (ok) app_post(EV_SPEECH, 0, NULL);
		/* speech that came while this one ended */
		if (play_ready(&mine)) xTaskNotifyGive(play_task);
	}
}

void audio_volume(int pct) { volume = pct < 0 ? 0 : pct > 100 ? 100 : pct; }

void audio_init(int vol)
{
	audio_volume(vol);
	codec = xSemaphoreCreateMutex();
	play_mu = xSemaphoreCreateMutex();
	rec_buf = xStreamBufferCreateWithCaps(REC_BUF, 1, MALLOC_CAP_SPIRAM);
	uint8_t *mem = heap_caps_malloc(PLAY_BUF, MALLOC_CAP_SPIRAM);
	bufs = heap_caps_malloc(sizeof(*bufs), MALLOC_CAP_SPIRAM);
	/* the sound under the panel's sender (7) and the app (6) would stutter with them: over both, they mostly wait */
	bool ok = codec && play_mu && rec_buf && mem && bufs && xTaskCreatePinnedToCore(play_run, "speaker", 4096, NULL, 9, &play_task, CORE_SYS) == pdPASS &&
		xTaskCreatePinnedToCore(send_run, "rec_send", 4096, NULL, 5, &send_task, CORE_SYS) == pdPASS &&
		xTaskCreatePinnedToCore(mic_run, "mic", 4096, NULL, 9, &mic_task, CORE_SYS) == pdPASS;
	if (!ok) {
		ESP_LOGE(TAG, "no memory for the audio");
		abort();
	}
	ring = mem;
}
