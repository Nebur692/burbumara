/*
 * A small mDNS responder (RFC 6762/6763) for the one service the camera
 * offers Home Assistant: <host>._esphomelib._tcp.local on port 6053, with
 * the TXT records an ESPHome device has, and <host>.local's IPv4 address.
 * It answers questions (multicast, or unicast when asked: a QU question or
 * a one-shot query from another port), announces itself at start and when
 * its address or TXT records change, and says goodbye at stop.
 *
 * BurbuMara (c) Nebur692 - GPL-2.0
 */
#ifndef BURBUMARA_MDNS_H
#define BURBUMARA_MDNS_H

#include <poll.h>

#define MDNS_MAX_TXT 12

/* host: the device name (a DNS label: letters, digits, '-'); iface: the
 * interface whose IPv4 address is announced. 0, or -1 (logged). */
int mdns_start(const char *host, const char *iface);
/* The TXT records, "key=value" each (copied); a change is announced. */
void mdns_set_txt(const char *const *txt, int n);
void mdns_stop(void);

int mdns_poll_fds(struct pollfd *fds, int max);
void mdns_poll_handle(const struct pollfd *fds, int n);
/* About once a second: announcements and the address watch. */
void mdns_tick(void);

#endif
