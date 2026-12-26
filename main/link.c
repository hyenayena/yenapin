#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_websocket_client.h"
#include "esp_crt_bundle.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "sodium.h"
#include "app.h"
#include "store.h"
#include "proto.h"
#include "link.h"
#include "plog.h"
#include "audio.h"

static const char *TAG = "link";

typedef enum { HS_NONE, HS_PAIR_SENT, HS_PAIR_PROVED, HS_HELLO_SENT, HS_AUTH, HS_ONLINE } hs_t;

/* A sealed frame that begins with this byte is audio (PROTOCOL.md, Voice); JSON begins with '{'. */
#define AUDIO_MARK 0x01
#define AUDIO_FRAME_MAX 3200

#define CODE_TTL_US (9LL * 60 * 1000000)

static esp_websocket_client_handle_t ws;
/* Held while a message is sealed and sent, and while the client goes away. Never taken by the client's own task: it
 * runs on_ws holding the client's lock, which a sender waits for with mu in its hand (each waited for the other until
 * the send timed out, and its lost frame broke the sealed channel). */
static SemaphoreHandle_t mu;
static hs_t hs = HS_NONE;
static bool running = false;
static proto_eph_t eph;
static proto_channel_t ch;
static uint8_t nonce_d[PROTO_NONCE];
static uint8_t pair_ky[32], pair_dk[32];
static char code[PROTO_CODE_LEN + 1];
static int64_t code_at = 0;
static char dev[65];
static uint8_t dkey[32];
static bool have_key = false;
static enum { AGAIN_NO, AGAIN_USER, AGAIN_UNKNOWN } again; /* pairs although it has a key: asked to, or yena does not know it */
static uint8_t *rx_buf, *tx_buf;
static int rx_op = 0;
static size_t rx_len = 0;
static bool rx_drop = false;

static void load_key(void)
{
	have_key = store_get_str("dev", dev, sizeof(dev)) && store_get_blob("dkey", dkey, sizeof(dkey));
}

bool link_paired(void) { return have_key; }

void link_pair_again(bool on)
{
	again = on ? AGAIN_USER : AGAIN_NO;
	code[0] = 0;
}

bool link_pairing(bool *by_user)
{
	if (by_user) *by_user = have_key && again == AGAIN_USER;
	return !have_key || again != AGAIN_NO;
}

void link_forget(void)
{
	store_erase("dev");
	store_erase("dkey");
	sodium_memzero(dkey, sizeof(dkey));
	dev[0] = 0;
	have_key = false;
	again = AGAIN_NO;
}

static void send_text_json(cJSON *j)
{
	char *s = cJSON_PrintUnformatted(j);
	if (s) {
		esp_websocket_client_send_text(ws, s, strlen(s), pdMS_TO_TICKS(5000));
		cJSON_free(s);
	}
	cJSON_Delete(j);
}

static void add_b64(cJSON *j, const char *key, const uint8_t *bin, size_t len)
{
	char buf[64];
	proto_b64_enc(bin, len, buf, sizeof(buf));
	cJSON_AddStringToObject(j, key, buf);
}

static bool get_b64(const cJSON *j, const char *key, uint8_t *out, size_t len)
{
	const cJSON *v = cJSON_GetObjectItemCaseSensitive(j, key);
	return cJSON_IsString(v) && proto_b64_dec(v->valuestring, out, len) == (int)len;
}

static const char *fw_version(void) { return esp_app_get_description()->version; }

static void send_hello(void)
{
	proto_eph_new(&eph);
	proto_random(nonce_d, sizeof(nonce_d));
	cJSON *j = cJSON_CreateObject();
	cJSON_AddStringToObject(j, "t", "hello");
	cJSON_AddNumberToObject(j, "v", 1);
	cJSON_AddStringToObject(j, "dev", dev);
	add_b64(j, "e", eph.pk, 32);
	add_b64(j, "n", nonce_d, sizeof(nonce_d));
	hs = HS_HELLO_SENT;
	send_text_json(j);
}

static void send_pair(void)
{
	int64_t now = esp_timer_get_time();
	if (!code[0] || now - code_at > CODE_TTL_US) {
		proto_pair_code(code);
		code_at = now;
	}
	proto_eph_new(&eph);
	uint8_t id[8];
	proto_random(id, sizeof(id));
	char id_hex[17];
	sodium_bin2hex(id_hex, sizeof(id_hex), id, sizeof(id));
	cJSON *j = cJSON_CreateObject();
	cJSON_AddStringToObject(j, "t", "pair");
	cJSON_AddNumberToObject(j, "v", 1);
	cJSON_AddStringToObject(j, "id", id_hex);
	add_b64(j, "e", eph.pk, 32);
	if (have_key) {
		/* which pin of yena's this already is, with a proof that it has the key: it keeps its name there */
		char e[64], msg[80];
		uint8_t mac[32];
		proto_b64_enc(eph.pk, 32, e, sizeof(e));
		snprintf(msg, sizeof(msg), "again:%s", e);
		proto_hmac(dkey, msg, mac);
		cJSON_AddStringToObject(j, "was", dev);
		add_b64(j, "wm", mac, 32);
	}
	cJSON_AddStringToObject(j, "fw", fw_version());
	hs = HS_PAIR_SENT;
	send_text_json(j);
	app_post(EV_LINK_STATE, LINK_PAIRING, app_strdup(code));
}

static bool seal_send_bytes(const uint8_t *msg, size_t len, int timeout_ms)
{
	if (len + PROTO_TAG > PROTO_MAX_FRAME) return false;
	size_t n = proto_seal(&ch, msg, len, tx_buf);
	return esp_websocket_client_send_bin(ws, (const char *)tx_buf, n, pdMS_TO_TICKS(timeout_ms)) == (int)n;
}

static bool seal_send(const cJSON *msg)
{
	char *s = cJSON_PrintUnformatted(msg);
	if (!s) return false;
	bool ok = seal_send_bytes((const uint8_t *)s, strlen(s), 5000);
	cJSON_free(s);
	return ok;
}

static void on_text(const char *s, size_t len)
{
	cJSON *j = cJSON_ParseWithLength(s, len);
	if (!j) return;
	const cJSON *t = cJSON_GetObjectItemCaseSensitive(j, "t");
	const char *type = cJSON_IsString(t) ? t->valuestring : "";
	uint8_t peer[32];

	if (strcmp(type, "pair-wait") == 0 && hs == HS_PAIR_SENT && get_b64(j, "e", peer, 32)) {
		uint8_t kd[32], mac[32];
		if (proto_pair_keys(&eph, peer, code, kd, pair_ky, pair_dk)) {
			proto_hmac(kd, "device", mac);
			cJSON *p = cJSON_CreateObject();
			cJSON_AddStringToObject(p, "t", "pair-proof");
			add_b64(p, "m", mac, 32);
			hs = HS_PAIR_PROVED;
			send_text_json(p);
		}
		sodium_memzero(kd, sizeof(kd));
	} else if (strcmp(type, "paired") == 0 && hs == HS_PAIR_PROVED) {
		const cJSON *d = cJSON_GetObjectItemCaseSensitive(j, "dev");
		uint8_t m[32], want[32];
		char msg[80];
		if (cJSON_IsString(d) && strlen(d->valuestring) < sizeof(dev) && get_b64(j, "m", m, 32)) {
			snprintf(msg, sizeof(msg), "yena:%s", d->valuestring);
			proto_hmac(pair_ky, msg, want);
			if (sodium_memcmp(m, want, 32) == 0) {
				strlcpy(dev, d->valuestring, sizeof(dev));
				memcpy(dkey, pair_dk, 32);
				store_set_str("dev", dev);
				store_set_blob("dkey", dkey, 32);
				have_key = true;
				again = AGAIN_NO;
				code[0] = 0;
				app_post(EV_LINK_STATE, LINK_PAIRED, NULL);
				send_hello();
			} else {
				ESP_LOGW(TAG, "pairing confirmation does not match");
				app_post(EV_LINK_STATE, LINK_ERROR, app_strdup("The server could not prove the pairing"));
			}
		}
		sodium_memzero(pair_ky, sizeof(pair_ky));
		sodium_memzero(pair_dk, sizeof(pair_dk));
	} else if (strcmp(type, "hello") == 0 && hs == HS_HELLO_SENT && get_b64(j, "e", peer, 32)) {
		uint8_t ny[PROTO_NONCE];
		if (get_b64(j, "n", ny, sizeof(ny)) && proto_session(&eph, peer, dkey, dev, nonce_d, ny, &ch)) {
			cJSON *a = cJSON_CreateObject();
			cJSON_AddStringToObject(a, "t", "auth");
			cJSON_AddStringToObject(a, "fw", fw_version());
			cJSON_AddNumberToObject(a, "logs", plog_count());
			if (plog_full()) cJSON_AddTrueToObject(a, "push");
			cJSON_AddBoolToObject(a, "debug", store_get_i32("debug", 0) != 0);
			cJSON_AddTrueToObject(a, "voice");
			hs = HS_AUTH;
			app_post(EV_LINK_STEP, 0, NULL);
			seal_send(a);
			cJSON_Delete(a);
		}
	} else if (strcmp(type, "error") == 0) {
		const cJSON *c = cJSON_GetObjectItemCaseSensitive(j, "code");
		const char *cs = cJSON_IsString(c) ? c->valuestring : "";
		ESP_LOGW(TAG, "server error %s", cs);
		/* The key stays even now: yena may only be unable to find it for a while, and this frame is not sealed. The
		 * pin offers a code, and tries the key again once that has run out or after a sleep. */
		if (strcmp(cs, "unknown-device") == 0 && hs == HS_HELLO_SENT) {
			again = AGAIN_UNKNOWN;
			app_post(EV_LINK_STATE, LINK_UNPAIRED, NULL);
		} else if (strcmp(cs, "expired") == 0) {
			code[0] = 0;
			again = AGAIN_NO;
		} else {
			const cJSON *x = cJSON_GetObjectItemCaseSensitive(j, "x");
			app_post(EV_LINK_STATE, LINK_ERROR, app_strdup(cJSON_IsString(x) ? x->valuestring : cs));
		}
	}
	cJSON_Delete(j);
}

#define ROOM_TO_PARSE (100 * 1024) /* less than is left with two props' pictures there */

static void on_binary(const uint8_t *data, size_t len)
{
	if (hs != HS_AUTH && hs != HS_ONLINE) return;
	uint8_t *pt = heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM);
	for (int i = 0; !pt && i < 50; i++) {
		vTaskDelay(pdMS_TO_TICKS(10));
		pt = heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM);
	}
	if (!pt) {
		ESP_LOGE(TAG, "no memory for a frame of %u bytes", (unsigned)len); /* the next one will not authenticate */
		return;
	}
	int n = proto_open(&ch, data, len, pt); /* only this task opens frames */
	if (n < 0) {
		ESP_LOGW(TAG, "frame does not authenticate");
		free(pt);
		hs = HS_NONE;
		app_post(EV_LINK_STATE, LINK_ERROR, app_strdup("The secure channel failed"));
		return;
	}
	if (n >= 2 && pt[0] == AUDIO_MARK) {
		if (hs == HS_ONLINE) audio_speech(pt[1], pt + 2, n - 2);
		free(pt);
		return;
	}
	/* yena sends much at once after connecting, and parsed it is many times as big (400 KB were waiting for the app at
	 * once): let the app take what is there first. yena waits meanwhile. */
	for (int i = 0; i < 100 && heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < ROOM_TO_PARSE; i++) vTaskDelay(pdMS_TO_TICKS(10));
	cJSON *j = cJSON_ParseWithLength((const char *)pt, n);
	free(pt);
	if (!j) return;
	const cJSON *t = cJSON_GetObjectItemCaseSensitive(j, "t");
	if (hs == HS_AUTH && cJSON_IsString(t) && strcmp(t->valuestring, "ready") == 0) {
		hs = HS_ONLINE;
		const cJSON *name = cJSON_GetObjectItemCaseSensitive(j, "name");
		app_post(EV_LINK_STATE, LINK_ONLINE, app_strdup(cJSON_IsString(name) ? name->valuestring : "pin"));
	}
	/* here and not in the app's task: the speech that follows must find the gate open */
	if (cJSON_IsString(t) && strcmp(t->valuestring, "heard") == 0) {
		const cJSON *no = cJSON_GetObjectItemCaseSensitive(j, "n");
		audio_heard(cJSON_IsNumber(no) ? (uint32_t)no->valuedouble : 0);
	}
	app_post(EV_LINK_MSG, 0, j);
}

static void on_ws(void *arg, esp_event_base_t base, int32_t id, void *data)
{
	esp_websocket_event_data_t *d = data;
	switch (id) {
	case WEBSOCKET_EVENT_CONNECTED:
		ESP_LOGI(TAG, "connected");
		rx_len = 0;
		rx_drop = false;
		if (code[0] && esp_timer_get_time() - code_at > CODE_TTL_US) again = AGAIN_NO; /* nobody typed it: back to the key */
		if (have_key && again == AGAIN_NO) send_hello();
		else send_pair();
		app_post(EV_LINK_STEP, 0, NULL);
		break;
	case WEBSOCKET_EVENT_DISCONNECTED: /* the client connects again by itself */
	case WEBSOCKET_EVENT_CLOSED:
		hs = HS_NONE;
		if (!running) break;
		app_post(EV_LINK_STATE, LINK_OFFLINE, NULL);
		/* closed by yena (a pairing code that ran out, a restart): the client has ended, the app starts a new one */
		if (id == WEBSOCKET_EVENT_CLOSED) app_post(EV_LINK_STATE, LINK_ERROR, app_strdup("Yena closed the connection"));
		break;
	case WEBSOCKET_EVENT_DATA:
		if (d->op_code == 0x08 || d->op_code == 0x09 || d->op_code == 0x0A) break;
		if (d->payload_offset == 0) {
			rx_op = d->op_code;
			rx_len = 0;
			rx_drop = d->payload_len > PROTO_MAX_FRAME;
		}
		if (rx_drop) break;
		if (rx_len + d->data_len > PROTO_MAX_FRAME) {
			rx_drop = true;
			break;
		}
		memcpy(rx_buf + rx_len, d->data_ptr, d->data_len);
		rx_len += d->data_len;
		if (d->payload_offset + d->data_len < d->payload_len) break;
		if (rx_op == 0x01) on_text((const char *)rx_buf, rx_len);
		else if (rx_op == 0x02) on_binary(rx_buf, rx_len);
		rx_len = 0;
		break;
	default:
		break;
	}
}

void link_init(void)
{
	mu = xSemaphoreCreateMutex();
	rx_buf = heap_caps_malloc(PROTO_MAX_FRAME, MALLOC_CAP_SPIRAM);
	tx_buf = heap_caps_malloc(PROTO_MAX_FRAME, MALLOC_CAP_SPIRAM);
	load_key();
}

static char *ws_uri(const char *server)
{
	const char *rest = server;
	const char *scheme = "wss://";
	if (strncmp(server, "https://", 8) == 0) rest = server + 8;
	else if (strncmp(server, "http://", 7) == 0) {
		rest = server + 7;
		scheme = "ws://";
	}
	size_t n = strlen(scheme) + strlen(rest) + 8;
	char *uri = malloc(n);
	if (!uri) return NULL;
	snprintf(uri, n, "%s%s", scheme, rest);
	size_t l = strlen(uri);
	while (l > 0 && uri[l - 1] == '/') uri[--l] = 0;
	strlcat(uri, "/pin", n);
	return uri;
}

void link_start(const char *server)
{
	link_stop();
	load_key();
	char *uri = ws_uri(server);
	if (!uri) return;
	esp_websocket_client_config_t cfg = {
		.uri = uri,
		.buffer_size = 4096,
		.task_stack = 8192,
		.reconnect_timeout_ms = 3000,
		.network_timeout_ms = 10000,
		/* Only while the screen is on (the pin sleeps without a connection): a ping a minute keeps NAT and yena's
		 * side open without waking the radio for nothing. */
		.ping_interval_sec = 60,
		.pingpong_timeout_sec = 150,
		.crt_bundle_attach = esp_crt_bundle_attach,
		.user_agent = FW_NAME,
	};
	ws = esp_websocket_client_init(&cfg);
	free(uri);
	if (!ws) return;
	esp_websocket_register_events(ws, WEBSOCKET_EVENT_ANY, on_ws, NULL);
	running = true;
	hs = HS_NONE;
	app_post(EV_LINK_STATE, LINK_CONNECTING, NULL);
	esp_websocket_client_start(ws);
}

void link_stop(void)
{
	if (!ws) return;
	running = false;
	hs = HS_NONE; /* nobody starts a send any more; one under way ends first */
	xSemaphoreTake(mu, portMAX_DELAY);
	esp_websocket_client_stop(ws);
	esp_websocket_client_destroy(ws);
	ws = NULL;
	hs = HS_NONE;
	xSemaphoreGive(mu);
}

bool link_online(void) { return ws && hs == HS_ONLINE; }

int link_step(void)
{
	if (!ws) return 0;
	switch (hs) {
	case HS_NONE: return 1;
	case HS_AUTH: return 3;
	case HS_ONLINE: return 4;
	default: return 2;
	}
}

bool link_send(const cJSON *msg)
{
	xSemaphoreTake(mu, portMAX_DELAY);
	bool ok = link_online() && seal_send(msg);
	xSemaphoreGive(mu);
	return ok;
}

bool link_send_audio(const uint8_t *pcm, size_t len)
{
	static uint8_t *frame; /* in PSRAM, as the other large buffers */
	if (len > AUDIO_FRAME_MAX) return false;
	xSemaphoreTake(mu, portMAX_DELAY);
	if (!frame) frame = heap_caps_malloc(2 + AUDIO_FRAME_MAX, MALLOC_CAP_SPIRAM);
	if (!frame) {
		xSemaphoreGive(mu);
		return false;
	}
	frame[0] = AUDIO_MARK;
	frame[1] = 0;
	memcpy(frame + 2, pcm, len);
	bool ok = link_online() && seal_send_bytes(frame, len + 2, 3000);
	xSemaphoreGive(mu);
	return ok;
}
