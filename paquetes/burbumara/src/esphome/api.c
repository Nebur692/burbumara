/*
 * The ESPHome native API, server side (see api.h). Written against
 * ESPHome's api.proto and its frame helpers (2026-12):
 *
 *   plaintext  0x00, varint length, varint type, payload
 *   Noise      0x01, 16-bit big endian length, frame
 *              client hello (any content) -> server hello: 0x01, name, 0, mac, 0
 *              handshake: 0x00 + 48 bytes each way, or 0x01 + reason (reject)
 *              data: encrypted (16-bit type, 16-bit length, payload)
 *
 * A camera without a key takes plaintext, and Noise with the all-zero key
 * (how Home Assistant hands over a key without it crossing the wire in
 * clear). With a key, only Noise with that key: a plaintext client gets a
 * Noise reject frame, which tells Home Assistant to ask for the key.
 *
 * BurbuMara (c) Nebur692 - GPL-2.0
 */
#define _GNU_SOURCE
#include "api.h"

#include <errno.h>
#include <fcntl.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#define MAX_FRAME      65535
#define MAX_TXQ        (512 * 1024)   /* a client that does not read is dropped */
#define PING_AFTER     60             /* s without anything from the client */
#define DROP_AFTER     150
#define API_MAJOR      1
#define API_MINOR      20

enum st { ST_FIRST, ST_PLAIN, ST_HELLO, ST_HANDSHAKE, ST_DATA, ST_CLOSING };

struct es_conn {
	int fd;
	enum st st;
	int noise;
	int hello, subscribed, log_level;
	int before_key;                 /* opened before the key changed: it ends */
	time_t last_rx, last_ping;
	pb_t rx, tx;
	size_t txoff;
	uint8_t prologue[12 + 2 + 64];
	size_t plen;
	noise_cipher_t crx, ctx;
	char peer[48];
};

static const es_handlers_t *H;
static int lfd = -1;
static es_conn_t *conns[ES_MAX_CLIENTS];
static char dev_name[64], dev_mac[16];
static uint8_t key[NOISE_KEY];
static int has_key;
static long long key_switch_at;       /* ms: when sessions from before a new key end */

static time_t mono(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec;
}

static long long mono_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ------------------------------------------------------------------ */
/* Base64 (the key's form in the API and in burbumara.conf)            */

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

void es_base64_encode(const uint8_t *in, size_t n, char *out)
{
	size_t o = 0;
	for (size_t i = 0; i < n; i += 3) {
		uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) |
			     (i + 2 < n ? in[i + 2] : 0);
		out[o++] = B64[v >> 18 & 63];
		out[o++] = B64[v >> 12 & 63];
		out[o++] = i + 1 < n ? B64[v >> 6 & 63] : '=';
		out[o++] = i + 2 < n ? B64[v & 63] : '=';
	}
	out[o] = 0;
}

int es_base64_decode(const char *in, uint8_t *out, size_t size)
{
	uint32_t v = 0;
	int bits = 0;
	size_t o = 0;
	for (; *in && *in != '='; in++) {
		const char *p = strchr(B64, *in);
		if (!p || !*in) return -1;
		v = v << 6 | (uint32_t)(p - B64);
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			if (o >= size) return -1;
			out[o++] = (uint8_t)(v >> bits);
		}
	}
	return (int)o;
}

/* ------------------------------------------------------------------ */
/* Sending                                                             */

static void flush(es_conn_t *c)
{
	while (c->txoff < c->tx.n) {
		ssize_t w = send(c->fd, c->tx.p + c->txoff, c->tx.n - c->txoff, MSG_NOSIGNAL | MSG_DONTWAIT);
		if (w < 0 && errno == EINTR) continue;
		if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
		if (w <= 0) { c->st = ST_CLOSING; c->tx.n = c->txoff = 0; return; }
		c->txoff += (size_t)w;
	}
	if (c->txoff == c->tx.n) c->tx.n = c->txoff = 0;
}

static void queue(es_conn_t *c, const uint8_t *p, size_t n)
{
	if (c->tx.n - c->txoff + n > MAX_TXQ) {
		syslog(LOG_WARNING, "E-esphome: %s does not read; dropped", c->peer);
		c->st = ST_CLOSING;
		return;
	}
	pb_raw(&c->tx, p, n);
}

/* One Noise frame as it goes on the wire. */
static void noise_frame(es_conn_t *c, const uint8_t *p, size_t n)
{
	uint8_t h[3] = { 0x01, (uint8_t)(n >> 8), (uint8_t)n };
	queue(c, h, 3);
	queue(c, p, n);
}

static void reject(es_conn_t *c, const char *why)
{
	uint8_t m[64];
	size_t l = strlen(why);
	if (l > sizeof m - 1) l = sizeof m - 1;
	m[0] = 0x01;
	memcpy(m + 1, why, l);
	noise_frame(c, m, l + 1);
	syslog(LOG_NOTICE, "esphome: %s refused: %s", c->peer, why);
	c->st = ST_CLOSING;
}

void es_send(es_conn_t *c, unsigned type, const pb_t *msg)
{
	size_t n = msg ? msg->n : 0;
	if (c->st == ST_CLOSING) return;
	if (c->noise) {
		if (n + 4 + NOISE_TAG > MAX_FRAME) {
			syslog(LOG_ERR, "E-esphome: message %u too large (%zu bytes)", type, n);
			return;
		}
		uint8_t *f = malloc(n + 4 + NOISE_TAG);
		if (!f) return;
		f[0] = (uint8_t)(type >> 8); f[1] = (uint8_t)type;
		f[2] = (uint8_t)(n >> 8); f[3] = (uint8_t)n;
		if (n) memcpy(f + 4, msg->p, n);
		if (noise_encrypt(&c->ctx, f, n + 4) == 0) noise_frame(c, f, n + 4 + NOISE_TAG);
		else c->st = ST_CLOSING;
		noise_wipe(f, n + 4 + NOISE_TAG);
		free(f);
	} else {
		pb_t h = {0};
		pb_raw(&h, "\0", 1);
		pb_varint_raw(&h, n);
		pb_varint_raw(&h, type);
		queue(c, h.p, h.n);
		if (n) queue(c, msg->p, n);
		pb_free(&h);
	}
	flush(c);
}

void es_broadcast(unsigned type, const pb_t *msg)
{
	for (int i = 0; i < ES_MAX_CLIENTS; i++)
		if (conns[i] && conns[i]->subscribed && conns[i]->st != ST_CLOSING) es_send(conns[i], type, msg);
}

int es_subscribed(void)
{
	int n = 0;
	for (int i = 0; i < ES_MAX_CLIENTS; i++)
		if (conns[i] && conns[i]->subscribed && conns[i]->st != ST_CLOSING) n++;
	return n;
}

void es_log(int level, const char *line)
{
	pb_t m = {0};
	int any = 0;
	for (int i = 0; i < ES_MAX_CLIENTS; i++)
		if (conns[i] && conns[i]->log_level >= level && conns[i]->st != ST_CLOSING) any = 1;
	if (!any) return;
	pb_uint(&m, 1, (uint64_t)level);
	pb_bytes(&m, 3, line, strlen(line));
	for (int i = 0; i < ES_MAX_CLIENTS; i++)
		if (conns[i] && conns[i]->log_level >= level && conns[i]->st != ST_CLOSING) es_send(conns[i], ES_LOG, &m);
	pb_free(&m);
}

/* ------------------------------------------------------------------ */
/* Messages the server answers itself                                  */

static void on_message(es_conn_t *c, unsigned type, const uint8_t *d, size_t n)
{
	pb_in_t in;
	pb_field_t f;
	pb_t m = {0};
	switch (type) {
	case ES_HELLO_REQ: {
		char client[64] = "";
		uint64_t major = 0;
		pb_in(&in, d, n);
		while (pb_next(&in, &f)) {
			if (f.field == 1) pb_as_str(&f, client, sizeof client);
			if (f.field == 2) major = f.v;
		}
		if (major && major != API_MAJOR) {
			syslog(LOG_WARNING, "E-esphome: %s speaks API %u.x, the camera %u.x", c->peer,
			       (unsigned)major, API_MAJOR);
			c->st = ST_CLOSING;
			break;
		}
		pb_uint(&m, 1, API_MAJOR);
		pb_uint(&m, 2, API_MINOR);
		pb_str_force(&m, 3, "BurbuMara");
		pb_str_force(&m, 4, dev_name);
		es_send(c, ES_HELLO_RESP, &m);
		c->hello = 1;
		for (char *p = client; *p; p++)
			if ((unsigned char)*p < 0x20) *p = '_';
		syslog(LOG_INFO, "esphome: %s connected (%s)", c->peer, client);
		break;
	}
	case ES_AUTH_REQ:                  /* passwords are gone from ESPHome: always in */
		es_send(c, ES_AUTH_RESP, NULL);
		break;
	case ES_DISCONNECT_REQ:
		es_send(c, ES_DISCONNECT_RESP, NULL);
		c->st = ST_CLOSING;
		break;
	case ES_DISCONNECT_RESP:
		c->st = ST_CLOSING;
		break;
	case ES_PING_REQ:
		es_send(c, ES_PING_RESP, NULL);
		break;
	case ES_PING_RESP:
		break;
	case ES_DEVICE_INFO_REQ:
		H->device_info(&m);
		pb_bool(&m, 19, 1);               /* api_encryption_supported */
		pb_bool(&m, 26, !has_key);        /* api_encryption_provisionable */
		es_send(c, ES_DEVICE_INFO_RESP, &m);
		break;
	case ES_DEVICE_CAPS_REQ:
		if (H->capabilities) H->capabilities(&m);
		es_send(c, ES_DEVICE_CAPS_RESP, &m);
		break;
	case ES_LIST_REQ:
		H->list_entities(c);
		es_send(c, ES_LIST_DONE, NULL);
		break;
	case ES_SUBSCRIBE_STATES:
		c->subscribed = 1;
		H->states(c);
		break;
	case ES_SUBSCRIBE_LOGS:
		c->log_level = 6;                 /* LOG_LEVEL_VERBOSE unless asked */
		pb_in(&in, d, n);
		while (pb_next(&in, &f))
			if (f.field == 1) c->log_level = (int)f.v;
		break;
	case ES_NOISE_SET_KEY: {
		/* bytes key = 1: base64 of the 32-byte key; empty clears it. */
		char b64[64] = "";
		uint8_t k[NOISE_KEY + 2];
		int ok = 0, kl = -1;
		pb_in(&in, d, n);
		while (pb_next(&in, &f))
			if (f.field == 1) pb_as_str(&f, b64, sizeof b64);
		if (!b64[0]) {
			ok = H->save_key(NULL) == 0;
			if (ok) has_key = 0;
		} else {
			kl = es_base64_decode(b64, k, sizeof k);
			uint8_t acc = 0;
			for (int i = 0; i < kl; i++) acc |= k[i];
			if (kl == NOISE_KEY && acc && H->save_key(k) == 0) {
				memcpy(key, k, NOISE_KEY);
				has_key = 1;
				ok = 1;
			} else {
				syslog(LOG_WARNING, "E-esphome: encryption key refused (%s)",
				       kl != NOISE_KEY ? "length" : acc ? "not kept" : "all zero");
			}
			noise_wipe(k, sizeof k);
		}
		noise_wipe(b64, sizeof b64);
		pb_bool(&m, 1, ok);
		es_send(c, ES_NOISE_SET_KEY_RESP, &m);
		if (ok) {
			/* Sessions opened before the key (this one too) end, as ESPHome
			 * does it: 100 ms later, with a DisconnectRequest, so Home
			 * Assistant has the answer first and sees a clean goodbye; it
			 * comes back with the key. */
			syslog(LOG_NOTICE, "esphome: encryption key %s", has_key ? "set" : "cleared");
			for (int i = 0; i < ES_MAX_CLIENTS; i++)
				if (conns[i]) conns[i]->before_key = 1;
			key_switch_at = mono_ms() + 100;
		}
		break;
	}
	default:
		if (c->hello) H->message(c, type, d, n);
		break;
	}
	pb_free(&m);
}

/* ------------------------------------------------------------------ */
/* Receiving                                                           */

static int read_varint(const uint8_t *p, size_t n, size_t *used, uint64_t *v)
{
	uint64_t r = 0;
	for (size_t i = 0; i < n && i < 10; i++) {
		r |= (uint64_t)(p[i] & 0x7f) << (7 * i);
		if (!(p[i] & 0x80)) { *used = i + 1; *v = r; return 1; }
	}
	return n >= 10 ? -1 : 0;           /* -1 bad, 0 not complete yet */
}

/* Handle every complete frame in c->rx. */
static void parse(es_conn_t *c)
{
	size_t off = 0;
	while (c->st != ST_CLOSING && off < c->rx.n) {
		const uint8_t *p = c->rx.p + off;
		size_t n = c->rx.n - off;
		if (c->st == ST_FIRST) {
			if (p[0] == 0x01) {
				c->noise = 1;
				c->st = ST_HELLO;
			} else if (p[0] == 0x00 && !has_key) {
				c->st = ST_PLAIN;
			} else if (p[0] == 0x00) {
				/* As ESPHome does: a Noise frame, so the client knows. */
				c->noise = 1;
				reject(c, "Bad indicator byte");
				break;
			} else {
				c->st = ST_CLOSING;
				break;
			}
		}
		if (c->st == ST_PLAIN) {
			size_t u1, u2;
			uint64_t len, type;
			if (p[0] != 0x00) { c->st = ST_CLOSING; break; }
			int r = read_varint(p + 1, n - 1, &u1, &len);
			if (r < 0 || (r && len > MAX_FRAME)) { c->st = ST_CLOSING; break; }
			if (!r) break;
			r = read_varint(p + 1 + u1, n - 1 - u1, &u2, &type);
			if (r < 0 || (r && type > 0xffff)) { c->st = ST_CLOSING; break; }
			if (!r || n < 1 + u1 + u2 + len) break;
			on_message(c, (unsigned)type, p + 1 + u1 + u2, (size_t)len);
			off += 1 + u1 + u2 + (size_t)len;
			continue;
		}
		/* Noise frames */
		if (n < 3) break;
		if (p[0] != 0x01) { reject(c, "Bad indicator byte"); break; }
		size_t len = ((size_t)p[1] << 8) | p[2];
		if (c->st != ST_DATA && len > 128) { reject(c, "Bad handshake packet len"); break; }
		if (n < 3 + len) break;
		uint8_t *body = c->rx.p + off + 3;
		off += 3 + len;
		if (c->st == ST_HELLO) {
			/* The prologue: "NoiseAPIInit", the hello's length, the hello. */
			if (len > sizeof c->prologue - 14) { reject(c, "Bad handshake packet len"); break; }
			memcpy(c->prologue, "NoiseAPIInit", 12);
			c->prologue[12] = (uint8_t)(len >> 8);
			c->prologue[13] = (uint8_t)len;
			memcpy(c->prologue + 14, body, len);
			c->plen = 14 + len;
			uint8_t sh[1 + sizeof dev_name + sizeof dev_mac];
			size_t nl = strlen(dev_name) + 1, ml = strlen(dev_mac) + 1;
			sh[0] = 0x01;           /* Noise_NNpsk0_25519_ChaChaPoly_SHA256 */
			memcpy(sh + 1, dev_name, nl);
			memcpy(sh + 1 + nl, dev_mac, ml);
			noise_frame(c, sh, 1 + nl + ml);
			c->st = ST_HANDSHAKE;
		} else if (c->st == ST_HANDSHAKE) {
			static const uint8_t zero[NOISE_KEY];
			noise_hs_t hs;
			uint8_t ans[1 + NOISE_HANDSHAKE_MSG];
			if (len == 0) { reject(c, "Empty handshake message"); break; }
			if (body[0] != 0x00) { reject(c, "Bad handshake error byte"); break; }
			noise_hs_start(&hs, has_key ? key : zero, c->prologue, c->plen);
			if (noise_hs_read(&hs, body + 1, len - 1) != 0) {
				noise_wipe(&hs, sizeof hs);
				reject(c, "Handshake MAC failure");
				break;
			}
			ans[0] = 0x00;
			if (noise_hs_answer(&hs, ans + 1, &c->crx, &c->ctx) != 0) {
				reject(c, "Handshake error");
				break;
			}
			noise_frame(c, ans, sizeof ans);
			c->st = ST_DATA;
		} else {
			int pl = noise_decrypt(&c->crx, body, len);
			if (pl < 4) { syslog(LOG_WARNING, "E-esphome: %s sent a frame that does not decrypt", c->peer); c->st = ST_CLOSING; break; }
			unsigned type = ((unsigned)body[0] << 8) | body[1];
			size_t dl = ((size_t)body[2] << 8) | body[3];
			if (dl > (size_t)pl - 4) { c->st = ST_CLOSING; break; }
			on_message(c, type, body + 4, dl);
			noise_wipe(body, len);
		}
	}
	if (off) {
		memmove(c->rx.p, c->rx.p + off, c->rx.n - off);
		c->rx.n -= off;
	}
}

static void conn_read(es_conn_t *c)
{
	uint8_t buf[4096];
	for (;;) {
		ssize_t r = recv(c->fd, buf, sizeof buf, MSG_DONTWAIT);
		if (r < 0 && errno == EINTR) continue;
		if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
		if (r <= 0) { c->st = ST_CLOSING; c->tx.n = c->txoff = 0; return; }
		c->last_rx = mono();
		c->last_ping = 0;
		if (c->rx.n + (size_t)r > 3 + MAX_FRAME + 16) { c->st = ST_CLOSING; return; }
		pb_raw(&c->rx, buf, (size_t)r);
		parse(c);
		if (c->st == ST_CLOSING) return;
	}
}

/* ------------------------------------------------------------------ */
/* Connections                                                         */

static void conn_free(int i)
{
	es_conn_t *c = conns[i];
	if (!c) return;
	if (H->closed) H->closed(c);
	close(c->fd);
	pb_free(&c->rx);
	pb_free(&c->tx);
	noise_wipe(c, sizeof *c);
	free(c);
	conns[i] = NULL;
}

static void accept_one(void)
{
	struct sockaddr_storage sa;
	socklen_t sl = sizeof sa;
	int fd = accept4(lfd, (struct sockaddr *)&sa, &sl, SOCK_CLOEXEC | SOCK_NONBLOCK);
	if (fd < 0) return;
	int slot = -1;
	for (int i = 0; i < ES_MAX_CLIENTS; i++)
		if (!conns[i]) { slot = i; break; }
	if (slot < 0) {
		syslog(LOG_WARNING, "E-esphome: %d clients already; one more refused", ES_MAX_CLIENTS);
		close(fd);
		return;
	}
	es_conn_t *c = calloc(1, sizeof *c);
	if (!c) { close(fd); return; }
	int one = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	c->fd = fd;
	c->st = ST_FIRST;
	c->last_rx = mono();
	char host[INET6_ADDRSTRLEN] = "?";
	if (sa.ss_family == AF_INET6) {
		const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)&sa;
		/* An IPv4 client on a dual stack socket: show it as IPv4. */
		if (IN6_IS_ADDR_V4MAPPED(&s6->sin6_addr)) inet_ntop(AF_INET, &s6->sin6_addr.s6_addr[12], host, sizeof host);
		else inet_ntop(AF_INET6, &s6->sin6_addr, host, sizeof host);
	} else if (sa.ss_family == AF_INET) {
		inet_ntop(AF_INET, &((const struct sockaddr_in *)&sa)->sin_addr, host, sizeof host);
	}
	snprintf(c->peer, sizeof c->peer, "%s", host);
	conns[slot] = c;
}

int es_start(const es_handlers_t *h, const char *name, const char *mac, const uint8_t *k)
{
	H = h;
	snprintf(dev_name, sizeof dev_name, "%s", name);
	snprintf(dev_mac, sizeof dev_mac, "%s", mac);
	has_key = k != NULL;
	if (k) memcpy(key, k, NOISE_KEY);

	int one = 1, zero = 0;
	lfd = socket(AF_INET6, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (lfd >= 0) {
		struct sockaddr_in6 a6 = { .sin6_family = AF_INET6, .sin6_port = htons(ES_PORT), .sin6_addr = in6addr_any };
		setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
		setsockopt(lfd, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof zero);
		if (bind(lfd, (struct sockaddr *)&a6, sizeof a6) != 0) { close(lfd); lfd = -1; }
	}
	if (lfd < 0) {                      /* a kernel without IPv6 */
		struct sockaddr_in a4 = { .sin_family = AF_INET, .sin_port = htons(ES_PORT), .sin_addr.s_addr = htonl(INADDR_ANY) };
		lfd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
		if (lfd < 0) goto fail;
		setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
		if (bind(lfd, (struct sockaddr *)&a4, sizeof a4) != 0) goto fail;
	}
	if (listen(lfd, 4) != 0) goto fail;
	syslog(LOG_NOTICE, "esphome: API on port %d, %s", ES_PORT,
	       has_key ? "encrypted" : "no key yet (Home Assistant will give one)");
	return 0;
fail:
	syslog(LOG_ERR, "E-esphome: cannot listen on port %d: %m", ES_PORT);
	if (lfd >= 0) close(lfd);
	lfd = -1;
	return -1;
}

void es_stop(void)
{
	for (int i = 0; i < ES_MAX_CLIENTS; i++)
		if (conns[i]) {
			if (conns[i]->hello && conns[i]->st != ST_CLOSING) es_send(conns[i], ES_DISCONNECT_REQ, NULL);
			conn_free(i);
		}
	if (lfd >= 0) close(lfd);
	lfd = -1;
	noise_wipe(key, sizeof key);
}

/* Waiting for a key switch: poll() should not sleep past it. */
int es_poll_timeout(int ms)
{
	if (!key_switch_at) return ms;
	long long left = key_switch_at - mono_ms();
	return left < 0 ? 0 : left < ms ? (int)left : ms;
}

int es_poll_fds(struct pollfd *fds, int max)
{
	int n = 0;
	if (lfd >= 0 && n < max) fds[n++] = (struct pollfd){ .fd = lfd, .events = POLLIN };
	for (int i = 0; i < ES_MAX_CLIENTS && n < max; i++)
		if (conns[i])
			fds[n++] = (struct pollfd){ .fd = conns[i]->fd,
				.events = (short)(POLLIN | (conns[i]->tx.n > conns[i]->txoff ? POLLOUT : 0)) };
	return n;
}

/* The sessions from before a new key, once its moment has come. */
static void es_key_switch(void)
{
	if (!key_switch_at || mono_ms() < key_switch_at) return;
	key_switch_at = 0;
	for (int i = 0; i < ES_MAX_CLIENTS; i++)
		if (conns[i] && conns[i]->before_key && conns[i]->st != ST_CLOSING) {
			if (conns[i]->hello) es_send(conns[i], ES_DISCONNECT_REQ, NULL);
			conns[i]->st = ST_CLOSING;
		}
}

void es_poll_handle(const struct pollfd *fds, int n)
{
	for (int j = 0; j < n; j++) {
		if (!fds[j].revents) continue;
		if (fds[j].fd == lfd) { accept_one(); continue; }
		for (int i = 0; i < ES_MAX_CLIENTS; i++) {
			es_conn_t *c = conns[i];
			if (!c || c->fd != fds[j].fd) continue;
			if (fds[j].revents & POLLOUT) flush(c);
			if (fds[j].revents & (POLLIN | POLLHUP | POLLERR)) conn_read(c);
		}
	}
	es_key_switch();
	/* Closing: what was queued (a reject, a disconnect) goes first. */
	for (int i = 0; i < ES_MAX_CLIENTS; i++)
		if (conns[i] && conns[i]->st == ST_CLOSING) {
			flush(conns[i]);
			conn_free(i);
		}
}

void es_tick(void)
{
	time_t now = mono();
	pb_t none = {0};
	for (int i = 0; i < ES_MAX_CLIENTS; i++) {
		es_conn_t *c = conns[i];
		if (!c) continue;
		if (now - c->last_rx > DROP_AFTER || (c->st != ST_DATA && c->st != ST_PLAIN && now - c->last_rx > 30)) {
			syslog(LOG_INFO, "esphome: %s silent; dropped", c->peer);
			conn_free(i);
			continue;
		}
		if (c->hello && now - c->last_rx > PING_AFTER && (!c->last_ping || now - c->last_ping > PING_AFTER)) {
			es_send(c, ES_PING_REQ, &none);
			c->last_ping = now;
		}
		if (c->st == ST_CLOSING) { flush(c); conn_free(i); }
	}
}
