#pragma once
/* PIN1: the secure channel between the pin and yena (spec: PROTOCOL.md). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PROTO_KEY 32
#define PROTO_NONCE 16
#define PROTO_TAG 16
#define PROTO_CODE_LEN 12
#define PROTO_MAX_FRAME 65536

typedef struct {
	uint8_t sk[32];
	uint8_t pk[32];
} proto_eph_t;

typedef struct {
	uint8_t tx[PROTO_KEY];
	uint8_t rx[PROTO_KEY];
	uint64_t ntx;
	uint64_t nrx;
} proto_channel_t;

bool proto_init(void);
void proto_eph_new(proto_eph_t *e);
void proto_random(void *buf, size_t len);
/* 12 Crockford base32 characters, 60 bits; out holds 13 bytes. */
void proto_pair_code(char *out);
bool proto_pair_keys(const proto_eph_t *e, const uint8_t peer[32], const char *code,
		uint8_t kd[32], uint8_t ky[32], uint8_t dk[32]);
void proto_hmac(const uint8_t key[32], const char *msg, uint8_t out[32]);
bool proto_session(const proto_eph_t *e, const uint8_t peer[32], const uint8_t dk[32], const char *dev,
		const uint8_t nd[PROTO_NONCE], const uint8_t ny[PROTO_NONCE], proto_channel_t *ch);
/* out must hold len + PROTO_TAG bytes; returns the sealed length. */
size_t proto_seal(proto_channel_t *ch, const uint8_t *pt, size_t len, uint8_t *out);
/* out must hold len - PROTO_TAG bytes; returns the plaintext length or -1. */
int proto_open(proto_channel_t *ch, const uint8_t *ct, size_t len, uint8_t *out);
bool proto_b64_enc(const uint8_t *bin, size_t len, char *out, size_t out_len);
int proto_b64_dec(const char *s, uint8_t *out, size_t max);
