/*
 * Protocol Buffers wire format: what the ESPHome native API messages need.
 *
 * Writing appends to a growable byte buffer (pb_t). Reading walks a message
 * field by field (pb_next) and never reads past its end: a field that does
 * not fit makes the whole message invalid.
 *
 * BurbuMara (c) Nebur692 - GPL-2.0
 */
#ifndef BURBUMARA_PB_H
#define BURBUMARA_PB_H

#include <stddef.h>
#include <stdint.h>

/* Wire types. */
enum { PB_VARINT = 0, PB_I64 = 1, PB_LEN = 2, PB_I32 = 5 };

typedef struct {
	uint8_t *p;
	size_t n, cap;
} pb_t;

void pb_free(pb_t *b);
void pb_clear(pb_t *b);
void pb_raw(pb_t *b, const void *data, size_t n);
void pb_varint_raw(pb_t *b, uint64_t v);

/* One field each. Like protobuf's own encoders, a zero, false or empty
 * value is left out (it is the default the reader assumes). */
void pb_uint(pb_t *b, unsigned field, uint64_t v);
void pb_int(pb_t *b, unsigned field, int64_t v);   /* int32/int64: two's complement */
void pb_sint(pb_t *b, unsigned field, int64_t v);  /* sint32/sint64: zigzag */
void pb_bool(pb_t *b, unsigned field, int v);
void pb_fixed32(pb_t *b, unsigned field, uint32_t v);
void pb_float(pb_t *b, unsigned field, float v);
void pb_bytes(pb_t *b, unsigned field, const void *data, size_t n);
void pb_str(pb_t *b, unsigned field, const char *s);
/* Always written, even when zero or empty (for "force" fields). */
void pb_fixed32_force(pb_t *b, unsigned field, uint32_t v);
void pb_str_force(pb_t *b, unsigned field, const char *s);
/* A nested message: its bytes, already encoded. */
void pb_msg(pb_t *b, unsigned field, const pb_t *sub);

/* Reading. */
typedef struct {
	const uint8_t *p, *end;
	int bad;                        /* set once something did not fit */
} pb_in_t;

typedef struct {
	unsigned field, wire;
	uint64_t v;                     /* varint, fixed32 or fixed64 value */
	const uint8_t *data;            /* length-delimited: the bytes ... */
	size_t len;                     /* ... and how many */
} pb_field_t;

void pb_in(pb_in_t *in, const void *data, size_t n);
/* The next field: 1, or 0 at the end or on a malformed message (then
 * in->bad is set). */
int pb_next(pb_in_t *in, pb_field_t *f);
float pb_as_float(const pb_field_t *f);
/* A length-delimited field as a C string, cut to fit; the copy never holds
 * a NUL from the data (a string with one is cut there). */
void pb_as_str(const pb_field_t *f, char *out, size_t size);

#endif
