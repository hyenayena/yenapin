#include <string.h>
#include "sodium.h"
#include "proto.h"

static const char ALPHABET[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

bool proto_init(void) { return sodium_init() >= 0; }

void proto_random(void *buf, size_t len) { randombytes_buf(buf, len); }

void proto_eph_new(proto_eph_t *e)
{
	randombytes_buf(e->sk, sizeof(e->sk));
	crypto_scalarmult_base(e->pk, e->sk);
}

void proto_pair_code(char *out)
{
	for (int i = 0; i < PROTO_CODE_LEN; i++) out[i] = ALPHABET[randombytes_uniform(32)];
	out[PROTO_CODE_LEN] = 0;
}

static bool hkdf(const uint8_t *salt, size_t salt_len, const uint8_t *ikm, size_t ikm_len,
		const uint8_t *info, size_t info_len, uint8_t *out, size_t out_len)
{
	uint8_t prk[crypto_kdf_hkdf_sha256_KEYBYTES];
	if (crypto_kdf_hkdf_sha256_extract(prk, salt, salt_len, ikm, ikm_len) != 0) return false;
	int rc = crypto_kdf_hkdf_sha256_expand(out, out_len, (const char *)info, info_len, prk);
	sodium_memzero(prk, sizeof(prk));
	return rc == 0;
}

bool proto_pair_keys(const proto_eph_t *e, const uint8_t peer[32], const char *code,
		uint8_t kd[32], uint8_t ky[32], uint8_t dk[32])
{
	uint8_t ss[32];
	if (crypto_scalarmult(ss, e->sk, peer) != 0) return false;
	static const char label[] = "yenapin-pair-v1";
	uint8_t info[sizeof(label) - 1 + 64];
	memcpy(info, label, sizeof(label) - 1);
	memcpy(info + sizeof(label) - 1, e->pk, 32);
	memcpy(info + sizeof(label) - 1 + 32, peer, 32);
	uint8_t okm[96];
	bool ok = hkdf((const uint8_t *)code, strlen(code), ss, 32, info, sizeof(info), okm, sizeof(okm));
	sodium_memzero(ss, sizeof(ss));
	if (!ok) return false;
	memcpy(kd, okm, 32);
	memcpy(ky, okm + 32, 32);
	memcpy(dk, okm + 64, 32);
	sodium_memzero(okm, sizeof(okm));
	return true;
}

void proto_hmac(const uint8_t key[32], const char *msg, uint8_t out[32])
{
	crypto_auth_hmacsha256_state st;
	crypto_auth_hmacsha256_init(&st, key, 32);
	crypto_auth_hmacsha256_update(&st, (const uint8_t *)msg, strlen(msg));
	crypto_auth_hmacsha256_final(&st, out);
}

bool proto_session(const proto_eph_t *e, const uint8_t peer[32], const uint8_t dk[32], const char *dev,
		const uint8_t nd[PROTO_NONCE], const uint8_t ny[PROTO_NONCE], proto_channel_t *ch)
{
	uint8_t ss[32];
	if (crypto_scalarmult(ss, e->sk, peer) != 0) return false;
	static const char label[] = "yenapin-session-v1";
	size_t dev_len = strlen(dev);
	if (dev_len > 64) return false;
	uint8_t info[sizeof(label) - 1 + 1 + 64 + 64 + 2 * PROTO_NONCE];
	size_t n = 0;
	memcpy(info, label, sizeof(label) - 1);
	n += sizeof(label) - 1;
	info[n++] = (uint8_t)dev_len;
	memcpy(info + n, dev, dev_len);
	n += dev_len;
	memcpy(info + n, e->pk, 32);
	n += 32;
	memcpy(info + n, peer, 32);
	n += 32;
	memcpy(info + n, nd, PROTO_NONCE);
	n += PROTO_NONCE;
	memcpy(info + n, ny, PROTO_NONCE);
	n += PROTO_NONCE;
	uint8_t okm[64];
	bool ok = hkdf(dk, 32, ss, 32, info, n, okm, sizeof(okm));
	sodium_memzero(ss, sizeof(ss));
	if (!ok) return false;
	memcpy(ch->tx, okm, 32);
	memcpy(ch->rx, okm + 32, 32);
	ch->ntx = 0;
	ch->nrx = 0;
	sodium_memzero(okm, sizeof(okm));
	return true;
}

static void nonce_of(uint64_t counter, uint8_t nonce[12])
{
	memset(nonce, 0, 12);
	for (int i = 0; i < 8; i++) nonce[4 + i] = (uint8_t)(counter >> (8 * i));
}

size_t proto_seal(proto_channel_t *ch, const uint8_t *pt, size_t len, uint8_t *out)
{
	uint8_t nonce[12];
	nonce_of(ch->ntx++, nonce);
	unsigned long long clen = 0;
	crypto_aead_chacha20poly1305_ietf_encrypt(out, &clen, pt, len, NULL, 0, NULL, nonce, ch->tx);
	return (size_t)clen;
}

int proto_open(proto_channel_t *ch, const uint8_t *ct, size_t len, uint8_t *out)
{
	if (len < PROTO_TAG) return -1;
	uint8_t nonce[12];
	nonce_of(ch->nrx, nonce);
	unsigned long long plen = 0;
	if (crypto_aead_chacha20poly1305_ietf_decrypt(out, &plen, NULL, ct, len, NULL, 0, nonce, ch->rx) != 0) return -1;
	ch->nrx++;
	return (int)plen;
}

bool proto_b64_enc(const uint8_t *bin, size_t len, char *out, size_t out_len)
{
	if (out_len < sodium_base64_ENCODED_LEN(len, sodium_base64_VARIANT_ORIGINAL)) return false;
	sodium_bin2base64(out, out_len, bin, len, sodium_base64_VARIANT_ORIGINAL);
	return true;
}

int proto_b64_dec(const char *s, uint8_t *out, size_t max)
{
	size_t n = 0;
	if (!s || sodium_base642bin(out, max, s, strlen(s), NULL, &n, NULL, sodium_base64_VARIANT_ORIGINAL) != 0) return -1;
	return (int)n;
}
