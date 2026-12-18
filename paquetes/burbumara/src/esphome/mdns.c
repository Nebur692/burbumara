/*
 * mDNS responder for _esphomelib._tcp (see mdns.h).
 *
 * BurbuMara (c) Nebur692 - GPL-2.0
 */
#define _GNU_SOURCE
#include "mdns.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#include "api.h"

#define MDNS_PORT   5353
#define TTL_HOST    120              /* RFC 6762 10: host names, SRV */
#define TTL_OTHER   4500             /* PTR, TXT */
#define T_A     1
#define T_PTR   12
#define T_TXT   16
#define T_AAAA  28
#define T_SRV   33
#define T_ANY   255
#define FLUSH   0x8000               /* cache-flush bit: records only we own */
#define MAX_PKT 1400
/* Our own multicast back to us: only the bench wants it (a browser on the
 * same machine). */
#ifndef MDNS_LOOP
#define MDNS_LOOP 0
#endif

static int fd = -1;
static char host[64], ifname[IFNAMSIZ];
static char txt[MDNS_MAX_TXT][128];
static int ntxt;
static struct in_addr addr;          /* the address announced, 0 = none */
static int announce_left;            /* RFC 6762 8.3: at least two, a second apart */
static time_t next_announce;

static time_t mono(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec;
}

static struct in_addr if_addr(void)
{
	struct in_addr a = { 0 };
	struct ifreq ifr;
	int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (s < 0) return a;
	memset(&ifr, 0, sizeof ifr);
	snprintf(ifr.ifr_name, sizeof ifr.ifr_name, "%s", ifname);
	if (ioctl(s, SIOCGIFADDR, &ifr) == 0) a = ((struct sockaddr_in *)&ifr.ifr_addr)->sin_addr;
	close(s);
	return a;
}

/* ------------------------------------------------------------------ */
/* Writing a packet                                                    */

typedef struct { uint8_t b[MAX_PKT]; size_t n; int over; uint16_t an, ar; } pkt_t;

static void put(pkt_t *p, const void *d, size_t n)
{
	if (p->n + n > sizeof p->b) { p->over = 1; return; }
	memcpy(p->b + p->n, d, n);
	p->n += n;
}
static void put16(pkt_t *p, unsigned v) { uint8_t t[2] = { (uint8_t)(v >> 8), (uint8_t)v }; put(p, t, 2); }
static void put32(pkt_t *p, uint32_t v) { put16(p, v >> 16); put16(p, v & 0xffff); }

/* A name from dotted labels: "a.b.local" (no compression on the way out). */
static void put_name(pkt_t *p, const char *dotted)
{
	const char *s = dotted;
	while (*s) {
		const char *e = strchr(s, '.');
		size_t l = e ? (size_t)(e - s) : strlen(s);
		uint8_t lb = (uint8_t)(l > 63 ? 63 : l);
		put(p, &lb, 1);
		put(p, s, lb);
		s += l;
		if (*s == '.') s++;
	}
	put(p, "", 1);
}

/* Record names. */
static void svc(char *o, size_t n) { snprintf(o, n, "_esphomelib._tcp.local"); }
static void inst(char *o, size_t n) { snprintf(o, n, "%s._esphomelib._tcp.local", host); }
static void hostname(char *o, size_t n) { snprintf(o, n, "%s.local", host); }

/* One resource record; ttl 0 says goodbye. Header fields are counted by the
 * caller through which counter it passes. */
static void rr(pkt_t *p, uint16_t *count, int type, uint32_t ttl)
{
	char name[160], target[160];
	size_t lenpos;
	switch (type) {
	case T_PTR:
		svc(name, sizeof name);
		put_name(p, name);
		put16(p, T_PTR); put16(p, 1); put32(p, ttl);
		lenpos = p->n; put16(p, 0);
		inst(target, sizeof target);
		put_name(p, target);
		break;
	case T_SRV:
		inst(name, sizeof name);
		put_name(p, name);
		put16(p, T_SRV); put16(p, 1 | FLUSH); put32(p, ttl);
		lenpos = p->n; put16(p, 0);
		put16(p, 0); put16(p, 0); put16(p, ES_PORT);
		hostname(target, sizeof target);
		put_name(p, target);
		break;
	case T_TXT:
		inst(name, sizeof name);
		put_name(p, name);
		put16(p, T_TXT); put16(p, 1 | FLUSH); put32(p, ttl);
		lenpos = p->n; put16(p, 0);
		for (int i = 0; i < ntxt; i++) {
			uint8_t l = (uint8_t)strlen(txt[i]);
			put(p, &l, 1);
			put(p, txt[i], l);
		}
		if (!ntxt) put(p, "", 1);
		break;
	case T_A:
		if (!addr.s_addr) return;
		hostname(name, sizeof name);
		put_name(p, name);
		put16(p, T_A); put16(p, 1 | FLUSH); put32(p, ttl);
		lenpos = p->n; put16(p, 4);
		put(p, &addr, 4);
		break;
	default:
		return;
	}
	if (p->over) return;
	size_t rl = p->n - lenpos - 2;
	p->b[lenpos] = (uint8_t)(rl >> 8);
	p->b[lenpos + 1] = (uint8_t)rl;
	(*count)++;
}

/* The DNS-SD service list's PTR (RFC 6763 9). */
static void rr_services(pkt_t *p, uint16_t *count)
{
	char target[64];
	size_t lenpos;
	put_name(p, "_services._dns-sd._udp.local");
	put16(p, T_PTR); put16(p, 1); put32(p, TTL_OTHER);
	lenpos = p->n; put16(p, 0);
	svc(target, sizeof target);
	put_name(p, target);
	if (p->over) return;
	size_t rl = p->n - lenpos - 2;
	p->b[lenpos] = (uint8_t)(rl >> 8);
	p->b[lenpos + 1] = (uint8_t)rl;
	(*count)++;
}

static void header(pkt_t *p, uint16_t id)
{
	memset(p, 0, sizeof *p);
	put16(p, id);
	put16(p, 0x8400);                /* response, authoritative */
	put16(p, 0); put16(p, 0); put16(p, 0); put16(p, 0);
}

static void finish(pkt_t *p)
{
	p->b[6] = (uint8_t)(p->an >> 8); p->b[7] = (uint8_t)p->an;
	p->b[10] = (uint8_t)(p->ar >> 8); p->b[11] = (uint8_t)p->ar;
}

static void send_to(const pkt_t *p, const struct sockaddr_in *to)
{
	if (p->over || fd < 0) return;
	if (sendto(fd, p->b, p->n, 0, (const struct sockaddr *)to, sizeof *to) < 0 && errno != EAGAIN)
		syslog(LOG_DEBUG, "mdns: send: %m");
}

static struct sockaddr_in group(void)
{
	struct sockaddr_in g = { .sin_family = AF_INET, .sin_port = htons(MDNS_PORT) };
	inet_pton(AF_INET, "224.0.0.251", &g.sin_addr);
	return g;
}

/* Everything we have, multicast: an announcement, or a goodbye (ttl 0). */
static void announce(int bye)
{
	pkt_t p;
	struct sockaddr_in g = group();
	header(&p, 0);
	rr(&p, &p.an, T_PTR, bye ? 0 : TTL_OTHER);
	rr(&p, &p.an, T_SRV, bye ? 0 : TTL_HOST);
	rr(&p, &p.an, T_TXT, bye ? 0 : TTL_OTHER);
	rr(&p, &p.an, T_A, bye ? 0 : TTL_HOST);
	finish(&p);
	send_to(&p, &g);
}

/* ------------------------------------------------------------------ */
/* Reading a query                                                     */

/* A name at off (with compression) as lowercase dotted text. The offset
 * after it, or -1. */
static int read_name(const uint8_t *b, size_t n, size_t off, char *out, size_t size)
{
	size_t o = 0, pos = off;
	int jumped = 0, hops = 0;
	int after = -1;
	for (;;) {
		if (pos >= n) return -1;
		uint8_t l = b[pos];
		if ((l & 0xc0) == 0xc0) {
			if (pos + 1 >= n || ++hops > 16) return -1;
			if (!jumped) after = (int)(pos + 2);
			jumped = 1;
			pos = ((size_t)(l & 0x3f) << 8) | b[pos + 1];
			continue;
		}
		if (l & 0xc0) return -1;
		pos++;
		if (l == 0) break;
		if (pos + l > n) return -1;
		if (o && o < size - 1) out[o++] = '.';
		for (uint8_t i = 0; i < l; i++)
			if (o < size - 1) out[o++] = (char)tolower(b[pos + i]);
		pos += l;
	}
	out[o] = 0;
	return jumped ? after : (int)pos;
}

static void lower(char *s) { for (; *s; s++) *s = (char)tolower((unsigned char)*s); }

static void on_query(const uint8_t *b, size_t n, const struct sockaddr_in *from)
{
	if (n < 12 || (b[2] & 0x80)) return;          /* responses are not for us */
	uint16_t id = (uint16_t)(b[0] << 8 | b[1]);
	unsigned qd = (unsigned)(b[4] << 8 | b[5]);
	int legacy = ntohs(from->sin_port) != MDNS_PORT;
	int unicast = legacy;
	int want_ptr = 0, want_srv = 0, want_txt = 0, want_a = 0, want_services = 0;
	char sname[160], iname[160], hname[160], q[256];
	svc(sname, sizeof sname); inst(iname, sizeof iname); hostname(hname, sizeof hname);
	lower(iname); lower(hname);
	size_t off = 12, qstart = 12, qend = 12;
	for (unsigned i = 0; i < qd; i++) {
		int r = read_name(b, n, off, q, sizeof q);
		if (r < 0 || (size_t)r + 4 > n) return;
		unsigned type = (unsigned)(b[r] << 8 | b[r + 1]);
		unsigned cls = (unsigned)(b[r + 2] << 8 | b[r + 3]);
		off = (size_t)r + 4;
		qend = off;
		if ((cls & 0x7fff) != 1 && (cls & 0x7fff) != T_ANY) continue;
		int hit = 0;
		if (!strcmp(q, sname) && (type == T_PTR || type == T_ANY)) want_ptr = hit = 1;
		if (!strcmp(q, "_services._dns-sd._udp.local") && (type == T_PTR || type == T_ANY)) want_services = hit = 1;
		if (!strcmp(q, iname) && (type == T_SRV || type == T_ANY)) want_srv = hit = 1;
		if (!strcmp(q, iname) && (type == T_TXT || type == T_ANY)) want_txt = hit = 1;
		if (!strcmp(q, hname) && (type == T_A || type == T_ANY)) want_a = hit = 1;
		if (hit && (cls & 0x8000)) unicast = 1;   /* QU question */
	}
	if (!(want_ptr | want_srv | want_txt | want_a | want_services)) return;

	pkt_t p;
	header(&p, legacy ? id : 0);
	if (legacy) {
		/* A one-shot resolver wants its question back (RFC 6762 6.7). */
		p.b[4] = b[4]; p.b[5] = b[5];
		put(&p, b + qstart, qend - qstart);
	}
	if (want_services) rr_services(&p, &p.an);
	if (want_ptr) rr(&p, &p.an, T_PTR, TTL_OTHER);
	if (want_srv) rr(&p, &p.an, T_SRV, TTL_HOST);
	if (want_txt) rr(&p, &p.an, T_TXT, TTL_OTHER);
	if (want_a) rr(&p, &p.an, T_A, TTL_HOST);
	/* What a browser will ask next, in the same answer (RFC 6763 12). */
	if (want_ptr && !want_srv) rr(&p, &p.ar, T_SRV, TTL_HOST);
	if (want_ptr && !want_txt) rr(&p, &p.ar, T_TXT, TTL_OTHER);
	if ((want_ptr || want_srv) && !want_a) rr(&p, &p.ar, T_A, TTL_HOST);
	finish(&p);
	if (unicast) {
		send_to(&p, from);
	} else {
		struct sockaddr_in g = group();
		send_to(&p, &g);
	}
}

/* ------------------------------------------------------------------ */

int mdns_start(const char *h, const char *iface)
{
	snprintf(host, sizeof host, "%s", h);
	snprintf(ifname, sizeof ifname, "%s", iface);
	fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0) goto fail;
	int one = 1;
	unsigned char ttl = 255, loop = MDNS_LOOP;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#ifdef SO_REUSEPORT
	setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one);
#endif
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(MDNS_PORT), .sin_addr.s_addr = htonl(INADDR_ANY) };
	if (bind(fd, (struct sockaddr *)&a, sizeof a) != 0) goto fail;
	setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
	setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof loop);
	addr = if_addr();
	struct ip_mreqn m = { .imr_ifindex = (int)if_nametoindex(ifname) };
	inet_pton(AF_INET, "224.0.0.251", &m.imr_multiaddr);
	if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof m) != 0)
		syslog(LOG_WARNING, "E-mdns: cannot join the mDNS group on %s yet: %m", ifname);
	setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &m, sizeof m);
	announce_left = 3;
	next_announce = 0;
	return 0;
fail:
	syslog(LOG_ERR, "E-mdns: cannot listen on port %d: %m", MDNS_PORT);
	if (fd >= 0) close(fd);
	fd = -1;
	return -1;
}

void mdns_set_txt(const char *const *t, int n)
{
	int changed = n != ntxt;
	if (n > MDNS_MAX_TXT) n = MDNS_MAX_TXT;
	for (int i = 0; i < n; i++) {
		if (!changed && strcmp(txt[i], t[i])) changed = 1;
		snprintf(txt[i], sizeof txt[i], "%s", t[i]);
	}
	ntxt = n;
	if (changed) { announce_left = 2; next_announce = 0; }
}

void mdns_stop(void)
{
	if (fd < 0) return;
	announce(1);
	close(fd);
	fd = -1;
}

int mdns_poll_fds(struct pollfd *fds, int max)
{
	if (fd < 0 || max < 1) return 0;
	fds[0] = (struct pollfd){ .fd = fd, .events = POLLIN };
	return 1;
}

void mdns_poll_handle(const struct pollfd *fds, int n)
{
	for (int i = 0; i < n; i++) {
		if (fds[i].fd != fd || !(fds[i].revents & POLLIN)) continue;
		for (int k = 0; k < 16; k++) {
			uint8_t b[1500];
			struct sockaddr_in from;
			socklen_t fl = sizeof from;
			ssize_t r = recvfrom(fd, b, sizeof b, 0, (struct sockaddr *)&from, &fl);
			if (r <= 0) break;
			if (from.sin_family == AF_INET) on_query(b, (size_t)r, &from);
		}
	}
}

void mdns_tick(void)
{
	if (fd < 0) return;
	time_t now = mono();
	/* A new address (DHCP, the WiFi coming back): join the group again on
	 * it and tell everyone. */
	struct in_addr a = if_addr();
	if (a.s_addr != addr.s_addr) {
		addr = a;
		if (a.s_addr) {
			struct ip_mreqn m = { .imr_ifindex = (int)if_nametoindex(ifname) };
			inet_pton(AF_INET, "224.0.0.251", &m.imr_multiaddr);
			setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof m);
			announce_left = 3;
			next_announce = 0;
		}
	}
	if (announce_left > 0 && addr.s_addr && now >= next_announce) {
		announce(0);
		announce_left--;
		next_announce = now + 1;
	}
}
