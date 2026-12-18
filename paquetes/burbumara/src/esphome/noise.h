/*
 * Noise_NNpsk0_25519_ChaChaPoly_SHA256, responder side: the encryption of
 * the ESPHome native API, on mbedtls (X25519, ChaCha20-Poly1305, SHA-256).
 *
 *   client -> camera   psk, e            (32 + 16 bytes)
 *   camera -> client   e, ee             (32 + 16 bytes)
 *   then two transport ciphers, one each way.
 *
 * The prologue is "NoiseAPIInit", the client hello's length (2 bytes, big
 * endian) and the client hello. A camera without a key runs it with 32 zero
 * bytes as the pre-shared key: a fresh X25519 exchange still keeps a passive
 * listener out, which is how Home Assistant hands it its key.
 *
 * BurbuMara (c) Nebur692 - GPL-2.0
 */
#ifndef BURBUMARA_NOISE_H
#define BURBUMARA_NOISE_H

#include <stddef.h>
#include <stdint.h>

#define NOISE_KEY  32
#define NOISE_TAG  16
#define NOISE_HANDSHAKE_MSG (32 + NOISE_TAG)

typedef struct {
	uint8_t k[NOISE_KEY];
	uint64_t n;
} noise_cipher_t;

typedef struct {
	uint8_t ck[32], h[32], k[NOISE_KEY];
	int has_k;
	uint64_t n;
	uint8_t re[32];                 /* the client's ephemeral key */
} noise_hs_t;

/* Start a handshake: the key (32 bytes) and the prologue. */
void noise_hs_start(noise_hs_t *hs, const uint8_t psk[NOISE_KEY], const uint8_t *prologue, size_t plen);
/* The client's message. 0, or -1 when it does not authenticate (wrong key). */
int noise_hs_read(noise_hs_t *hs, const uint8_t *msg, size_t len);
/* The camera's answer (NOISE_HANDSHAKE_MSG bytes into out) and the two
 * transport ciphers. 0, or -1 on a failure of the crypto library or the
 * random source. The handshake state is wiped either way. */
int noise_hs_answer(noise_hs_t *hs, uint8_t out[NOISE_HANDSHAKE_MSG], noise_cipher_t *rx, noise_cipher_t *tx);

/* Transport: encrypt len bytes in place and append the tag (len + 16 bytes
 * must fit); decrypt in place, len includes the tag. Decrypt returns the
 * plaintext length, or -1 when the tag does not match. */
int noise_encrypt(noise_cipher_t *c, uint8_t *buf, size_t len);
int noise_decrypt(noise_cipher_t *c, uint8_t *buf, size_t len);

/* Random bytes from the kernel. 0, or -1. */
int noise_random(uint8_t *out, size_t n);
/* Wipe a secret so the compiler cannot drop the write. */
void noise_wipe(void *p, size_t n);

#endif
