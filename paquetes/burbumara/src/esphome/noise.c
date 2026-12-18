/*
 * Noise_NNpsk0_25519_ChaChaPoly_SHA256, responder (see noise.h), written
 * after the Noise Protocol Framework, revision 34, sections 5 and 9.
 *
 * BurbuMara (c) Nebur692 - GPL-2.0
 */
#include "noise.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include <mbedtls/chachapoly.h>
#include <mbedtls/ecp.h>
#include <mbedtls/md.h>
#include <mbedtls/sha256.h>

static const char PROTOCOL[] = "Noise_NNpsk0_25519_ChaChaPoly_SHA256";

void noise_wipe(void *p, size_t n)
{
	volatile uint8_t *v = p;
	while (n--) *v++ = 0;
}

int noise_random(uint8_t *out, size_t n)
{
	int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (fd < 0) return -1;
	while (n) {
		ssize_t r = read(fd, out, n);
		if (r < 0 && errno == EINTR) continue;
		if (r <= 0) { close(fd); return -1; }
		out += r;
		n -= (size_t)r;
	}
	close(fd);
	return 0;
}

static int rng(void *ctx, unsigned char *out, size_t n)
{
	(void)ctx;
	return noise_random(out, n) ? MBEDTLS_ERR_ECP_RANDOM_FAILED : 0;
}

/* ------------------------------------------------------------------ */
/* SHA-256, HMAC, HKDF                                                 */

static void hmac(const uint8_t key[32], const uint8_t *a, size_t al, const uint8_t *b, size_t bl,
		 uint8_t out[32])
{
	mbedtls_md_context_t m;
	mbedtls_md_init(&m);
	mbedtls_md_setup(&m, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
	mbedtls_md_hmac_starts(&m, key, 32);
	if (al) mbedtls_md_hmac_update(&m, a, al);
	if (bl) mbedtls_md_hmac_update(&m, b, bl);
	mbedtls_md_hmac_finish(&m, out);
	mbedtls_md_free(&m);
}

/* HKDF(ck, ikm) -> two or three outputs (o3 may be NULL). */
static void hkdf(const uint8_t ck[32], const uint8_t *ikm, size_t len, uint8_t o1[32], uint8_t o2[32],
		 uint8_t *o3)
{
	uint8_t temp[32], one = 1, two = 2, three = 3;
	hmac(ck, ikm, len, NULL, 0, temp);
	hmac(temp, &one, 1, NULL, 0, o1);
	hmac(temp, o1, 32, &two, 1, o2);
	if (o3) hmac(temp, o2, 32, &three, 1, o3);
	noise_wipe(temp, sizeof temp);
}

static void mix_hash(noise_hs_t *hs, const uint8_t *data, size_t len)
{
	mbedtls_sha256_context s;
	mbedtls_sha256_init(&s);
	mbedtls_sha256_starts(&s, 0);
	mbedtls_sha256_update(&s, hs->h, 32);
	if (len) mbedtls_sha256_update(&s, data, len);
	mbedtls_sha256_finish(&s, hs->h);
	mbedtls_sha256_free(&s);
}

static void mix_key(noise_hs_t *hs, const uint8_t *ikm, size_t len)
{
	uint8_t ck[32];
	hkdf(hs->ck, ikm, len, ck, hs->k, NULL);
	memcpy(hs->ck, ck, 32);
	noise_wipe(ck, sizeof ck);
	hs->has_k = 1;
	hs->n = 0;
}

static void mix_key_and_hash(noise_hs_t *hs, const uint8_t *ikm, size_t len)
{
	uint8_t ck[32], th[32];
	hkdf(hs->ck, ikm, len, ck, th, hs->k);
	memcpy(hs->ck, ck, 32);
	mix_hash(hs, th, 32);
	noise_wipe(ck, sizeof ck);
	noise_wipe(th, sizeof th);
	hs->has_k = 1;
	hs->n = 0;
}

/* ------------------------------------------------------------------ */
/* ChaCha20-Poly1305 with Noise's nonce: 4 zero bytes, then n (64-bit LE) */

static void nonce12(uint64_t n, uint8_t out[12])
{
	memset(out, 0, 4);
	for (int i = 0; i < 8; i++) out[4 + i] = (uint8_t)(n >> (8 * i));
}

static int aead_encrypt(const uint8_t k[32], uint64_t n, const uint8_t *ad, size_t adl, uint8_t *buf,
			size_t len)
{
	mbedtls_chachapoly_context c;
	uint8_t iv[12];
	nonce12(n, iv);
	mbedtls_chachapoly_init(&c);
	int r = mbedtls_chachapoly_setkey(&c, k) ||
		mbedtls_chachapoly_encrypt_and_tag(&c, len, iv, ad, adl, buf, buf, buf + len);
	mbedtls_chachapoly_free(&c);
	return r ? -1 : 0;
}

static int aead_decrypt(const uint8_t k[32], uint64_t n, const uint8_t *ad, size_t adl, uint8_t *buf,
			size_t len)
{
	mbedtls_chachapoly_context c;
	uint8_t iv[12];
	if (len < NOISE_TAG) return -1;
	nonce12(n, iv);
	mbedtls_chachapoly_init(&c);
	int r = mbedtls_chachapoly_setkey(&c, k) ||
		mbedtls_chachapoly_auth_decrypt(&c, len - NOISE_TAG, iv, ad, adl, buf + len - NOISE_TAG, buf, buf);
	mbedtls_chachapoly_free(&c);
	return r ? -1 : (int)(len - NOISE_TAG);
}

/* ------------------------------------------------------------------ */
/* X25519                                                              */

/* A fresh key pair: priv (random) and pub, both 32 bytes little endian. */
static int x25519_keypair(uint8_t priv[32], uint8_t pub[32])
{
	mbedtls_ecp_group g;
	mbedtls_mpi d;
	mbedtls_ecp_point q;
	size_t ol = 0;
	int r = -1;
	mbedtls_ecp_group_init(&g);
	mbedtls_mpi_init(&d);
	mbedtls_ecp_point_init(&q);
	if (noise_random(priv, 32)) goto out;
	priv[0] &= 248;                 /* RFC 7748 clamping */
	priv[31] &= 127;
	priv[31] |= 64;
	if (mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_CURVE25519) ||
	    mbedtls_mpi_read_binary_le(&d, priv, 32) ||
	    mbedtls_ecp_mul(&g, &q, &d, &g.G, rng, NULL) ||
	    mbedtls_ecp_point_write_binary(&g, &q, MBEDTLS_ECP_PF_UNCOMPRESSED, &ol, pub, 32) || ol != 32)
		goto out;
	r = 0;
out:
	mbedtls_ecp_point_free(&q);
	mbedtls_mpi_free(&d);
	mbedtls_ecp_group_free(&g);
	return r;
}

/* DH(priv, peer) into out. -1 also for a peer key that gives the all-zero
 * secret (a low order point: the exchange would be worthless). */
static int x25519(const uint8_t priv[32], const uint8_t peer[32], uint8_t out[32])
{
	mbedtls_ecp_group g;
	mbedtls_mpi d;
	mbedtls_ecp_point p, s;
	size_t ol = 0;
	int r = -1;
	mbedtls_ecp_group_init(&g);
	mbedtls_mpi_init(&d);
	mbedtls_ecp_point_init(&p);
	mbedtls_ecp_point_init(&s);
	if (mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_CURVE25519) ||
	    mbedtls_mpi_read_binary_le(&d, priv, 32) ||
	    mbedtls_ecp_point_read_binary(&g, &p, peer, 32) ||
	    mbedtls_ecp_mul(&g, &s, &d, &p, rng, NULL) ||
	    mbedtls_ecp_point_write_binary(&g, &s, MBEDTLS_ECP_PF_UNCOMPRESSED, &ol, out, 32) || ol != 32)
		goto out;
	uint8_t acc = 0;
	for (int i = 0; i < 32; i++) acc |= out[i];
	r = acc ? 0 : -1;
out:
	mbedtls_ecp_point_free(&s);
	mbedtls_ecp_point_free(&p);
	mbedtls_mpi_free(&d);
	mbedtls_ecp_group_free(&g);
	return r;
}

/* ------------------------------------------------------------------ */
/* Handshake                                                           */

void noise_hs_start(noise_hs_t *hs, const uint8_t psk[NOISE_KEY], const uint8_t *prologue, size_t plen)
{
	memset(hs, 0, sizeof *hs);
	/* The name is longer than 32 bytes: h = SHA-256(name). */
	mbedtls_sha256((const unsigned char *)PROTOCOL, strlen(PROTOCOL), hs->h, 0);
	memcpy(hs->ck, hs->h, 32);
	mix_hash(hs, prologue, plen);
	/* psk0: the key goes in before the first message. */
	mix_key_and_hash(hs, psk, NOISE_KEY);
}

int noise_hs_read(noise_hs_t *hs, const uint8_t *msg, size_t len)
{
	uint8_t tmp[64];
	if (len != NOISE_HANDSHAKE_MSG) return -1;
	/* e: the client's ephemeral key, hashed and, with a psk, mixed in. */
	memcpy(hs->re, msg, 32);
	mix_hash(hs, hs->re, 32);
	mix_key(hs, hs->re, 32);
	/* The (empty) payload: its tag proves the client has the same key. */
	memcpy(tmp, msg + 32, NOISE_TAG);
	if (aead_decrypt(hs->k, hs->n, hs->h, 32, tmp, NOISE_TAG) != 0) return -1;
	hs->n++;
	mix_hash(hs, msg + 32, NOISE_TAG);
	return 0;
}

int noise_hs_answer(noise_hs_t *hs, uint8_t out[NOISE_HANDSHAKE_MSG], noise_cipher_t *rx, noise_cipher_t *tx)
{
	uint8_t e[32], dh[32];
	int r = -1;
	/* e */
	if (x25519_keypair(e, out)) goto done;
	mix_hash(hs, out, 32);
	mix_key(hs, out, 32);
	/* ee */
	if (x25519(e, hs->re, dh)) goto done;
	mix_key(hs, dh, 32);
	/* the (empty) payload, encrypted: just its tag */
	if (aead_encrypt(hs->k, hs->n, hs->h, 32, out + 32, 0)) goto done;
	hs->n++;
	mix_hash(hs, out + 32, NOISE_TAG);
	/* Split: the client sends with the first key, the camera with the second. */
	hkdf(hs->ck, NULL, 0, rx->k, tx->k, NULL);
	rx->n = tx->n = 0;
	r = 0;
done:
	noise_wipe(e, sizeof e);
	noise_wipe(dh, sizeof dh);
	noise_wipe(hs, sizeof *hs);
	return r;
}

/* ------------------------------------------------------------------ */
/* Transport                                                           */

int noise_encrypt(noise_cipher_t *c, uint8_t *buf, size_t len)
{
	if (c->n == UINT64_MAX) return -1;
	if (aead_encrypt(c->k, c->n, NULL, 0, buf, len)) return -1;
	c->n++;
	return 0;
}

int noise_decrypt(noise_cipher_t *c, uint8_t *buf, size_t len)
{
	if (c->n == UINT64_MAX) return -1;
	int r = aead_decrypt(c->k, c->n, NULL, 0, buf, len);
	if (r >= 0) c->n++;
	return r;
}
