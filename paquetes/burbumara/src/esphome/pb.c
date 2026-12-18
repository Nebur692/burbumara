/*
 * Protocol Buffers wire format (see pb.h).
 *
 * BurbuMara (c) Nebur692 - GPL-2.0
 */
#include "pb.h"

#include <stdlib.h>
#include <string.h>
#include <syslog.h>

void pb_free(pb_t *b)
{
	free(b->p);
	b->p = NULL;
	b->n = b->cap = 0;
}

void pb_clear(pb_t *b) { b->n = 0; }

void pb_raw(pb_t *b, const void *data, size_t n)
{
	if (b->n + n > b->cap) {
		size_t c = b->cap ? b->cap * 2 : 256;
		while (c < b->n + n) c *= 2;
		uint8_t *p = realloc(b->p, c);
		if (!p) {
			syslog(LOG_ERR, "E-agente: out of memory");
			exit(1);
		}
		b->p = p;
		b->cap = c;
	}
	if (n) memcpy(b->p + b->n, data, n);
	b->n += n;
}

void pb_varint_raw(pb_t *b, uint64_t v)
{
	uint8_t t[10];
	size_t i = 0;
	do {
		t[i] = (uint8_t)(v & 0x7f);
		v >>= 7;
		if (v) t[i] |= 0x80;
		i++;
	} while (v);
	pb_raw(b, t, i);
}

static void tag(pb_t *b, unsigned field, unsigned wire) { pb_varint_raw(b, ((uint64_t)field << 3) | wire); }

void pb_uint(pb_t *b, unsigned field, uint64_t v)
{
	if (!v) return;
	tag(b, field, PB_VARINT);
	pb_varint_raw(b, v);
}

void pb_int(pb_t *b, unsigned field, int64_t v) { pb_uint(b, field, (uint64_t)v); }

void pb_sint(pb_t *b, unsigned field, int64_t v)
{
	pb_uint(b, field, ((uint64_t)v << 1) ^ (uint64_t)(v >> 63));
}

void pb_bool(pb_t *b, unsigned field, int v) { pb_uint(b, field, v ? 1 : 0); }

void pb_fixed32_force(pb_t *b, unsigned field, uint32_t v)
{
	uint8_t t[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
	tag(b, field, PB_I32);
	pb_raw(b, t, 4);
}

void pb_fixed32(pb_t *b, unsigned field, uint32_t v)
{
	if (v) pb_fixed32_force(b, field, v);
}

void pb_float(pb_t *b, unsigned field, float v)
{
	uint32_t u;
	memcpy(&u, &v, 4);
	/* +0.0 is the default; -0.0 and NaN are not, and keep their bits. */
	if (u) pb_fixed32_force(b, field, u);
}

void pb_bytes(pb_t *b, unsigned field, const void *data, size_t n)
{
	if (!n) return;
	tag(b, field, PB_LEN);
	pb_varint_raw(b, n);
	pb_raw(b, data, n);
}

void pb_str(pb_t *b, unsigned field, const char *s) { pb_bytes(b, field, s, s ? strlen(s) : 0); }

void pb_str_force(pb_t *b, unsigned field, const char *s)
{
	size_t n = s ? strlen(s) : 0;
	tag(b, field, PB_LEN);
	pb_varint_raw(b, n);
	pb_raw(b, s, n);
}

void pb_msg(pb_t *b, unsigned field, const pb_t *sub)
{
	tag(b, field, PB_LEN);
	pb_varint_raw(b, sub->n);
	pb_raw(b, sub->p, sub->n);
}

/* ------------------------------------------------------------------ */

void pb_in(pb_in_t *in, const void *data, size_t n)
{
	in->p = data;
	in->end = in->p + n;
	in->bad = 0;
}

static int varint(pb_in_t *in, uint64_t *v)
{
	uint64_t r = 0;
	for (unsigned s = 0; s < 64; s += 7) {
		if (in->p >= in->end) return 0;
		uint8_t c = *in->p++;
		r |= (uint64_t)(c & 0x7f) << s;
		if (!(c & 0x80)) { *v = r; return 1; }
	}
	return 0;                       /* longer than 10 bytes */
}

int pb_next(pb_in_t *in, pb_field_t *f)
{
	uint64_t key;
	if (in->bad || in->p >= in->end) return 0;
	memset(f, 0, sizeof *f);
	if (!varint(in, &key) || (key >> 3) == 0 || (key >> 3) > 0x1fffffff) goto bad;
	f->field = (unsigned)(key >> 3);
	f->wire = (unsigned)(key & 7);
	switch (f->wire) {
	case PB_VARINT:
		if (!varint(in, &f->v)) goto bad;
		return 1;
	case PB_I64:
		if (in->end - in->p < 8) goto bad;
		for (int i = 7; i >= 0; i--) f->v = (f->v << 8) | in->p[i];
		in->p += 8;
		return 1;
	case PB_I32:
		if (in->end - in->p < 4) goto bad;
		f->v = (uint32_t)in->p[0] | (uint32_t)in->p[1] << 8 | (uint32_t)in->p[2] << 16 |
		       (uint32_t)in->p[3] << 24;
		in->p += 4;
		return 1;
	case PB_LEN: {
		uint64_t n;
		if (!varint(in, &n) || n > (uint64_t)(in->end - in->p)) goto bad;
		f->data = in->p;
		f->len = (size_t)n;
		in->p += n;
		return 1;
	}
	default:
		goto bad;
	}
bad:
	in->bad = 1;
	return 0;
}

float pb_as_float(const pb_field_t *f)
{
	uint32_t u = (uint32_t)f->v;
	float x;
	memcpy(&x, &u, 4);
	return x;
}

void pb_as_str(const pb_field_t *f, char *out, size_t size)
{
	size_t n = f->wire == PB_LEN ? f->len : 0;
	if (n >= size) n = size - 1;
	if (n) memcpy(out, f->data, n);
	out[n] = 0;
}
