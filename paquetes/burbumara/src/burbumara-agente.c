/*
 * burbumara-agente: the camera in Home Assistant, over MQTT.
 *
 * One small resident process with its own MQTT 3.1.1 client (no library, no
 * helper processes while idle). It announces every entity with a single
 * device discovery message, publishes their state, and turns commands from
 * Home Assistant into "burbumara-conf set KEY VALUE", the one place that
 * checks and applies settings. Firmware updates come from the project's
 * GitHub releases.
 *
 * Topics (BASE = burbumara/<device id>):
 *   BASE/availability       online / offline (last will)
 *   BASE/state              settings, JSON, retained
 *   BASE/sensors            diagnostics, JSON, retained, every minute if changed
 *   BASE/update             firmware versions, JSON, retained
 *   BASE/set/<entity>       commands from Home Assistant
 *   BASE/cmd/restart        PRESS: reboot the camera
 *   BASE/cmd/update         install: start the firmware update
 *   BASE/cmd/play           an http(s) URL for the speaker
 *   BASE/cmd/chime          PRESS: the chime;  BASE/cmd/stop  PRESS: silence
 *   BASE/talk               ON while the speaker plays (two-way talk), retained
 *
 * BurbuMara (c) Nebur692 - GPL-2.0
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <fcntl.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#ifndef BURBUMARA_REPO
#define BURBUMARA_REPO "Nebur692/burbumara"
#endif
#ifndef CONF_FILE
#define CONF_FILE     "/etc/burbumara.conf"
#endif
#ifndef VERSION_FILE
#define VERSION_FILE  "/usr/share/burbumara/version"
#endif
#ifndef OS_RELEASE
#define OS_RELEASE    "/etc/os-release"
#endif
#ifndef CONF_TOOL
#define CONF_TOOL     "/usr/sbin/burbumara-conf"
#endif
#ifndef MEMINFO_FILE
#define MEMINFO_FILE  "/proc/meminfo"
#endif
#ifndef OTA_LAST
#define OTA_LAST      "/etc/burbumara-ota.last"
#endif
#ifndef OTA_TOOL
#define OTA_TOOL      "/usr/sbin/burbumara-ota"
#endif
#ifndef PRUDYNT_SOCK
#define PRUDYNT_SOCK  "/run/prudynt/prudynt.sock"
#endif
#ifndef RUN_DIR
#define RUN_DIR       "/run/burbumara"
#endif
#ifndef SD_BLOCK
#define SD_BLOCK      "/sys/block/mmcblk0"
#endif
#ifndef MODE_FILE
#define MODE_FILE     "/run/thingino/daynight_mode"
#endif
#ifndef WIFI_IF
#define WIFI_IF       "wlan0"
#endif
#ifndef WIRELESS_FILE
#define WIRELESS_FILE "/proc/net/wireless"
#endif
#ifndef LATEST_URL
#define LATEST_URL    "https://api.github.com/repos/" BURBUMARA_REPO "/releases/latest"
#endif
/* Every release, newest first, the ones marked as a test included. */
#ifndef LATEST_TEST_URL
#define LATEST_TEST_URL "https://api.github.com/repos/" BURBUMARA_REPO "/releases?per_page=1"
#endif
/* Where the parts of one version are: the updater is always told which. */
#ifndef RELEASE_BASE
#define RELEASE_BASE  "https://github.com/" BURBUMARA_REPO "/releases/download/v"
#endif
#ifndef REBOOT_CMD
#define REBOOT_CMD    "/sbin/reboot"
#endif
#ifndef FIRST_CHECK
#define FIRST_CHECK   60            /* first update check, s after start */
#endif
#ifndef PLAY_FIFO
#define PLAY_FIFO     "/run/prudynt/audio_out"        /* prudynt: PLAY url=… / path=… */
#endif
#ifndef PLAY_CTRL
#define PLAY_CTRL     "/run/prudynt/audio_out_ctrl"   /* prudynt: STOP */
#endif
#ifndef CHIME_FILE
#define CHIME_FILE    "/usr/share/burbumara/timbre.wav"
#endif
#define KEEPALIVE     60
#define SENSOR_EVERY  60
#define TALK_EVERY    2             /* s between looks at "is the speaker playing" */
#define PLAY_URL_MAX  255
#define UPDATE_EVERY  (6 * 3600)

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */

static void lg(int prio, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsyslog(prio, fmt, ap);
	va_end(ap);
}

static time_t mono(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec;
}

/* Growable string. */
typedef struct { char *s; size_t n, cap; } buf_t;

static void bput(buf_t *b, const char *s, size_t n)
{
	if (b->n + n + 1 > b->cap) {
		size_t c = b->cap ? b->cap * 2 : 1024;
		while (c < b->n + n + 1) c *= 2;
		char *p = realloc(b->s, c);
		if (!p) { lg(LOG_ERR, "E-agente: out of memory"); exit(1); }
		b->s = p; b->cap = c;
	}
	memcpy(b->s + b->n, s, n);
	b->n += n;
	b->s[b->n] = 0;
}

static void bprintf(buf_t *b, const char *fmt, ...)
{
	/* Never truncates: a cut line would break the JSON it belongs to. */
	char tmp[512], *big = NULL;
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
	va_end(ap);
	if (n < 0) return;
	if ((size_t)n >= sizeof tmp) {
		big = malloc((size_t)n + 1);
		if (!big) { lg(LOG_ERR, "E-agente: out of memory"); exit(1); }
		va_start(ap, fmt);
		vsnprintf(big, (size_t)n + 1, fmt, ap);
		va_end(ap);
	}
	bput(b, big ? big : tmp, (size_t)n);
	free(big);
}

static void bclear(buf_t *b) { b->n = 0; if (b->s) b->s[0] = 0; }

/* Copy a string, cut to fit (snprintf "%s" does the same, but gcc -Os warns). */
static void scopy(char *d, size_t size, const char *s)
{
	size_t n = strlen(s);
	if (n >= size) n = size - 1;
	memcpy(d, s, n);
	d[n] = 0;
}

static int read_file(const char *path, char *out, size_t size)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return -1;
	ssize_t n = read(fd, out, size - 1);
	close(fd);
	if (n < 0) return -1;
	out[n] = 0;
	return (int)n;
}

/* A /proc/meminfo value in kB, by its key at the start of a line
 * ("Cached:" must not match "SwapCached:"); -1 if it is not there. */
static long meminfo(const char *t, const char *key)
{
	size_t k = strlen(key);
	for (const char *p = t; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL)
		if (!strncmp(p, key, k)) return atol(p + k);
	return -1;
}

/* KEY=VALUE lookup like burbumara-conf's val(): last line wins, CR and one
 * pair of double quotes stripped. Values are data: copied, never run. */
static int kv_get(const char *text, const char *key, char *out, size_t size)
{
	size_t kl = strlen(key);
	int found = 0;
	const char *p = text;
	while (p && *p) {
		const char *e = strchr(p, '\n');
		size_t len = e ? (size_t)(e - p) : strlen(p);
		const char *q = p;
		while (q < p + len && (*q == ' ' || *q == '\t')) q++;
		if ((size_t)(p + len - q) > kl && !strncmp(q, key, kl)) {
			const char *v = q + kl;
			while (v < p + len && (*v == ' ' || *v == '\t')) v++;
			if (v < p + len && *v == '=') {
				v++;
				const char *ve = p + len;
				while (ve > v && (ve[-1] == '\r' || ve[-1] == ' ' || ve[-1] == '\t')) ve--;
				while (v < ve && (*v == ' ' || *v == '\t')) v++;
				if (ve - v >= 2 && *v == '"' && ve[-1] == '"') { v++; ve--; }
				size_t vl = (size_t)(ve - v);
				if (vl >= size) vl = size - 1;
				memcpy(out, v, vl);
				out[vl] = 0;
				found = 1;
			}
		}
		p = e ? e + 1 : NULL;
	}
	return found;
}

/* Only characters that are safe inside a JSON string and a topic. */
static void clean(char *s)
{
	for (; *s; s++)
		if (*s == '"' || *s == '\\' || (unsigned char)*s < 0x20 || *s == '+' || *s == '#')
			*s = '_';
}

/* Run a program (no shell) and collect its output. Returns the exit code. */
/* Run a program; its output into out. in, if given, is its stdin: the way a
 * password is handed over (a command line is visible to ps). */
static int run_in(char *const argv[], const char *in, char *out, size_t size)
{
	int pfd[2], ifd[2] = { -1, -1 };
	if (pipe2(pfd, O_CLOEXEC) < 0) return -1;
	if (in && pipe2(ifd, O_CLOEXEC) < 0) { close(pfd[0]); close(pfd[1]); return -1; }
	pid_t pid = fork();
	if (pid < 0) {
		close(pfd[0]); close(pfd[1]);
		if (in) { close(ifd[0]); close(ifd[1]); }
		return -1;
	}
	if (pid == 0) {
		/* Every other descriptor of ours closes on exec (O_CLOEXEC):
		 * a daemon the program starts (prudynt, daynightd when the
		 * camera wakes) must not keep our pipe or the broker's socket. */
		dup2(pfd[1], 1);
		int nul = open("/dev/null", O_RDWR | O_CLOEXEC);
		if (nul >= 0) { dup2(in ? ifd[0] : nul, 0); dup2(nul, 2); }
		execv(argv[0], argv);
		_exit(127);
	}
	close(pfd[1]);
	if (in) {
		/* A short line: it fits the pipe, so it never blocks. */
		close(ifd[0]);
		size_t l = strlen(in);
		if (write(ifd[1], in, l) != (ssize_t)l || write(ifd[1], "\n", 1) != 1) {}
		close(ifd[1]);
	}
	size_t n = 0;
	if (out && size) out[0] = 0;
	/* Read until the pipe ends, or until the program has ended and has
	 * nothing more ready: something it started in the background may
	 * still hold its standard output, and that must not hang us (the
	 * broker drops a client that stops answering). */
	int st = 0, reaped = 0;
	for (;;) {
		char tmp[512];
		struct pollfd p = { .fd = pfd[0], .events = POLLIN };
		/* Once the program has ended, only what is already in the
		 * pipe is read: a daemon that keeps writing cannot hold us. */
		if (!reaped && waitpid(pid, &st, WNOHANG) == pid) reaped = 1;
		int pr = poll(&p, 1, reaped ? 0 : 500);
		if (pr < 0 && errno == EINTR) continue;
		if (pr == 0) {
			if (reaped) break;
			continue;
		}
		if (pr < 0) break;
		ssize_t r = read(pfd[0], tmp, sizeof tmp);
		if (r < 0 && errno == EINTR) continue;
		if (r <= 0) break;
		if (out && n + 1 < size) {
			size_t c = (size_t)r;
			if (c > size - 1 - n) c = size - 1 - n;
			memcpy(out + n, tmp, c);
			n += c;
			out[n] = 0;
		}
	}
	close(pfd[0]);
	if (!reaped)
		while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int run(char *const argv[], char *out, size_t size) { return run_in(argv, NULL, out, size); }

/* ------------------------------------------------------------------ */
/* Settings and identity                                               */

static struct {
	char host[128], port[8], user[128], pass[128];
	int es;                       /* entity names in Spanish */
	char id[32], base[64], mac[18], name[64], model[96], version[32];
} C;

static void load_identity(void)
{
	char text[4096], v[128];

	if (read_file(CONF_FILE, text, sizeof text) < 0) text[0] = 0;
	C.host[0] = 0;
	kv_get(text, "MQTT_HOST", C.host, sizeof C.host);
	strcpy(C.port, "1883");
	kv_get(text, "MQTT_PORT", C.port, sizeof C.port);
	C.user[0] = C.pass[0] = 0;
	kv_get(text, "MQTT_USER", C.user, sizeof C.user);
	kv_get(text, "MQTT_PASS", C.pass, sizeof C.pass);
	C.es = kv_get(text, "LANGUAGE", v, sizeof v) && !strcmp(v, "es");

	strcpy(C.mac, "00:00:00:00:00:00");
	if (read_file("/sys/class/net/" WIFI_IF "/address", v, sizeof v) > 0) {
		v[strcspn(v, "\n")] = 0;
		if (strlen(v) == 17) strcpy(C.mac, v);
	}
	char hex[7];
	snprintf(hex, sizeof hex, "%c%c%c%c%c%c", C.mac[9], C.mac[10], C.mac[12],
		 C.mac[13], C.mac[15], C.mac[16]);
	snprintf(C.id, sizeof C.id, "burbumara_%s", hex);
	snprintf(C.base, sizeof C.base, "burbumara/%s", C.id);

	if (read_file("/etc/hostname", v, sizeof v) > 0) v[strcspn(v, "\n")] = 0;
	else strcpy(v, C.id);
	scopy(C.name, sizeof C.name, v);
	clean(C.name);

	strcpy(C.model, "BurbuMara camera");
	if (read_file(OS_RELEASE, text, sizeof text) > 0)
		kv_get(text, "IMAGE_NAME", C.model, sizeof C.model);
	clean(C.model);

	strcpy(C.version, "0");
	if (read_file(VERSION_FILE, v, sizeof v) > 0) {
		v[strcspn(v, "\n")] = 0;
		scopy(C.version, sizeof C.version, v);
	}
	clean(C.version);
}

/* ------------------------------------------------------------------ */
/* Entities                                                            */

enum kind { SWITCH, SELECT, NUMBER, TEXT };

typedef struct {
	const char *obj, *en, *es, *key, *icon;
	enum kind kind;
	int invert;                    /* switch: shown ON when the setting is off */
	int optional;                  /* only if "state" prints it: a part not every camera has */
	const char *values[4];         /* select: what burbumara-conf takes   */
	const char *lab_en[4], *lab_es[4];
	int min, max;                  /* number; text: length */
} ent_t;

#define E(o, n_en, n_es, k, ic, kd) .obj = o, .en = n_en, .es = n_es, .key = k, .icon = ic, .kind = kd
static const ent_t ENTS[] = {
	{ E("camera", "Camera", "Cámara", "STANDBY", "mdi:cctv", SWITCH), .invert = 1 },
	{ E("daynight", "Day/night", "Día/noche", "DAYNIGHT", "mdi:theme-light-dark", SELECT),
	  .values = { "auto", "day", "night" }, .lab_en = { "Auto", "Day", "Night" },
	  .lab_es = { "Automático", "Día", "Noche" } },
	{ E("ir_leds", "Infrared LEDs", "LED infrarrojos", "IR_LEDS", "mdi:led-on", SWITCH) },
	/* Only on a camera that has the part: "state" prints them there alone. */
	{ E("ir_level", "Infrared brightness", "Intensidad del infrarrojo", "IR_LEVEL", "mdi:brightness-6", NUMBER),
	  .min = 1, .max = 100, .optional = 1 },
	{ E("status_led", "Status LED", "LED de estado", "STATUS_LED", "mdi:led-variant-on", SWITCH), .optional = 1 },
	{ E("flip", "Rotate 180°", "Girar 180°", "FLIP", "mdi:rotate-3d-variant", SWITCH) },
	{ E("mains", "Mains frequency", "Frecuencia de la red", "MAINS_HZ", "mdi:sine-wave", SELECT),
	  .values = { "50", "60", "off" }, .lab_en = { "50 Hz", "60 Hz", "Off" },
	  .lab_es = { "50 Hz", "60 Hz", "Apagado" } },
	{ E("codec", "Main stream codec", "Códec principal", "CODEC_CH0", "mdi:filmstrip", SELECT),
	  .values = { "h265", "h264" }, .lab_en = { "H.265", "H.264" }, .lab_es = { "H.265", "H.264" } },
	{ E("detect", "Detection stream", "Emisión de detección", "DETECT_RES", "mdi:motion-sensor", SELECT),
	  .values = { "640x360", "1280x720" }, .lab_en = { "640x360", "1280x720" },
	  .lab_es = { "640x360", "1280x720" } },
	{ E("mic", "Microphone", "Micrófono", "MIC", "mdi:microphone", SWITCH) },
	{ E("mic_vol", "Microphone volume", "Volumen del micrófono", "MIC_VOL", "mdi:microphone-plus", NUMBER),
	  .min = -30, .max = 120 },
	{ E("speaker", "Speaker", "Altavoz", "SPEAKER", "mdi:speaker", SWITCH) },
	{ E("spk_vol", "Speaker volume", "Volumen del altavoz", "SPK_VOL", "mdi:volume-high", NUMBER),
	  .min = -30, .max = 120 },
	{ E("ipv6", "IPv6", "IPv6", "IPV6", "mdi:ip-network-outline", SWITCH) },
	{ E("test_versions", "Test versions", "Versiones de prueba", "TEST_VERSIONS", "mdi:flask-outline", SWITCH) },
	/* Write only: Home Assistant never gets it back (no state). */
	{ E("root_pass", "Root password", "Contraseña de root", "ROOT_PASS", "mdi:form-textbox-password", TEXT),
	  .min = 8, .max = 63 },
};
#undef E
#define NENTS (sizeof ENTS / sizeof ENTS[0])

static const char *nm(const char *en, const char *es) { return C.es ? es : en; }
static const char *lab(const ent_t *e, int i) { return C.es ? e->lab_es[i] : e->lab_en[i]; }

/* Settings in effect, as "burbumara-conf state" prints them. */
static char conf_state[1024];

static void refresh_conf_state(void)
{
	char *argv[] = { CONF_TOOL, "state", NULL };
	if (run(argv, conf_state, sizeof conf_state) != 0)
		lg(LOG_WARNING, "E-agente: could not read the settings");
}

static void state_json(buf_t *b)
{
	char v[64];
	bput(b, "{", 1);
	for (size_t i = 0; i < NENTS; i++) {
		const ent_t *e = &ENTS[i];
		if (!kv_get(conf_state, e->key, v, sizeof v)) continue;
		clean(v);
		if (b->n > 1) bput(b, ",", 1);
		if (e->kind == SWITCH) {
			int on = !strcmp(v, "on") || !strcmp(v, "1");
			if (e->invert) on = !on;
			bprintf(b, "\"%s\":\"%s\"", e->obj, on ? "ON" : "OFF");
		} else if (e->kind == SELECT) {
			const char *l = NULL;
			for (int k = 0; k < 4 && e->values[k]; k++)
				if (!strcmp(v, e->values[k])) l = lab(e, k);
			if (l) bprintf(b, "\"%s\":\"%s\"", e->obj, l);
			else bprintf(b, "\"%s\":null", e->obj);
		} else {
			bprintf(b, "\"%s\":%d", e->obj, atoi(v));
		}
	}
	bput(b, "}", 1);
}

/* ------------------------------------------------------------------ */
/* Diagnostics                                                         */

static time_t boot_epoch;          /* once the clock is right (NTP) */

static int prudynt_metrics(char *out, size_t size)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0) return -1;
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	scopy(a.sun_path, sizeof a.sun_path, PRUDYNT_SOCK);
	struct timeval tv = { 2, 0 };
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
	if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) { close(fd); return -1; }
	if (write(fd, "METRICS\n", 8) != 8) { close(fd); return -1; }
	shutdown(fd, SHUT_WR);
	size_t n = 0;
	ssize_t r;
	while (n + 1 < size && (r = read(fd, out + n, size - 1 - n)) > 0) n += (size_t)r;
	out[n] = 0;
	close(fd);
	return (int)n;
}

static int metric(const char *text, const char *name, int stream)
{
	char pat[96];
	snprintf(pat, sizeof pat, "%s{stream=\"%d\"} ", name, stream);
	const char *p = strstr(text, pat);
	return p ? atoi(p + strlen(pat)) : -1;
}

/* ------------------------------------------------------------------ */
/* WiFi signal                                                         */

/* nl80211's numbers (linux/nl80211.h, a stable kernel ABI; not every
 * toolchain ships that header). */
#define NL80211_CMD_GET_STATION 17
#define NL80211_CMD_GET_SCAN    32
#define NL80211_ATTR_IFINDEX     3
#define NL80211_ATTR_MAC         6
#define NL80211_ATTR_STA_INFO   21
#define NL80211_ATTR_BSS        47
#define NL80211_STA_INFO_SIGNAL  7
#define NL80211_BSS_BSSID        1
#define NL80211_BSS_SIGNAL_MBM   7
#define NL80211_BSS_STATUS       9

/* The attribute "type" among the ones in [p, p+len), or NULL. */
static const struct nlattr *nla_find(const char *p, int len, unsigned short type)
{
	while (len >= NLA_HDRLEN) {
		const struct nlattr *a = (const struct nlattr *)p;
		if (a->nla_len < NLA_HDRLEN || a->nla_len > len) return NULL;
		if ((a->nla_type & NLA_TYPE_MASK) == type) return a;
		len -= NLA_ALIGN(a->nla_len);
		p += NLA_ALIGN(a->nla_len);
	}
	return NULL;
}
#define NLA_IN(a) ((const char *)(a) + NLA_HDRLEN)
#define NLA_INLEN(a) ((int)(a)->nla_len - NLA_HDRLEN)

/* One generic netlink request, with up to two attributes, and its answer:
 * every message of it goes to "each" (its attributes), until the kernel's
 * end, error or acknowledgement. Answers to another request (another
 * sequence number) are left aside. 0 on a good end, -1 otherwise. */
static unsigned nl_seq;
static int genl_talk(int s, unsigned short type, unsigned short flags, unsigned char cmd,
	unsigned short t1, const void *d1, unsigned short l1,
	unsigned short t2, const void *d2, unsigned short l2,
	void (*each)(const char *attrs, int len, void *ctx), void *ctx)
{
	char m[128] __attribute__((aligned(4)));
	memset(m, 0, sizeof m);
	struct nlmsghdr *h = (struct nlmsghdr *)m;
	struct genlmsghdr *g = (struct genlmsghdr *)NLMSG_DATA(h);
	char *p = (char *)g + GENL_HDRLEN;
	g->cmd = cmd;
	g->version = 1;
	const void *d[2] = { d1, d2 };
	unsigned short t[2] = { t1, t2 }, l[2] = { l1, l2 };
	for (int i = 0; i < 2 && t[i]; i++) {
		if (p + NLA_HDRLEN + NLA_ALIGN(l[i]) > m + sizeof m) return -1;
		struct nlattr *a = (struct nlattr *)p;
		a->nla_type = t[i];
		a->nla_len = NLA_HDRLEN + l[i];
		memcpy(p + NLA_HDRLEN, d[i], l[i]);
		p += NLA_ALIGN(a->nla_len);
	}
	h->nlmsg_len = p - m;
	h->nlmsg_type = type;
	h->nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK | flags;
	h->nlmsg_seq = ++nl_seq;
	if (send(s, m, h->nlmsg_len, 0) != (ssize_t)h->nlmsg_len) return -1;

	static char r[16384] __attribute__((aligned(4)));
	for (int k = 0; k < 64; k++) {
		int n = recv(s, r, sizeof r, 0);
		if (n <= 0) return -1;
		for (struct nlmsghdr *q = (struct nlmsghdr *)r; NLMSG_OK(q, n); q = NLMSG_NEXT(q, n)) {
			if (q->nlmsg_seq != nl_seq) continue;
			if (q->nlmsg_type == NLMSG_DONE) return 0;
			if (q->nlmsg_type == NLMSG_ERROR)
				return ((struct nlmsgerr *)NLMSG_DATA(q))->error == 0 ? 0 : -1;
			if (q->nlmsg_type == type && each && q->nlmsg_len >= NLMSG_LENGTH(GENL_HDRLEN))
				each((char *)NLMSG_DATA(q) + GENL_HDRLEN, q->nlmsg_len - NLMSG_LENGTH(GENL_HDRLEN), ctx);
		}
	}
	return -1;
}

struct wifi_ap { unsigned short fam; int have, mbm, sta, dbm; unsigned char bssid[6]; };

static void nl_family(const char *p, int len, void *ctx)
{
	const struct nlattr *a = nla_find(p, len, CTRL_ATTR_FAMILY_ID);
	if (a && NLA_INLEN(a) >= 2) memcpy(&((struct wifi_ap *)ctx)->fam, NLA_IN(a), 2);
}

/* A network the scan list holds; the one with a status is the one we are on. */
static void nl_bss(const char *p, int len, void *ctx)
{
	struct wifi_ap *w = ctx;
	const struct nlattr *b = nla_find(p, len, NL80211_ATTR_BSS);
	if (!b || w->have) return;
	const struct nlattr *st = nla_find(NLA_IN(b), NLA_INLEN(b), NL80211_BSS_STATUS);
	const struct nlattr *id = nla_find(NLA_IN(b), NLA_INLEN(b), NL80211_BSS_BSSID);
	const struct nlattr *sg = nla_find(NLA_IN(b), NLA_INLEN(b), NL80211_BSS_SIGNAL_MBM);
	if (!st || !id || NLA_INLEN(id) < 6) return;
	memcpy(w->bssid, NLA_IN(id), 6);
	w->have = 1;
	if (sg && NLA_INLEN(sg) >= 4) memcpy(&w->mbm, NLA_IN(sg), 4);
}

static void nl_station(const char *p, int len, void *ctx)
{
	struct wifi_ap *w = ctx;
	const struct nlattr *si = nla_find(p, len, NL80211_ATTR_STA_INFO);
	const struct nlattr *sg = si ? nla_find(NLA_IN(si), NLA_INLEN(si), NL80211_STA_INFO_SIGNAL) : NULL;
	if (sg && NLA_INLEN(sg) >= 1) {
		w->dbm = (signed char)*NLA_IN(sg);
		w->sta = 1;
	}
}

/* The access point's signal, dBm, asked through nl80211 (the MJSXJ02HL's
 * kernel has no wireless extensions at all). The Realtek drivers list no
 * station in a dump: the access point comes from the scan list (the network
 * with a status), and then its station by its MAC address, the signal right
 * now (what iw and wpa_cli show); the scan list's own signal, from the last
 * beacons, if that fails. Measured 18-12-2026 on both cameras: an empty
 * station dump, scan list -36/-52 dBm, station -33/-53 dBm. 1 and the
 * value, or 0. */
static int wifi_nl80211(int *dbm)
{
	unsigned ifi = if_nametoindex(WIFI_IF);
	if (!ifi) return 0;
	int s = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC);
	if (s < 0) return 0;
	struct timeval tv = { 1, 0 };
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	struct wifi_ap w;
	memset(&w, 0, sizeof w);
	if (genl_talk(s, GENL_ID_CTRL, 0, CTRL_CMD_GETFAMILY, CTRL_ATTR_FAMILY_NAME, "nl80211", 8,
			0, NULL, 0, nl_family, &w) == 0 && w.fam &&
	    genl_talk(s, w.fam, NLM_F_DUMP, NL80211_CMD_GET_SCAN, NL80211_ATTR_IFINDEX, &ifi, 4,
			0, NULL, 0, nl_bss, &w) == 0 && w.have)
		genl_talk(s, w.fam, 0, NL80211_CMD_GET_STATION, NL80211_ATTR_IFINDEX, &ifi, 4,
			NL80211_ATTR_MAC, w.bssid, 6, nl_station, &w);
	close(s);
	if (w.sta && w.dbm < 0) { *dbm = w.dbm; return 1; }
	if (w.have && w.mbm < 0) { *dbm = (w.mbm - 50) / 100; return 1; }
	return 0;
}

/* WiFi signal, dBm. nl80211 first; else the wireless extensions'
 * "wlan0: 0000   54.  -56. ...", but only a level in dBm: the Realtek
 * drivers put a 0..100 percentage there (48 on the window camera when the
 * signal was -52 dBm, 17-12-2026), and a percentage is not a dBm. */
static int wifi_dbm(int *dbm)
{
	if (wifi_nl80211(dbm)) return 1;
	char t[2048];
	if (read_file(WIRELESS_FILE, t, sizeof t) > 0) {
		char *p = strstr(t, WIFI_IF ":");
		int st, q, lvl;
		if (p && sscanf(p + strlen(WIFI_IF) + 1, "%x %d. %d.", &st, &q, &lvl) == 3 && lvl < 0 && lvl > -120) {
			*dbm = lvl;
			return 1;
		}
	}
	return 0;
}

static void sensors_json(buf_t *b)
{
	char t[2048];
	bput(b, "{", 1);

	int dbm;
	if (wifi_dbm(&dbm)) bprintf(b, "\"wifi\":%d", dbm);

	/* IP address. */
	int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (s >= 0) {
		struct ifreq ifr;
		memset(&ifr, 0, sizeof ifr);
		scopy(ifr.ifr_name, sizeof ifr.ifr_name, WIFI_IF);
		if (ioctl(s, SIOCGIFADDR, &ifr) == 0) {
			if (b->n > 1) bput(b, ",", 1);
			bprintf(b, "\"ip\":\"%s\"",
				inet_ntoa(((struct sockaddr_in *)&ifr.ifr_addr)->sin_addr));
		}
		close(s);
	}

	/* Free memory, MB. MemAvailable if the kernel has it; the 3.10 kernels
	 * of these cameras do not: then free + buffers + cache - shared (tmpfs),
	 * which is what could be had back. */
	if (read_file(MEMINFO_FILE, t, sizeof t) > 0) {
		long kb = meminfo(t, "MemAvailable:");
		if (kb < 0) {
			long fr = meminfo(t, "MemFree:"), bu = meminfo(t, "Buffers:");
			long ca = meminfo(t, "Cached:"), sh = meminfo(t, "Shmem:");
			if (fr >= 0) kb = fr + (bu > 0 ? bu : 0) + (ca > 0 ? ca : 0) - (sh > 0 ? sh : 0);
		}
		if (kb >= 0) {
			if (b->n > 1) bput(b, ",", 1);
			bprintf(b, "\"memory\":%.1f", kb / 1024.0);
		}
	}

	/* Last boot, once the clock has been set. */
	if (!boot_epoch && time(NULL) > 1700000000 && read_file("/proc/uptime", t, sizeof t) > 0)
		boot_epoch = time(NULL) - (time_t)atol(t);
	if (boot_epoch) {
		struct tm tm;
		char iso[32];
		gmtime_r(&boot_epoch, &tm);
		strftime(iso, sizeof iso, "%Y-%m-%dT%H:%M:00+00:00", &tm);
		if (b->n > 1) bput(b, ",", 1);
		bprintf(b, "\"last_boot\":\"%s\"", iso);
	}

	/* Video: frames per second of each stream, while someone watches it. */
	int standby = access(RUN_DIR "/standby", F_OK) == 0;
	char m[4096];
	if (!standby && prudynt_metrics(m, sizeof m) > 0) {
		int f0 = metric(m, "prudynt_stream_fps", 0), f1 = metric(m, "prudynt_stream_fps", 1);
		int a0 = metric(m, "burbumara_stream_active", 0), a1 = metric(m, "burbumara_stream_active", 1);
		if (b->n > 1) bput(b, ",", 1);
		bprintf(b, "\"fps_main\":%d,\"fps_detect\":%d", a0 == 0 ? 0 : (f0 < 0 ? 0 : f0),
			a1 == 0 ? 0 : (f1 < 0 ? 0 : f1));
		/* Microphone level, dBFS (prudynt's BurbuMara metric). */
		const char *p = strstr(m, "burbumara_mic_level_dbfs ");
		if (p) {
			double db = atof(p + 25);
			if (db < -99) db = -99;
			bprintf(b, ",\"sound_level\":%.0f", db);
		}
	}

	/* Video restarts by the watchdog since boot (one line each). */
	int restarts = 0;
	if (read_file(RUN_DIR "/restarts", t, sizeof t) > 0)
		for (char *p = t; *p; p++) restarts += *p == '\n';
	if (b->n > 1) bput(b, ",", 1);
	bprintf(b, "\"video_restarts\":%d", restarts);

	/* Mode right now. */
	const char *mode;
	if (standby) mode = nm("Standby", "Reposo");
	else if (read_file(MODE_FILE, t, sizeof t) > 0 && !strncmp(t, "night", 5)) mode = nm("Night", "Noche");
	else mode = nm("Day", "Día");
	bprintf(b, ",\"mode\":\"%s\"", mode);

	/* The microSD card: the kernel's block device, there while a card is in
	 * (any camera; the slot's own detect pin is the driver's business). */
	struct stat sd;
	bprintf(b, ",\"sd_card\":\"%s\"", stat(SD_BLOCK, &sd) == 0 ? "ON" : "OFF");

	bput(b, "}", 1);
}

/* ------------------------------------------------------------------ */
/* Firmware updates                                                    */

static char latest[32];
static int updating;

static void check_latest(void)
{
	char out[8192], tv[8] = "";
	/* The channel the user chose in Home Assistant: test versions too, or
	 * only the stable ones (GitHub's "latest"). */
	kv_get(conf_state, "TEST_VERSIONS", tv, sizeof tv);
	char *argv[] = { "/usr/bin/curl", "-fsSL", "--max-time", "20",
		"-H", "Accept: application/vnd.github+json",
		!strcmp(tv, "on") ? LATEST_TEST_URL : LATEST_URL, NULL };
	if (run(argv, out, sizeof out) != 0) {
		lg(LOG_INFO, "update check: no answer from GitHub");
		return;
	}
	char *p = strstr(out, "\"tag_name\"");
	if (!p || !(p = strchr(p + 10, '"'))) return;
	p++;
	if (*p == 'v') p++;
	size_t n = strcspn(p, "\"");
	if (n == 0 || n >= sizeof latest) return;
	memcpy(latest, p, n);
	latest[n] = 0;
	clean(latest);
}

/* The updater leaves its last result in OTA_LAST, one line:
 *   <UTC time> ok <version> installed
 *   <UTC time> error <burburito code> <detail>
 * Home Assistant shows it as the update's summary, in the camera's language,
 * with the code to look up (burburito.json of this repository). */
static const struct { const char *code, *en, *es; } OTA_ERR[] = {
	{ "042-001-141-001", "could not reach the update server; nothing was written",
	                     "no llegó al servidor de versiones; no se ha escrito nada" },
	{ "042-001-141-062", "there is no update for this camera model yet",
	                     "todavía no hay versión para este modelo de cámara" },
	{ "042-001-141-041", "the update was NOT signed by BurbuMara and was refused",
	                     "la versión NO estaba firmada por BurbuMara y se ha rechazado" },
	{ "042-001-141-144", "the published update is malformed; nothing was written",
	                     "la versión publicada está mal hecha; no se ha escrito nada" },
	{ "042-001-141-102", "the update is for another camera model; nothing was written",
	                     "la versión es de otro modelo de cámara; no se ha escrito nada" },
	{ "042-001-141-066", "the update does not fit this camera; nothing was written",
	                     "la versión no cabe en esta cámara; no se ha escrito nada" },
	{ "042-001-141-084", "not enough free memory; nothing was written",
	                     "no había memoria libre suficiente; no se ha escrito nada" },
	{ "042-001-141-065", "the download arrived damaged; nothing was written",
	                     "la descarga llegó estropeada; no se ha escrito nada" },
	{ "042-001-141-140", "the published version is older than this one; nothing was written",
	                     "la versión publicada es más antigua que esta; no se ha escrito nada" },
	{ "042-001-141-142", "internal updater error; nothing was written",
	                     "fallo interno del actualizador; no se ha escrito nada" },
	{ "042-001-141-500", "the camera's memory did not keep the new version: recover it with the SD card",
	                     "la memoria de la cámara no guardó la versión nueva: recupérala con la tarjeta SD" },
};

static void ota_summary(char *out, size_t size)
{
	char t[256], when[24] = "", what[8] = "", arg[24] = "";
	out[0] = 0;
	if (read_file(OTA_LAST, t, sizeof t) <= 0) return;
	if (sscanf(t, "%23s %7s %23s", when, what, arg) < 2) return;
	when[10] = 0;                                   /* the day is enough */
	clean(when); clean(arg);
	if (!strcmp(what, "ok")) {
		snprintf(out, size, C.es ? "Última actualización: %s, el %s." : "Last update: %s, on %s.",
			arg, when);
		return;
	}
	const char *msg = C.es ? "fallo sin catalogar" : "uncatalogued failure", *code = "042-001-141-000";
	for (size_t i = 0; i < sizeof OTA_ERR / sizeof OTA_ERR[0]; i++)
		if (!strcmp(arg, OTA_ERR[i].code)) { msg = C.es ? OTA_ERR[i].es : OTA_ERR[i].en; code = arg; break; }
	snprintf(out, size, C.es ? "⚠️ La actualización del %s falló: %s. Código burburito: %s"
	                         : "⚠️ The update on %s failed: %s. Burburito code: %s",
		when, msg, code);
}

static void update_json(buf_t *b)
{
	char sum[256];
	ota_summary(sum, sizeof sum);
	bprintf(b, "{\"installed_version\":\"%s\",\"latest_version\":\"%s\",\"in_progress\":%s,"
		"\"release_summary\":\"%s\","
		"\"release_url\":\"https://github.com/" BURBUMARA_REPO "/releases/tag/v%s\"}",
		C.version, latest[0] ? latest : C.version, updating ? "true" : "false", sum,
		latest[0] ? latest : C.version);
}

static void start_update(void)
{
	if (updating) return;
	if (access(OTA_TOOL, X_OK) != 0) {
		lg(LOG_ERR, "E-ota 042-001-141-103: this firmware has no updater");
		return;
	}
	pid_t pid = fork();
	if (pid == 0) {
		setsid();
		int nul = open("/dev/null", O_RDWR);
		if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); }
		/* The version Home Assistant shows is the one installed: its own
		 * release, never whatever GitHub calls "latest" at that moment. */
		char url[160];
		snprintf(url, sizeof url, "%s%s", RELEASE_BASE, latest);
		if (latest[0]) execl(OTA_TOOL, OTA_TOOL, "install", url, (char *)NULL);
		else execl(OTA_TOOL, OTA_TOOL, "install", (char *)NULL);
		_exit(127);
	}
	if (pid > 0) { updating = 1; lg(LOG_NOTICE, "firmware update started"); }
}

/* ------------------------------------------------------------------ */
/* MQTT 3.1.1, QoS 0                                                   */

static int sock = -1;
static time_t last_tx, last_rx;
static unsigned char rx[16384];
static size_t rxn;

static int send_all(const void *p, size_t n)
{
	const char *c = p;
	while (n) {
		ssize_t w = send(sock, c, n, MSG_NOSIGNAL);
		if (w < 0 && errno == EINTR) continue;
		if (w <= 0) return -1;
		c += w; n -= (size_t)w;
	}
	last_tx = mono();
	return 0;
}

static void put16(buf_t *b, unsigned v) { char x[2] = { (char)(v >> 8), (char)v }; bput(b, x, 2); }
static void putstr(buf_t *b, const char *s) { put16(b, (unsigned)strlen(s)); bput(b, s, strlen(s)); }

static int send_packet(unsigned char type, const buf_t *body)
{
	unsigned char h[5];
	size_t len = body->n, i = 0;
	h[i++] = type;
	do {
		unsigned char d = len % 128;
		len /= 128;
		if (len) d |= 0x80;
		h[i++] = d;
	} while (len && i < 5);
	if (send_all(h, i) < 0) return -1;
	return body->n ? send_all(body->s, body->n) : 0;
}

static int publish(const char *topic, const char *payload, int retain)
{
	buf_t b = {0};
	putstr(&b, topic);
	bput(&b, payload, strlen(payload));
	int r = send_packet(0x30 | (retain ? 1 : 0), &b);
	free(b.s);
	return r;
}

static void mqtt_close(void)
{
	if (sock >= 0) close(sock);
	sock = -1;
	rxn = 0;
}

static int mqtt_connect(void)
{
	struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM }, *ai, *a;
	if (getaddrinfo(C.host, C.port, &hints, &ai) != 0) {
		lg(LOG_WARNING, "E-mqtt: cannot find %s", C.host);
		return -1;
	}
	for (a = ai; a; a = a->ai_next) {
		sock = socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC, a->ai_protocol);
		if (sock < 0) continue;
		struct timeval tv = { 10, 0 };
		setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
		setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
		if (connect(sock, a->ai_addr, a->ai_addrlen) == 0) break;
		close(sock);
		sock = -1;
	}
	freeaddrinfo(ai);
	if (sock < 0) { lg(LOG_WARNING, "E-mqtt: cannot connect to %s:%s", C.host, C.port); return -1; }
	int one = 1;
	setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);

	char will[96];
	snprintf(will, sizeof will, "%s/availability", C.base);
	unsigned char flags = 0x02 | 0x04 | 0x20;           /* clean, will, will retain */
	if (C.user[0]) flags |= 0x80;
	if (C.user[0] && C.pass[0]) flags |= 0x40;
	buf_t b = {0};
	putstr(&b, "MQTT");
	bput(&b, "\x04", 1);
	bput(&b, (char *)&flags, 1);
	put16(&b, KEEPALIVE);
	putstr(&b, C.id);
	putstr(&b, will);
	putstr(&b, "offline");
	if (flags & 0x80) putstr(&b, C.user);
	if (flags & 0x40) putstr(&b, C.pass);
	int r = send_packet(0x10, &b);
	free(b.s);
	unsigned char ack[4] = {0};
	if (r < 0 || recv(sock, ack, 4, MSG_WAITALL) != 4 || ack[0] != 0x20 || ack[3] != 0) {
		lg(LOG_WARNING, "E-mqtt: the broker refused the connection%s",
		   (r == 0 && (ack[3] == 4 || ack[3] == 5)) ? " (user or password)" : "");
		mqtt_close();
		return -1;
	}

	b = (buf_t){0};
	put16(&b, 1);
	char t[96];
	snprintf(t, sizeof t, "%s/set/+", C.base); putstr(&b, t); bput(&b, "\0", 1);
	snprintf(t, sizeof t, "%s/cmd/+", C.base); putstr(&b, t); bput(&b, "\0", 1);
	putstr(&b, "homeassistant/status"); bput(&b, "\0", 1);
	r = send_packet(0x82, &b);
	free(b.s);
	if (r < 0) { mqtt_close(); return -1; }

	struct timeval tv = { 0, 0 };
	setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	last_rx = mono();
	lg(LOG_NOTICE, "connected to MQTT %s:%s", C.host, C.port);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Home Assistant                                                      */

static void publish_discovery(void)
{
	buf_t b = {0};
	const char *B = C.base;
	bprintf(&b, "{\"dev\":{\"ids\":[\"%s\"],\"name\":\"%s\",\"mf\":\"BurbuMara\",\"mdl\":\"%s\","
		"\"sw\":\"%s\",\"cns\":[[\"mac\",\"%s\"]]},", C.id, C.name, C.model, C.version, C.mac);
	bprintf(&b, "\"o\":{\"name\":\"BurbuMara\",\"sw\":\"%s\",\"url\":\"https://github.com/"
		BURBUMARA_REPO "\"},\"avty_t\":\"%s/availability\",\"cmps\":{", C.version, B);

	for (size_t i = 0; i < NENTS; i++) {
		const ent_t *e = &ENTS[i];
		static const char *plat[] = { "switch", "select", "number", "text" };
		char v[64];
		if (e->optional && !kv_get(conf_state, e->key, v, sizeof v)) continue;
		bprintf(&b, "%s\"%s\":{\"p\":\"%s\",\"name\":\"%s\",\"uniq_id\":\"%s_%s\",\"ic\":\"%s\","
			"\"cmd_t\":\"%s/set/%s\"",
			i ? "," : "", e->obj, plat[e->kind], nm(e->en, e->es), C.id, e->obj, e->icon, B, e->obj);
		if (e->kind != TEXT)
			bprintf(&b, ",\"stat_t\":\"%s/state\",\"val_tpl\":\"{{value_json.%s}}\"", B, e->obj);
		if (e->kind == TEXT) {
			bprintf(&b, ",\"mode\":\"password\",\"min\":%d,\"max\":%d", e->min, e->max);
		} else if (e->kind == SELECT) {
			bprintf(&b, ",\"options\":[");
			for (int k = 0; k < 4 && e->values[k]; k++)
				bprintf(&b, "%s\"%s\"", k ? "," : "", lab(e, k));
			bput(&b, "]", 1);
		} else if (e->kind == NUMBER) {
			bprintf(&b, ",\"min\":%d,\"max\":%d,\"step\":1,\"mode\":\"slider\"", e->min, e->max);
		}
		if (strcmp(e->obj, "camera")) bprintf(&b, ",\"ent_cat\":\"config\"");
		bput(&b, "}", 1);
	}

	bprintf(&b, ",\"restart\":{\"p\":\"button\",\"name\":\"%s\",\"uniq_id\":\"%s_restart\","
		"\"dev_cla\":\"restart\",\"ent_cat\":\"config\",\"cmd_t\":\"%s/cmd/restart\"}",
		nm("Restart", "Reiniciar"), C.id, B);
	bprintf(&b, ",\"check_update\":{\"p\":\"button\",\"name\":\"%s\",\"uniq_id\":\"%s_check_update\","
		"\"ic\":\"mdi:cloud-refresh\",\"ent_cat\":\"config\",\"cmd_t\":\"%s/cmd/check\"}",
		nm("Check for updates", "Buscar actualizaciones"), C.id, B);

	static const struct { const char *obj, *en, *es, *extra; } S[] = {
		{ "wifi", "WiFi signal", "Señal WiFi",
		  "\"unit_of_meas\":\"dBm\",\"dev_cla\":\"signal_strength\",\"stat_cla\":\"measurement\"" },
		{ "ip", "IP address", "Dirección IP", "\"ic\":\"mdi:ip-network\"" },
		{ "memory", "Free memory", "Memoria libre",
		  "\"unit_of_meas\":\"MB\",\"dev_cla\":\"data_size\",\"stat_cla\":\"measurement\",\"ic\":\"mdi:memory\"" },
		{ "last_boot", "Last boot", "Último arranque", "\"dev_cla\":\"timestamp\"" },
		{ "fps_main", "Main stream frame rate", "Fotogramas de la principal",
		  "\"unit_of_meas\":\"fps\",\"stat_cla\":\"measurement\",\"ic\":\"mdi:video\"" },
		{ "fps_detect", "Detection stream frame rate", "Fotogramas de la detección",
		  "\"unit_of_meas\":\"fps\",\"stat_cla\":\"measurement\",\"ic\":\"mdi:video-outline\"" },
		{ "video_restarts", "Video restarts", "Reinicios del vídeo",
		  "\"stat_cla\":\"total_increasing\",\"ic\":\"mdi:restart-alert\"" },
		{ "mode", "Mode", "Modo", "\"ic\":\"mdi:weather-night\"" },
		{ "sound_level", "Sound level", "Nivel de sonido",
		  "\"unit_of_meas\":\"dBFS\",\"stat_cla\":\"measurement\",\"ic\":\"mdi:waveform\"" },
	};
	for (size_t i = 0; i < sizeof S / sizeof S[0]; i++)
		bprintf(&b, ",\"%s\":{\"p\":\"sensor\",\"name\":\"%s\",\"uniq_id\":\"%s_%s\","
			"\"stat_t\":\"%s/sensors\",\"val_tpl\":\"{{value_json.%s|default(None)}}\",%s%s}",
			S[i].obj, nm(S[i].en, S[i].es), C.id, S[i].obj, B, S[i].obj, S[i].extra,
			strcmp(S[i].obj, "mode") && strcmp(S[i].obj, "sound_level") ? ",\"ent_cat\":\"diagnostic\"" : "");

	/* The speaker: play a sound or a voice message (a URL Home Assistant
	 * serves, e.g. its text-to-speech), a chime, stop; and whether it is
	 * playing right now (also for Frigate, to leave that audio alone). */
	bprintf(&b, ",\"play\":{\"p\":\"text\",\"name\":\"%s\",\"uniq_id\":\"%s_play\","
		"\"ic\":\"mdi:play-box-outline\",\"cmd_t\":\"%s/cmd/play\",\"min\":0,\"max\":%d}",
		nm("Play (URL)", "Reproducir (URL)"), C.id, B, PLAY_URL_MAX);
	bprintf(&b, ",\"chime\":{\"p\":\"button\",\"name\":\"%s\",\"uniq_id\":\"%s_chime\","
		"\"ic\":\"mdi:bell-ring\",\"cmd_t\":\"%s/cmd/chime\"}", nm("Chime", "Timbre"), C.id, B);
	bprintf(&b, ",\"stop_sound\":{\"p\":\"button\",\"name\":\"%s\",\"uniq_id\":\"%s_stop_sound\","
		"\"ic\":\"mdi:stop\",\"cmd_t\":\"%s/cmd/stop\"}", nm("Stop sound", "Parar sonido"), C.id, B);
	bprintf(&b, ",\"talk\":{\"p\":\"binary_sensor\",\"name\":\"%s\",\"uniq_id\":\"%s_talk\","
		"\"ic\":\"mdi:account-voice\",\"stat_t\":\"%s/talk\"}", nm("Speaking", "Hablando"), C.id, B);
	bprintf(&b, ",\"sd_card\":{\"p\":\"binary_sensor\",\"name\":\"%s\",\"uniq_id\":\"%s_sd_card\","
		"\"ic\":\"mdi:micro-sd\",\"stat_t\":\"%s/sensors\",\"val_tpl\":\"{{value_json.sd_card}}\","
		"\"ent_cat\":\"diagnostic\"}", nm("microSD card", "Tarjeta microSD"), C.id, B);

	bprintf(&b, ",\"firmware\":{\"p\":\"update\",\"name\":\"Firmware\",\"uniq_id\":\"%s_firmware\","
		"\"dev_cla\":\"firmware\",\"stat_t\":\"%s/update\",\"cmd_t\":\"%s/cmd/update\","
		"\"pl_inst\":\"install\",\"ent_cat\":\"config\"}}}", C.id, B, B);

	char topic[96];
	snprintf(topic, sizeof topic, "homeassistant/device/%s/config", C.id);
	publish(topic, b.s, 1);
	free(b.s);
}

static buf_t last_state, last_sensors;

static void publish_part(const char *sub, void (*make)(buf_t *), buf_t *last, int force)
{
	buf_t b = {0};
	make(&b);
	if (force || !last->s || strcmp(last->s, b.s)) {
		char topic[96];
		snprintf(topic, sizeof topic, "%s/%s", C.base, sub);
		if (publish(topic, b.s, 1) == 0) { bclear(last); bput(last, b.s, b.n); }
	}
	free(b.s);
}

static void publish_update(void)
{
	buf_t b = {0};
	char topic[96];
	update_json(&b);
	snprintf(topic, sizeof topic, "%s/update", C.base);
	publish(topic, b.s, 1);
	free(b.s);
}

static void publish_talk(int force);

static void publish_all(void)
{
	char topic[96];
	snprintf(topic, sizeof topic, "%s/availability", C.base);
	publish_discovery();
	publish(topic, "online", 1);
	publish_part("state", state_json, &last_state, 1);
	publish_part("sensors", sensors_json, &last_sensors, 1);
	publish_update();
	publish_talk(1);
}

/* One line to prudynt's player. Non-blocking: no prudynt (standby, a
 * restart) means no reader, and the agent must not wait for one. */
static int to_player(const char *fifo, const char *line)
{
	int fd = open(fifo, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) { lg(LOG_WARNING, "speaker: the video process is not listening"); return -1; }
	size_t n = strlen(line);
	int ok = write(fd, line, n) == (ssize_t)n;
	close(fd);
	return ok ? 0 : -1;
}

/* What Home Assistant may ask the speaker to play: an http(s) URL, one word
 * (the player reads "PLAY url=..." up to the next space or line end, so a
 * space or a control character would let a payload add its own commands). */
static int play_url_ok(const char *u)
{
	if (strncmp(u, "http://", 7) && strncmp(u, "https://", 8)) return 0;
	for (const unsigned char *p = (const unsigned char *)u; *p; p++)
		if (*p <= ' ' || *p == 0x7f) return 0;
	return strlen(u) <= PLAY_URL_MAX;
}

static void on_play(const char *what, const char *payload)
{
	char line[PLAY_URL_MAX + 32];
	if (access(RUN_DIR "/standby", F_OK) == 0) {
		lg(LOG_INFO, "speaker: %s ignored, the camera is off", what);
		return;
	}
	if (!strcmp(what, "play")) {
		if (!play_url_ok(payload)) { lg(LOG_WARNING, "speaker: not an http(s) URL, ignored"); return; }
		snprintf(line, sizeof line, "PLAY url=%s\n", payload);
		to_player(PLAY_FIFO, line);
		lg(LOG_NOTICE, "speaker: playing a sound from Home Assistant");
	} else if (!strcmp(what, "chime") && !strcmp(payload, "PRESS")) {
		to_player(PLAY_FIFO, "PLAY path=" CHIME_FILE "\n");
	} else if (!strcmp(what, "stop") && !strcmp(payload, "PRESS")) {
		to_player(PLAY_CTRL, "STOP\n");
	}
}

/* Speaking: prudynt says when its speaker played something audible in the
 * last moment. Published on change, retained (Frigate reads it too). */
static void publish_talk(int force)
{
	static int last = -1;
	char m[4096];
	int on = 0;
	if (access(RUN_DIR "/standby", F_OK) != 0 && prudynt_metrics(m, sizeof m) > 0) {
		const char *p = strstr(m, "burbumara_speaker_active ");
		on = p && atoi(p + 25) == 1;
	}
	if (force || on != last) {
		char t[96];
		snprintf(t, sizeof t, "%s/talk", C.base);
		if (publish(t, on ? "ON" : "OFF", 1) == 0) last = on;
	}
}

/* A command from Home Assistant: entity + payload -> burbumara-conf set. */
static void on_set(const char *obj, const char *payload)
{
	const ent_t *e = NULL;
	for (size_t i = 0; i < NENTS; i++)
		if (!strcmp(ENTS[i].obj, obj)) e = &ENTS[i];
	if (!e) return;

	if (e->kind == TEXT) {
		size_t l = strlen(payload);
		if ((int)l < e->min || (int)l > e->max) {
			lg(LOG_WARNING, "E-ajuste: %s refused (length)", e->key);
			return;
		}
		char key[16];
		scopy(key, sizeof key, e->key);
		char *argv[] = { CONF_TOOL, "set", key, "-", NULL };
		/* The value goes by stdin and is never logged. */
		if (run_in(argv, payload, NULL, 0) != 0) lg(LOG_WARNING, "E-ajuste: %s was not applied", key);
		return;
	}

	char val[16];
	if (e->kind == SWITCH) {
		int on;
		if (!strcmp(payload, "ON")) on = 1;
		else if (!strcmp(payload, "OFF")) on = 0;
		else return;
		if (e->invert) on = !on;
		strcpy(val, on ? "on" : "off");
	} else if (e->kind == SELECT) {
		int k, found = -1;
		for (k = 0; k < 4 && e->values[k]; k++)
			if (!strcmp(payload, lab(e, k))) found = k;
		if (found < 0) return;
		scopy(val, sizeof val, e->values[found]);
	} else {
		char *end;
		long n = strtol(payload, &end, 10);
		if (end == payload || (*end && *end != '.') || n < e->min || n > e->max) return;
		snprintf(val, sizeof val, "%ld", n);
	}

	char key[16];
	scopy(key, sizeof key, e->key);
	char *argv[] = { CONF_TOOL, "set", key, val, NULL };
	if (run(argv, NULL, 0) != 0) lg(LOG_WARNING, "E-ajuste: %s=%s was not applied", key, val);
	refresh_conf_state();
	publish_part("state", state_json, &last_state, 1);
	publish_part("sensors", sensors_json, &last_sensors, 0);
	/* Another update channel: what Home Assistant offers changes now. */
	if (!strcmp(e->key, "TEST_VERSIONS")) {
		latest[0] = 0;
		check_latest();
		publish_update();
	}
}

static void on_publish(const unsigned char *p, size_t len)
{
	if (len < 2) return;
	size_t tl = ((size_t)p[0] << 8) | p[1];
	if (tl + 2 > len || tl >= 128) return;
	char topic[128], payload[PLAY_URL_MAX + 1];
	memcpy(topic, p + 2, tl);
	topic[tl] = 0;
	size_t pl = len - 2 - tl;
	if (pl >= sizeof payload) return;
	memcpy(payload, p + 2 + tl, pl);
	payload[pl] = 0;

	size_t bl = strlen(C.base);
	if (!strcmp(topic, "homeassistant/status")) {
		if (!strcmp(payload, "online")) publish_all();
	} else if (updating && !strncmp(topic, C.base, bl) &&
		(!strncmp(topic + bl, "/set/", 5) || !strcmp(topic + bl, "/cmd/restart"))) {
		/* A restart, or a setting that restarts the video, in the middle of
		 * writing the flash could leave the camera without firmware. */
		lg(LOG_WARNING, "%s ignored: a firmware update is running", topic + bl + 1);
	} else if (!strncmp(topic, C.base, bl) && !strncmp(topic + bl, "/set/", 5)) {
		on_set(topic + bl + 5, payload);
	} else if (!strncmp(topic, C.base, bl) && !strcmp(topic + bl, "/cmd/restart")) {
		if (!strcmp(payload, "PRESS")) {
			lg(LOG_NOTICE, "restart asked from Home Assistant");
			char t[96];
			snprintf(t, sizeof t, "%s/availability", C.base);
			publish(t, "offline", 1);
			sync();
			char *argv[] = { REBOOT_CMD, NULL };
			run(argv, NULL, 0);
		}
	} else if (!strncmp(topic, C.base, bl) && !strcmp(topic + bl, "/cmd/update")) {
		if (!strcmp(payload, "install")) { start_update(); publish_update(); }
	} else if (!strncmp(topic, C.base, bl) && !strcmp(topic + bl, "/cmd/check")) {
		/* At most once a minute: GitHub allows 60 unauthenticated asks an hour. */
		static time_t last_check;
		time_t now = mono();
		if (!strcmp(payload, "PRESS") && (!last_check || now - last_check >= 60)) {
			last_check = now;
			lg(LOG_NOTICE, "update check asked from Home Assistant");
			check_latest();
			publish_update();
		}
	} else if (!strncmp(topic, C.base, bl) && (!strcmp(topic + bl, "/cmd/play") ||
		!strcmp(topic + bl, "/cmd/chime") || !strcmp(topic + bl, "/cmd/stop"))) {
		on_play(topic + bl + 5, payload);
	}
}

/* Read what the broker sent; handle every complete packet. */
static int mqtt_read(void)
{
	ssize_t r = recv(sock, rx + rxn, sizeof rx - rxn, MSG_DONTWAIT);
	if (r == 0) return -1;
	if (r < 0) return (errno == EAGAIN || errno == EINTR) ? 0 : -1;
	rxn += (size_t)r;
	last_rx = mono();
	for (;;) {
		size_t len = 0, i = 1, mul = 1;
		if (rxn < 2) break;
		do {
			if (i >= rxn) return 0;
			len += (rx[i] & 127) * mul;
			mul *= 128;
		} while ((rx[i++] & 128) && i < 5);
		if (len > sizeof rx - 5) return -1;    /* larger than we ever take */
		if (i + len > rxn) break;
		if ((rx[0] & 0xF0) == 0x30) on_publish(rx + i, len);
		memmove(rx, rx + i + len, rxn - i - len);
		rxn -= i + len;
	}
	if (rxn == sizeof rx) return -1;
	return 0;
}

/* ------------------------------------------------------------------ */

static volatile sig_atomic_t stop;
static void on_term(int s) { (void)s; stop = 1; }

int main(int argc, char **argv)
{
	/* burbumara-agente --wifi: the WiFi signal it would send, and out. */
	if (argc > 1 && !strcmp(argv[1], "--wifi")) {
		int dbm;
		if (!wifi_dbm(&dbm)) { puts("unknown"); return 1; }
		printf("%d dBm\n", dbm);
		return 0;
	}
	openlog("burbumara-agente", LOG_PID, LOG_DAEMON);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGTERM, on_term);
	signal(SIGINT, on_term);

	load_identity();
	if (!C.host[0]) {
		lg(LOG_NOTICE, "no MQTT_HOST in " CONF_FILE ": Home Assistant link off");
		return 0;
	}
	refresh_conf_state();

	int wait_s = 5;
	time_t next_sensors = 0, next_update = mono() + FIRST_CHECK, next_try = 0, next_talk = 0;
	while (!stop) {
		time_t now = mono();
		if (sock < 0) {
			if (now < next_try) { sleep(1); continue; }
			if (mqtt_connect() < 0) {
				next_try = now + wait_s;
				if (wait_s < 60) wait_s *= 2;
				continue;
			}
			wait_s = 5;
			publish_all();
			next_sensors = now + SENSOR_EVERY;
		}

		struct pollfd pfd = { .fd = sock, .events = POLLIN };
		int pr = poll(&pfd, 1, 1000);
		if (pr > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR)) && mqtt_read() < 0) {
			lg(LOG_WARNING, "E-mqtt: connection lost");
			mqtt_close();
			continue;
		}

		/* A finished update process: reap it (a good update reboots first). */
		if (updating && waitpid(-1, NULL, WNOHANG) > 0) {
			updating = 0;
			publish_update();
		}

		now = mono();
		if (now >= next_sensors) {
			next_sensors = now + SENSOR_EVERY;
			publish_part("sensors", sensors_json, &last_sensors, 0);
		}
		if (now >= next_talk) {
			next_talk = now + TALK_EVERY;
			publish_talk(0);
		}
		if (now >= next_update) {
			next_update = now + UPDATE_EVERY;
			check_latest();
			publish_update();
		}
		if (now - last_tx >= KEEPALIVE / 2) {
			unsigned char ping[2] = { 0xC0, 0 };
			if (send_all(ping, 2) < 0) { mqtt_close(); continue; }
		}
		if (now - last_rx > KEEPALIVE + KEEPALIVE / 2) {
			lg(LOG_WARNING, "E-mqtt: the broker stopped answering");
			mqtt_close();
		}
	}
	if (sock >= 0) {
		char t[96];
		snprintf(t, sizeof t, "%s/availability", C.base);
		publish(t, "offline", 1);
		unsigned char disc[2] = { 0xE0, 0 };
		send_all(disc, 2);
	}
	mqtt_close();
	return 0;
}
