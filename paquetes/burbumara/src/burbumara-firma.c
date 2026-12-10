/*
 * burbumara-firma <file> <signature>
 *
 * Checks that <signature> (ECDSA P-256 over SHA-256, DER, as made by
 * "openssl dgst -sha256 -sign") was made for <file> by the BurbuMara release
 * key. The public key is built in (files/burbumara-firma.pub, turned into
 * burbumara-firma.pub.h at build time). Uses the mbedtls
 * the image already carries for HTTPS.
 *
 * Exit: 0 valid, 1 not valid, 2 usage or read error.
 *
 * BurbuMara (c) Nebur692 - GPL-2.0
 */
#include <stdio.h>
#include <string.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>
#include <mbedtls/version.h>

/* mbedtls 3 (the image) renamed 2.x mbedtls_sha256_ret (the bench machine). */
#if MBEDTLS_VERSION_MAJOR < 3
#define mbedtls_sha256 mbedtls_sha256_ret
#endif


static long slurp(const char *path, unsigned char *buf, long max)
{
	FILE *f = fopen(path, "rb");
	if (!f) return -1;
	long n = (long)fread(buf, 1, (size_t)max, f);
	int more = fgetc(f) != EOF;
	fclose(f);
	return more ? -1 : n;   /* larger than we accept: refuse */
}

int main(int argc, char **argv)
{
	static unsigned char data[64 * 1024], sig[256];
	unsigned char hash[32];
	static const char pem[] =
#include "burbumara-firma.pub.h"
		;

	if (argc != 3) {
		fprintf(stderr, "usage: %s <file> <signature>\n", argv[0]);
		return 2;
	}
	long n = slurp(argv[1], data, sizeof data);
	long s = slurp(argv[2], sig, sizeof sig);
	if (n < 0 || s <= 0) {
		fprintf(stderr, "burbumara-firma: cannot read the file or its signature\n");
		return 2;
	}
	if (mbedtls_sha256(data, (size_t)n, hash, 0) != 0) return 2;

	mbedtls_pk_context pk;
	mbedtls_pk_init(&pk);
	int r = mbedtls_pk_parse_public_key(&pk, (const unsigned char *)pem, sizeof pem);
	if (r == 0)
		r = mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, hash, sizeof hash, sig, (size_t)s);
	mbedtls_pk_free(&pk);
	if (r != 0) {
		fprintf(stderr, "burbumara-firma: signature NOT valid\n");
		return 1;
	}
	return 0;
}
