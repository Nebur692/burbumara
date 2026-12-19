/*
 * burbumara-agente: the camera in Home Assistant, through the ESPHome
 * native API.
 *
 * One small resident process. It speaks the protocol an ESPHome device
 * speaks (esphome/api.c, encrypted with Noise), announces itself by mDNS
 * (esphome/mdns.c), so Home Assistant adds it with its ESPHome integration,
 * and turns commands from Home Assistant into "burbumara-conf set KEY VALUE",
 * the one place that checks and applies settings. Firmware updates come
 * from the project's GitHub releases. Video for Frigate is not its
 * business: RTSP, from prudynt.
 *
 * Everything runs in one poll() loop; what may take seconds (a setting that
 * restarts the video, the update check) runs as a child process read in
 * that same loop, so the loop never waits.
 *
 * BurbuMara (c) Nebur692 - GPL-2.0
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <fcntl.h>
#include <math.h>
#include <net/if.h>
#include <netinet/in.h>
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

#include "esphome/api.h"
#include "esphome/mdns.h"
#include "esphome/pb.h"
#include "esphome/voz.h"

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
#ifndef MDNS_IF
#define MDNS_IF       WIFI_IF
#endif
#ifndef HOSTNAME_FILE
#define HOSTNAME_FILE "/etc/hostname"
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
#ifndef CURL_CMD
#define CURL_CMD      "/usr/bin/curl"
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
#ifndef PCM_TAP
#define PCM_TAP       "/run/prudynt/audio_mic.pcm"    /* prudynt: the microphone, 16 kHz (tap_path) */
#endif
#ifndef CHIME_FILE
#define CHIME_FILE    "/usr/share/burbumara/timbre.wav"
#endif
#ifndef DING_FILE
#define DING_FILE     "/usr/share/burbumara/ding.wav"    /* the wake sound, 150 ms */
#endif
#define SENSOR_EVERY  60            /* s: the diagnostics */
#define SOUND_EVERY   5             /* s: the sound level and the speaker */
/* Home Assistant's URLs for the speaker (its ffmpeg proxy, signed media
 * links) are long; prudynt takes a command line up to 4 KiB (0110). */
#define PLAY_URL_MAX  2048
#define UPDATE_EVERY  (6 * 3600)
/* The ESPHome version whose API the camera speaks (api.proto of it). */
#define ESPHOME_VERSION "2026.12.0"

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */

/* To the system log, and to Home Assistant when it follows the logs. */
static void lg(int prio, const char *fmt, ...)
{
	char line[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof line, fmt, ap);
	va_end(ap);
	syslog(prio, "%s", line);
	es_log(prio <= LOG_ERR ? ES_LOG_ERROR : prio == LOG_WARNING ? ES_LOG_WARN : prio <= LOG_INFO ? ES_LOG_INFO : ES_LOG_DEBUG, line);
}

static time_t mono(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec;
}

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

/* Only characters that are safe in a name Home Assistant shows and in a log line. */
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
	int es;                       /* entity names in Spanish */
	/* name: the ESPHome device name (the hostname: a-z, 0-9, '-');
	 * friendly: what Home Assistant shows; mac: AA:BB:..., hex: aabb... */
	char name[32], friendly[64], mac[18], hex[13], model[96], version[32];
	uint8_t key[NOISE_KEY];
	int has_key;
} C;

static void load_identity(void)
{
	char text[4096], v[128];

	if (read_file(CONF_FILE, text, sizeof text) < 0) text[0] = 0;
	C.es = kv_get(text, "LANGUAGE", v, sizeof v) && !strcmp(v, "es");
	/* The key Home Assistant gave: base64 of 32 bytes, or none yet. */
	C.has_key = kv_get(text, "API_KEY", v, sizeof v) &&
		es_base64_decode(v, C.key, sizeof C.key) == NOISE_KEY;
	noise_wipe(v, sizeof v);

	strcpy(C.mac, "00:00:00:00:00:00");
	if (read_file("/sys/class/net/" WIFI_IF "/address", v, sizeof v) > 0) {
		v[strcspn(v, "\n")] = 0;
		if (strlen(v) == 17) scopy(C.mac, sizeof C.mac, v);
	}
	for (int i = 0, o = 0; C.mac[i]; i++) {
		if (C.mac[i] == ':') continue;
		C.hex[o++] = (char)tolower((unsigned char)C.mac[i]);
		C.mac[i] = (char)toupper((unsigned char)C.mac[i]);
		C.hex[o] = 0;
	}

	/* The ESPHome name rules: lowercase letters, digits and '-', 31 at most. */
	if (read_file(HOSTNAME_FILE, v, sizeof v) <= 0) snprintf(v, sizeof v, "burbumara-%.6s", C.hex + 6);
	v[strcspn(v, "\n")] = 0;
	size_t o = 0;
	for (const char *p = v; *p && o < sizeof C.name - 1; p++) {
		char c = (char)tolower((unsigned char)*p);
		C.name[o++] = (isalnum((unsigned char)c) || c == '-') ? c : '-';
	}
	C.name[o] = 0;
	if (!o) snprintf(C.name, sizeof C.name, "burbumara-%.6s", C.hex + 6);

	/* "burbumara-ventana" is shown as "BurbuMara ventana": the entity ids
	 * Home Assistant makes from it stay those of the MQTT days
	 * (switch.burbumara_ventana_camara). */
	if (!kv_get(text, "FRIENDLY_NAME", C.friendly, sizeof C.friendly) || !C.friendly[0]) {
		if (!strncmp(C.name, "burbumara-", 10) && C.name[10])
			snprintf(C.friendly, sizeof C.friendly, "BurbuMara %.21s", C.name + 10);
		else
			scopy(C.friendly, sizeof C.friendly, C.name);
	}
	clean(C.friendly);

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
#define SEL_MAX 5                      /* options of a select, at most */

typedef struct {
	const char *obj, *en, *es, *key, *icon;
	enum kind kind;
	int invert;                    /* switch: shown ON when the setting is off */
	int optional;                  /* only if "state" prints it: a part not every camera has */
	const char *values[SEL_MAX];   /* select: what burbumara-conf takes   */
	const char *lab_en[SEL_MAX], *lab_es[SEL_MAX];
	int min, max;                  /* number; text: length */
	int step;                      /* number: 0 = 1 */
	const char *unit;              /* number */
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
	/* The voice assistant listens for Home Assistant's wake word: off
	 * until wanted (it streams the microphone to Home Assistant). */
	{ E("wake_word", "Listen for the wake word", "Escuchar la palabra de activación", "VOICE_WAKE",
	    "mdi:account-voice", SWITCH) },
	/* A ding when the wake word is heard: off until wanted (the lights may
	 * already tell when to speak). */
	{ E("wake_sound", "Wake sound", "Sonido de activación", "WAKE_SOUND", "mdi:bell-ring-outline", SWITCH) },
	/* Silence to Home Assistant for a moment after the wake word, so its
	 * tail or a breath does not start (and soon end) the request. */
	{ E("wake_pause", "Pause after the wake word", "Pausa tras la palabra de activación", "WAKE_PAUSE",
	    "mdi:timer-sand", NUMBER), .min = 0, .max = 2000, .step = 100, .unit = "ms" },
	/* Home Assistant's noise suppression (speex) on what the assistant
	 * hears, before the wake word and speech to text: for a camera in a
	 * noisy place (fans). Frigate's audio is not touched. */
	{ E("voice_ns", "Assistant noise reduction", "Reducción de ruido del asistente", "VOICE_NS",
	    "mdi:waveform", SELECT),
	  .values = { "0", "1", "2", "3", "4" }, .lab_en = { "Off", "Low", "Medium", "High", "Very high" },
	  .lab_es = { "Apagada", "Baja", "Media", "Alta", "Muy alta" } },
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

/* ------------------------------------------------------------------ */
/* Readings                                                            */

typedef struct {
	int wifi, has_wifi;
	char ip[INET_ADDRSTRLEN];
	double memory;
	int has_memory;
	char boot[32];
	int restarts, sd;
} slow_t;

typedef struct {
	int standby, has_video, fps0, fps1, has_sound;
	double sound;
	int speaking;
	const char *mode;
} fast_t;

static slow_t SL;
static fast_t FA;

/* What changes slowly, read once a minute. */
static void read_slow(void)
{
	char t[2048];
	slow_t s = {0};

	s.has_wifi = wifi_dbm(&s.wifi);

	int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd >= 0) {
		struct ifreq ifr;
		memset(&ifr, 0, sizeof ifr);
		scopy(ifr.ifr_name, sizeof ifr.ifr_name, WIFI_IF);
		if (ioctl(fd, SIOCGIFADDR, &ifr) == 0)
			inet_ntop(AF_INET, &((struct sockaddr_in *)&ifr.ifr_addr)->sin_addr, s.ip, sizeof s.ip);
		close(fd);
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
		if (kb >= 0) { s.memory = kb / 1024.0; s.has_memory = 1; }
	}

	/* Last boot, once the clock has been set. */
	if (!boot_epoch && time(NULL) > 1700000000 && read_file("/proc/uptime", t, sizeof t) > 0)
		boot_epoch = time(NULL) - (time_t)atol(t);
	if (boot_epoch) {
		struct tm tm;
		gmtime_r(&boot_epoch, &tm);
		strftime(s.boot, sizeof s.boot, "%Y-%m-%dT%H:%M:00+00:00", &tm);
	}

	/* Video restarts by the watchdog since boot (one line each). */
	if (read_file(RUN_DIR "/restarts", t, sizeof t) > 0)
		for (char *p = t; *p; p++) s.restarts += *p == '\n';

	/* The microSD card: the kernel's block device, there while a card is in. */
	struct stat st;
	s.sd = stat(SD_BLOCK, &st) == 0;
	SL = s;
}

/* What Home Assistant should see within seconds. */
static void read_fast(void)
{
	char t[64], m[4096];
	fast_t f = {0};
	f.standby = access(RUN_DIR "/standby", F_OK) == 0;
	if (!f.standby && prudynt_metrics(m, sizeof m) > 0) {
		/* Frames per second of each stream, while someone watches it. */
		int f0 = metric(m, "prudynt_stream_fps", 0), f1 = metric(m, "prudynt_stream_fps", 1);
		int a0 = metric(m, "burbumara_stream_active", 0), a1 = metric(m, "burbumara_stream_active", 1);
		f.has_video = 1;
		f.fps0 = a0 == 0 ? 0 : (f0 < 0 ? 0 : f0);
		f.fps1 = a1 == 0 ? 0 : (f1 < 0 ? 0 : f1);
		/* Microphone level, dBFS (prudynt's BurbuMara metric). */
		const char *p = strstr(m, "burbumara_mic_level_dbfs ");
		if (p) {
			f.sound = atof(p + 25);
			if (f.sound < -99) f.sound = -99;
			f.sound = round(f.sound);
			f.has_sound = 1;
		}
		/* Speaking: the speaker played something audible a moment ago. */
		p = strstr(m, "burbumara_speaker_active ");
		f.speaking = p && atoi(p + 25) == 1;
	}
	if (f.standby) f.mode = nm("Standby", "Reposo");
	else if (read_file(MODE_FILE, t, sizeof t) > 0 && !strncmp(t, "night", 5)) f.mode = nm("Night", "Noche");
	else f.mode = nm("Day", "Día");
	FA = f;
}

/* ------------------------------------------------------------------ */
/* Child processes                                                     */

/* A queue of programs run one after the other, read in the main loop: a
 * setting may restart the video (seconds), the update check waits for
 * GitHub. The program's stdin gets "in" (a key, a password: never on a
 * command line), and its output and exit code go to "done". */
#define JOB_ARGS 8
#define JOB_OUT  8192
typedef void (*job_done_t)(int code, const char *out, const char *arg);
typedef struct {
	char arg[JOB_ARGS][256];
	int argc;
	char in[96];
	int has_in;
	job_done_t done;
} job_t;

static job_t jobs[8];
static int njobs;
static pid_t job_pid;
static int job_fd = -1;
static char job_out[JOB_OUT];
static size_t job_n;

static int job_add(job_done_t done, const char *in, ...)
{
	if (njobs == (int)(sizeof jobs / sizeof jobs[0])) {
		lg(LOG_WARNING, "E-agente: too many commands waiting; one dropped");
		return -1;
	}
	job_t *j = &jobs[njobs];
	memset(j, 0, sizeof *j);
	va_list ap;
	va_start(ap, in);
	for (const char *a; j->argc < JOB_ARGS && (a = va_arg(ap, const char *));)
		scopy(j->arg[j->argc++], sizeof j->arg[0], a);
	va_end(ap);
	if (in) { scopy(j->in, sizeof j->in, in); j->has_in = 1; }
	j->done = done;
	njobs++;
	return 0;
}

static void job_next(void)
{
	if (job_pid || !njobs) return;
	job_t *j = &jobs[0];
	int pfd[2], ifd[2] = { -1, -1 };
	if (pipe2(pfd, O_CLOEXEC) < 0) return;
	if (j->has_in && pipe2(ifd, O_CLOEXEC) < 0) { close(pfd[0]); close(pfd[1]); return; }
	pid_t pid = fork();
	if (pid == 0) {
		/* Every other descriptor of ours closes on exec: a daemon the
		 * program starts (prudynt when the camera wakes) must not keep
		 * our pipe or a client's socket. */
		char *argv[JOB_ARGS + 1];
		for (int i = 0; i < j->argc; i++) argv[i] = j->arg[i];
		argv[j->argc] = NULL;
		dup2(pfd[1], 1);
		int nul = open("/dev/null", O_RDWR | O_CLOEXEC);
		if (nul >= 0) { dup2(j->has_in ? ifd[0] : nul, 0); dup2(nul, 2); }
		execv(argv[0], argv);
		_exit(127);
	}
	close(pfd[1]);
	if (j->has_in) {
		close(ifd[0]);
		if (pid > 0) {
			/* A short line: it fits the pipe, so it never blocks. */
			size_t l = strlen(j->in);
			if (write(ifd[1], j->in, l) != (ssize_t)l || write(ifd[1], "\n", 1) != 1) {}
		}
		close(ifd[1]);
		noise_wipe(j->in, sizeof j->in);
	}
	if (pid < 0) {
		close(pfd[0]);
		memmove(jobs, jobs + 1, (size_t)--njobs * sizeof jobs[0]);
		return;
	}
	fcntl(pfd[0], F_SETFL, O_NONBLOCK);
	job_pid = pid;
	job_fd = pfd[0];
	job_n = 0;
	job_out[0] = 0;
}

static void job_read(void)
{
	for (;;) {
		char t[512];
		ssize_t r = read(job_fd, t, sizeof t);
		if (r < 0 && errno == EINTR) continue;
		if (r <= 0) return;
		size_t c = (size_t)r;
		if (c > sizeof job_out - 1 - job_n) c = sizeof job_out - 1 - job_n;
		memcpy(job_out + job_n, t, c);
		job_n += c;
		job_out[job_n] = 0;
	}
}

/* The program ended: what is in the pipe is read (a daemon it started may
 * still hold the pipe, and must not hold us), then its callback. */
static void job_check(void)
{
	int st;
	if (!job_pid || waitpid(job_pid, &st, WNOHANG) != job_pid) return;
	job_read();
	close(job_fd);
	job_fd = -1;
	job_pid = 0;
	job_t j = jobs[0];
	memmove(jobs, jobs + 1, (size_t)--njobs * sizeof jobs[0]);
	if (j.done) j.done(WIFEXITED(st) ? WEXITSTATUS(st) : -1, job_out, j.argc > 2 ? j.arg[2] : "");
	job_next();
}

/* ------------------------------------------------------------------ */
/* Firmware updates                                                    */

static char latest[32];
static pid_t update_pid;

static void push_states(void);

static void on_latest(int code, const char *out, const char *arg)
{
	(void)arg;
	if (code != 0) {
		lg(LOG_INFO, "update check: no answer from GitHub");
		return;
	}
	const char *p = strstr(out, "\"tag_name\"");
	if (!p || !(p = strchr(p + 10, '"'))) return;
	p++;
	if (*p == 'v') p++;
	size_t n = strcspn(p, "\"");
	if (n == 0 || n >= sizeof latest) return;
	memcpy(latest, p, n);
	latest[n] = 0;
	clean(latest);
	push_states();
}

static void check_latest(void)
{
	char tv[8] = "";
	/* The channel the user chose in Home Assistant: test versions too, or
	 * only the stable ones (GitHub's "latest"). */
	kv_get(conf_state, "TEST_VERSIONS", tv, sizeof tv);
	job_add(on_latest, NULL, CURL_CMD, "-fsSL", "--max-time", "20", "-H",
		"Accept: application/vnd.github+json", !strcmp(tv, "on") ? LATEST_TEST_URL : LATEST_URL,
		(char *)NULL);
	job_next();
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

static void start_update(void)
{
	if (update_pid) return;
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
	if (pid > 0) { update_pid = pid; lg(LOG_NOTICE, "firmware update started"); }
}

/* ------------------------------------------------------------------ */
/* The speaker: an ESPHome media player                                */

enum { MP_IDLE = 1, MP_PLAYING = 2, MP_ANNOUNCING = 4, MP_OFF = 5 };
static int mp_state = MP_IDLE;       /* while nothing plays */
static time_t mp_since, mp_heard;    /* when it started; last time it was audible */
/* What plays next (the voice assistant's announcement after its chime). */
static char mp_next[2][PLAY_URL_MAX + 1];
static int mp_next_ann[2], mp_queued;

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
 * space or a control character would let a URL add its own commands). */
static int play_url_ok(const char *u)
{
	if (strncmp(u, "http://", 7) && strncmp(u, "https://", 8)) return 0;
	for (const unsigned char *p = (const unsigned char *)u; *p; p++)
		if (*p <= ' ' || *p == 0x7f) return 0;
	return strlen(u) <= PLAY_URL_MAX;
}

static int speaker_play(const char *what, int announce)
{
	char line[PLAY_URL_MAX + 32];
	if (access(RUN_DIR "/standby", F_OK) == 0) {
		lg(LOG_INFO, "speaker: ignored, the camera is off");
		return -1;
	}
	if (!strcmp(what, "chime") || !strcmp(what, "ding")) {
		snprintf(line, sizeof line, "PLAY path=%s\n", what[0] == 'c' ? CHIME_FILE : DING_FILE);
	} else {
		if (!play_url_ok(what)) { lg(LOG_WARNING, "speaker: not an http(s) URL, ignored"); return -1; }
		snprintf(line, sizeof line, "PLAY url=%s\n", what);
	}
	if (to_player(PLAY_FIFO, line)) return -1;
	mp_state = announce ? MP_ANNOUNCING : MP_PLAYING;
	mp_since = mono();
	mp_heard = 0;
	lg(LOG_INFO, "speaker: %s", announce ? "announcement" : "playing");
	return 0;
}

static void speaker_stop(void)
{
	to_player(PLAY_CTRL, "STOP\n");
	mp_state = MP_IDLE;
	mp_queued = 0;
}

static int speaker_busy(void) { return mp_state == MP_PLAYING || mp_state == MP_ANNOUNCING || mp_queued; }

/* After what plays now (the voice assistant's sounds). */
static int speaker_queue(const char *what, int announce)
{
	if (!speaker_busy()) return speaker_play(what, announce);
	if (mp_queued == 2 || strlen(what) > PLAY_URL_MAX) return -1;
	scopy(mp_next[mp_queued], sizeof mp_next[0], what);
	mp_next_ann[mp_queued++] = announce;
	return 0;
}

/* Back to idle once it has been quiet for 2 s after being heard, or when
 * nothing was ever heard (a URL that did not download) after 20 s. */
static void speaker_watch(void)
{
	time_t now = mono();
	if (FA.speaking) mp_heard = now;
	if (mp_state != MP_PLAYING && mp_state != MP_ANNOUNCING) return;
	if ((mp_heard && now - mp_heard >= 2) || (!mp_heard && now - mp_since >= 20)) {
		mp_state = MP_IDLE;
		if (mp_queued) {
			char what[PLAY_URL_MAX + 1];
			int ann = mp_next_ann[0];
			scopy(what, sizeof what, mp_next[0]);
			memmove(mp_next[0], mp_next[1], sizeof mp_next[0]);
			mp_next_ann[0] = mp_next_ann[1];
			mp_queued--;
			speaker_play(what, ann);
		}
	}
}

/* ------------------------------------------------------------------ */
/* Entities, the ESPHome way                                           */

enum ek { K_SWITCH, K_SELECT, K_NUMBER, K_TEXT, K_BUTTON, K_SENSOR, K_TEXT_SENSOR, K_BINARY, K_UPDATE, K_MEDIA };
enum { CAT_NONE = 0, CAT_CONFIG = 1, CAT_DIAG = 2 };
enum { SC_NONE = 0, SC_MEASUREMENT = 1, SC_TOTAL_INCREASING = 2 };

typedef struct {
	const char *obj, *en, *es, *icon, *unit, *dclass;
	enum ek k;
	int cat, sclass, acc;
	const ent_t *set;               /* a setting: switch, select, number, text */
	uint32_t key;
} xent_t;

static const xent_t EXTRA[] = {
	{ "restart", "Restart", "Reiniciar", NULL, NULL, "restart", K_BUTTON, CAT_CONFIG, 0, 0, NULL, 0 },
	{ "check_update", "Check for updates", "Buscar actualizaciones", "mdi:cloud-refresh", NULL, NULL,
	  K_BUTTON, CAT_CONFIG, 0, 0, NULL, 0 },
	{ "chime", "Chime", "Timbre", "mdi:bell-ring", NULL, NULL, K_BUTTON, CAT_NONE, 0, 0, NULL, 0 },
	{ "assist", "Ask the assistant", "Preguntar al asistente", "mdi:microphone-message", NULL, NULL,
	  K_BUTTON, CAT_NONE, 0, 0, NULL, 0 },
	{ "media_speaker", "Speaker", "Altavoz", "mdi:speaker", NULL, NULL, K_MEDIA, CAT_NONE, 0, 0, NULL, 0 },
	{ "wifi", "WiFi signal", "Señal WiFi", NULL, "dBm", "signal_strength", K_SENSOR, CAT_DIAG, SC_MEASUREMENT, 0, NULL, 0 },
	{ "memory", "Free memory", "Memoria libre", "mdi:memory", "MB", "data_size", K_SENSOR, CAT_DIAG, SC_MEASUREMENT, 1, NULL, 0 },
	{ "fps_main", "Main stream frame rate", "Fotogramas de la principal", "mdi:video", "fps", NULL,
	  K_SENSOR, CAT_DIAG, SC_MEASUREMENT, 0, NULL, 0 },
	{ "fps_detect", "Detection stream frame rate", "Fotogramas de la detección", "mdi:video-outline", "fps", NULL,
	  K_SENSOR, CAT_DIAG, SC_MEASUREMENT, 0, NULL, 0 },
	{ "video_restarts", "Video restarts", "Reinicios del vídeo", "mdi:restart-alert", NULL, NULL,
	  K_SENSOR, CAT_DIAG, SC_TOTAL_INCREASING, 0, NULL, 0 },
	{ "sound_level", "Sound level", "Nivel de sonido", "mdi:waveform", "dBFS", NULL, K_SENSOR, CAT_NONE, SC_MEASUREMENT, 0, NULL, 0 },
	{ "ip", "IP address", "Dirección IP", "mdi:ip-network", NULL, NULL, K_TEXT_SENSOR, CAT_DIAG, 0, 0, NULL, 0 },
	{ "last_boot", "Last boot", "Último arranque", NULL, NULL, "timestamp", K_TEXT_SENSOR, CAT_DIAG, 0, 0, NULL, 0 },
	{ "mode", "Mode", "Modo", "mdi:weather-night", NULL, NULL, K_TEXT_SENSOR, CAT_NONE, 0, 0, NULL, 0 },
	{ "talk", "Speaking", "Hablando", "mdi:account-voice", NULL, NULL, K_BINARY, CAT_NONE, 0, 0, NULL, 0 },
	{ "sd_card", "microSD card", "Tarjeta microSD", "mdi:micro-sd", NULL, NULL, K_BINARY, CAT_DIAG, 0, 0, NULL, 0 },
	{ "firmware", "Firmware", "Firmware", NULL, NULL, "firmware", K_UPDATE, CAT_CONFIG, 0, 0, NULL, 0 },
};

#define MAX_XENTS (sizeof ENTS / sizeof ENTS[0] + sizeof EXTRA / sizeof EXTRA[0])
static xent_t X[MAX_XENTS];
static size_t NX;
static pb_t last_state[MAX_XENTS];  /* what Home Assistant was last sent */

/* ESPHome's entity key: FNV-1 of the object id. */
static uint32_t fnv1(const char *s)
{
	uint32_t h = 2166136261u;
	for (; *s; s++) { h *= 16777619u; h ^= (uint8_t)*s; }
	return h;
}

static const char *xname(const xent_t *x) { return nm(x->en, x->es); }

/* The settings this camera has (and that are not the media player's own:
 * the speaker switch is its mute, the speaker volume its volume), then the
 * rest. */
static void build_entities(void)
{
	static const enum ek SET_K[] = { K_SWITCH, K_SELECT, K_NUMBER, K_TEXT };
	char v[64];
	NX = 0;
	for (size_t i = 0; i < NENTS; i++) {
		const ent_t *e = &ENTS[i];
		if (!strcmp(e->obj, "speaker") || !strcmp(e->obj, "spk_vol")) continue;
		if (e->optional && !kv_get(conf_state, e->key, v, sizeof v)) continue;
		X[NX++] = (xent_t){ .obj = e->obj, .en = e->en, .es = e->es, .icon = e->icon, .k = SET_K[e->kind],
			.cat = strcmp(e->obj, "camera") ? CAT_CONFIG : CAT_NONE, .set = e };
	}
	for (size_t i = 0; i < sizeof EXTRA / sizeof EXTRA[0]; i++) X[NX++] = EXTRA[i];
	for (size_t i = 0; i < NX; i++) {
		X[i].key = fnv1(X[i].obj);
		for (size_t j = 0; j < i; j++)
			if (X[j].key == X[i].key) lg(LOG_ERR, "E-agente: entities %s and %s share a key", X[j].obj, X[i].obj);
	}
}

static const xent_t *by_key(uint32_t key)
{
	for (size_t i = 0; i < NX; i++)
		if (X[i].key == key) return &X[i];
	return NULL;
}

/* The ListEntities message of one entity. */
static unsigned list_msg(const xent_t *x, pb_t *m)
{
	static const unsigned T[] = { ES_LIST_SWITCH, ES_LIST_SELECT, ES_LIST_NUMBER, ES_LIST_TEXT, ES_LIST_BUTTON,
		ES_LIST_SENSOR, ES_LIST_TEXT_SENSOR, ES_LIST_BINARY_SENSOR, ES_LIST_UPDATE, ES_LIST_MEDIA_PLAYER };
	pb_str(m, 1, x->obj);
	pb_fixed32_force(m, 2, x->key);
	pb_str_force(m, 3, xname(x));
	switch (x->k) {
	case K_SWITCH:
		pb_str(m, 5, x->icon); pb_uint(m, 8, (uint64_t)x->cat);
		break;
	case K_SELECT:
		pb_str(m, 5, x->icon);
		for (int k = 0; k < SEL_MAX && x->set->values[k]; k++) pb_str_force(m, 6, lab(x->set, k));
		pb_uint(m, 8, (uint64_t)x->cat);
		break;
	case K_NUMBER:
		pb_str(m, 5, x->icon);
		pb_float(m, 6, (float)x->set->min); pb_float(m, 7, (float)x->set->max);
		pb_float(m, 8, x->set->step ? (float)x->set->step : 1.0f);
		pb_uint(m, 10, (uint64_t)x->cat);
		pb_str(m, 11, x->set->unit);
		pb_uint(m, 12, 2);                               /* NUMBER_MODE_SLIDER */
		break;
	case K_TEXT:
		pb_str(m, 5, x->icon); pb_uint(m, 7, (uint64_t)x->cat);
		pb_uint(m, 8, (uint64_t)x->set->min); pb_uint(m, 9, (uint64_t)x->set->max);
		pb_uint(m, 11, 1);                               /* TEXT_MODE_PASSWORD */
		break;
	case K_BUTTON:
		pb_str(m, 5, x->icon); pb_uint(m, 7, (uint64_t)x->cat); pb_str(m, 8, x->dclass);
		break;
	case K_SENSOR:
		pb_str(m, 5, x->icon); pb_str(m, 6, x->unit); pb_int(m, 7, x->acc); pb_str(m, 9, x->dclass);
		pb_uint(m, 10, (uint64_t)x->sclass); pb_uint(m, 13, (uint64_t)x->cat);
		break;
	case K_TEXT_SENSOR:
		pb_str(m, 5, x->icon); pb_uint(m, 7, (uint64_t)x->cat); pb_str(m, 8, x->dclass);
		break;
	case K_BINARY:
		pb_str(m, 5, x->dclass); pb_str(m, 8, x->icon); pb_uint(m, 9, (uint64_t)x->cat);
		break;
	case K_UPDATE:
		pb_str(m, 5, x->icon); pb_uint(m, 7, (uint64_t)x->cat); pb_str(m, 8, x->dclass);
		break;
	case K_MEDIA: {
		/* What Home Assistant converts its audio to for this speaker:
		 * Ogg Opus, 48 kHz mono. prudynt plays a URL as a stream, and of
		 * the formats it streams these images build Opus alone (MP3 is
		 * not streamed: measured on both cameras, 18-12-2026). */
		for (unsigned purpose = 0; purpose < 2; purpose++) {
			pb_t f = {0};
			pb_str(&f, 1, "opus"); pb_uint(&f, 2, 48000); pb_uint(&f, 3, 1); pb_uint(&f, 4, purpose);
			pb_msg(m, 9, &f);
			pb_free(&f);
		}
		/* VOLUME_SET | VOLUME_MUTE | PLAY_MEDIA | VOLUME_STEP | STOP |
		 * BROWSE_MEDIA | MEDIA_ANNOUNCE (Home Assistant's media player bits) */
		pb_uint(m, 11, 4 | 8 | 512 | 1024 | 4096 | 131072 | 1048576);
		pb_str(m, 5, x->icon);
		break;
	}
	}
	return T[x->k];
}

static int conf_on(const char *key)
{
	char v[16];
	return kv_get(conf_state, key, v, sizeof v) && (!strcmp(v, "on") || !strcmp(v, "1"));
}

static double spk_volume(void)
{
	char v[16];
	double n = kv_get(conf_state, "SPK_VOL", v, sizeof v) ? atof(v) : 60;
	double f = (n + 30) / 150;      /* SPK_VOL -30..120 -> 0..1 */
	return f < 0 ? 0 : f > 1 ? 1 : f;
}

/* The state message of one entity, or 0 for one with no state. */
static unsigned state_msg(const xent_t *x, pb_t *m)
{
	char v[64];
	pb_fixed32_force(m, 1, x->key);
	if (x->set) {
		const ent_t *e = x->set;
		int have = kv_get(conf_state, e->key, v, sizeof v);
		switch (x->k) {
		case K_SWITCH: {
			int on = have && (!strcmp(v, "on") || !strcmp(v, "1"));
			pb_bool(m, 2, e->invert ? !on : on);
			pb_bool(m, 4, !have);
			return ES_SWITCH_STATE;
		}
		case K_SELECT: {
			const char *l = NULL;
			for (int k = 0; have && k < SEL_MAX && e->values[k]; k++)
				if (!strcmp(v, e->values[k])) l = lab(e, k);
			if (l) pb_str(m, 2, l); else pb_bool(m, 3, 1);
			return ES_SELECT_STATE;
		}
		case K_NUMBER:
			if (have) pb_float(m, 2, (float)atoi(v)); else pb_bool(m, 3, 1);
			return ES_NUMBER_STATE;
		case K_TEXT:
			/* A password: never sent back. "No state", not an empty one:
			 * Home Assistant checks a state against min_length. */
			pb_bool(m, 3, 1);
			return ES_TEXT_STATE;
		default:
			return 0;
		}
	}
	const char *o = x->obj;
#define SENSOR(have, val) do { if (have) pb_float(m, 2, (float)(val)); else pb_bool(m, 3, 1); return ES_SENSOR_STATE; } while (0)
#define TEXTS(have, val) do { if (have) pb_str(m, 2, val); else pb_bool(m, 3, 1); return ES_TEXT_SENSOR_STATE; } while (0)
	if (!strcmp(o, "wifi")) SENSOR(SL.has_wifi, SL.wifi);
	if (!strcmp(o, "memory")) SENSOR(SL.has_memory, round(SL.memory * 10) / 10);
	if (!strcmp(o, "fps_main")) SENSOR(FA.has_video, FA.fps0);
	if (!strcmp(o, "fps_detect")) SENSOR(FA.has_video, FA.fps1);
	if (!strcmp(o, "video_restarts")) SENSOR(1, SL.restarts);
	if (!strcmp(o, "sound_level")) SENSOR(FA.has_sound, FA.sound);
	if (!strcmp(o, "ip")) TEXTS(SL.ip[0], SL.ip);
	if (!strcmp(o, "last_boot")) TEXTS(SL.boot[0], SL.boot);
	if (!strcmp(o, "mode")) TEXTS(1, FA.mode);
#undef SENSOR
#undef TEXTS
	if (!strcmp(o, "talk")) { pb_bool(m, 2, FA.speaking); return ES_BINARY_SENSOR_STATE; }
	if (!strcmp(o, "sd_card")) { pb_bool(m, 2, SL.sd); return ES_BINARY_SENSOR_STATE; }
	if (x->k == K_UPDATE) {
		char sum[256];
		ota_summary(sum, sizeof sum);
		pb_bool(m, 3, update_pid != 0);
		pb_str(m, 6, C.version);
		pb_str(m, 7, latest[0] ? latest : C.version);
		pb_str(m, 8, "BurbuMara");
		pb_str(m, 9, sum);
		snprintf(v, sizeof v, "%s", latest[0] ? latest : C.version);
		char url[160];
		snprintf(url, sizeof url, "https://github.com/" BURBUMARA_REPO "/releases/tag/v%s", v);
		pb_str(m, 10, url);
		return ES_UPDATE_STATE;
	}
	if (x->k == K_MEDIA) {
		/* An announcement is told as playing: Home Assistant 2026.12.2
		 * does not know ANNOUNCING and drops the whole state (KeyError). */
		pb_uint(m, 2, (uint64_t)(FA.standby ? MP_OFF : mp_state == MP_ANNOUNCING ? MP_PLAYING : mp_state));
		pb_float(m, 3, (float)spk_volume());
		pb_bool(m, 4, !conf_on("SPEAKER"));
		return ES_MEDIA_PLAYER_STATE;
	}
	return 0;
}

/* Send Home Assistant what changed since last time. */
static void push_states(void)
{
	if (!es_subscribed()) return;
	for (size_t i = 0; i < NX; i++) {
		pb_t m = {0};
		unsigned t = state_msg(&X[i], &m);
		if (t && (m.n != last_state[i].n || memcmp(m.p, last_state[i].p, m.n))) {
			es_broadcast(t, &m);
			pb_clear(&last_state[i]);
			pb_raw(&last_state[i], m.p, m.n);
		}
		pb_free(&m);
	}
}

/* ------------------------------------------------------------------ */
/* Commands from Home Assistant                                        */

static void on_set_done(int code, const char *out, const char *key)
{
	(void)out;
	if (code != 0) lg(LOG_WARNING, "E-ajuste: %s was not applied", key);
	refresh_conf_state();
	read_fast();
	push_states();
	voz_changed();
	/* Another update channel: what Home Assistant offers changes now. */
	if (!strcmp(key, "TEST_VERSIONS")) { latest[0] = 0; check_latest(); }
}

static void conf_set(const char *key, const char *val, int secret)
{
	if (secret) job_add(on_set_done, val, CONF_TOOL, "set", key, "-", (char *)NULL);
	else job_add(on_set_done, NULL, CONF_TOOL, "set", key, val, (char *)NULL);
	job_next();
}

static void check_now(void)
{
	/* At most once a minute: GitHub allows 60 unauthenticated asks an hour. */
	static time_t last;
	time_t now = mono();
	if (last && now - last < 60) return;
	last = now;
	lg(LOG_NOTICE, "update check asked from Home Assistant");
	check_latest();
}

static void on_media(const uint8_t *d, size_t n)
{
	pb_in_t in;
	pb_field_t f;
	int has_cmd = 0, cmd = 0, has_vol = 0, has_url = 0, announce = 0;
	float vol = 0;
	char url[PLAY_URL_MAX + 2] = "";
	pb_in(&in, d, n);
	while (pb_next(&in, &f)) {
		switch (f.field) {
		case 2: has_cmd = (int)f.v; break;
		case 3: cmd = (int)f.v; break;
		case 4: has_vol = (int)f.v; break;
		case 5: vol = pb_as_float(&f); break;
		case 6: has_url = (int)f.v; break;
		case 7: pb_as_str(&f, url, sizeof url); break;
		case 9: announce = (int)f.v; break;
		}
	}
	char v[16];
	if (has_vol || (has_cmd && (cmd == 6 || cmd == 7))) {
		double x = has_vol ? vol : spk_volume() + (cmd == 6 ? 0.1 : -0.1);
		x = x < 0 ? 0 : x > 1 ? 1 : x;
		snprintf(v, sizeof v, "%d", (int)lround(-30 + 150 * x));
		conf_set("SPK_VOL", v, 0);
	}
	if (has_url && url[0]) speaker_play(url, announce);
	if (has_cmd) {
		switch (cmd) {
		case 2: speaker_stop(); break;                  /* STOP */
		case 3: conf_set("SPEAKER", "off", 0); break;   /* MUTE */
		case 4: conf_set("SPEAKER", "on", 0); break;    /* UNMUTE */
		}
	}
	push_states();
}

static void on_command(es_conn_t *c, unsigned type, const uint8_t *d, size_t n)
{
	if (voz_message(c, type, d, n)) return;
	pb_in_t in;
	pb_field_t f;
	uint32_t key = 0;
	int b = 0, have_val = 0;
	float num = 0;
	char s[96] = "";
	pb_in(&in, d, n);
	while (pb_next(&in, &f)) {
		if (f.field == 1) key = (uint32_t)f.v;
		if (f.field == 2) {
			have_val = 1;
			if (f.wire == PB_LEN) pb_as_str(&f, s, sizeof s);
			else if (f.wire == PB_I32) num = pb_as_float(&f);
			else b = (int)f.v;
		}
	}
	(void)b;
	const xent_t *x = by_key(key);
	if (in.bad || !x) return;

	/* A restart, or a setting that restarts the video, in the middle of
	 * writing the flash could leave the camera without firmware. */
	if (update_pid && (x->set || !strcmp(x->obj, "restart"))) {
		lg(LOG_WARNING, "%s ignored: a firmware update is running", x->obj);
		noise_wipe(s, sizeof s);
		return;
	}

	if (type == ES_SWITCH_CMD && x->k == K_SWITCH) {
		int on = b;
		if (x->set->invert) on = !on;
		conf_set(x->set->key, on ? "on" : "off", 0);
	} else if (type == ES_SELECT_CMD && x->k == K_SELECT) {
		for (int k = 0; k < SEL_MAX && x->set->values[k]; k++)
			if (!strcmp(s, lab(x->set, k))) conf_set(x->set->key, x->set->values[k], 0);
	} else if (type == ES_NUMBER_CMD && x->k == K_NUMBER && have_val && isfinite(num)) {
		long v = lroundf(num);
		char t[16];
		if (v >= x->set->min && v <= x->set->max) {
			snprintf(t, sizeof t, "%ld", v);
			conf_set(x->set->key, t, 0);
		}
	} else if (type == ES_TEXT_CMD && x->k == K_TEXT) {
		size_t l = strlen(s);
		/* The value goes by stdin and is never logged. */
		if ((int)l >= x->set->min && (int)l <= x->set->max) conf_set(x->set->key, s, 1);
		else lg(LOG_WARNING, "E-ajuste: %s refused (length)", x->set->key);
	} else if (type == ES_BUTTON_CMD && x->k == K_BUTTON) {
		if (!strcmp(x->obj, "restart")) {
			lg(LOG_NOTICE, "restart asked from Home Assistant");
			mdns_stop();
			es_stop();
			sync();
			char *argv[] = { REBOOT_CMD, NULL };
			run(argv, NULL, 0);
		} else if (!strcmp(x->obj, "check_update")) {
			check_now();
		} else if (!strcmp(x->obj, "chime")) {
			speaker_play("chime", 0);
		} else if (!strcmp(x->obj, "assist")) {
			voz_ask();
		}
	} else if (type == ES_UPDATE_CMD && x->k == K_UPDATE) {
		if (b == 1) start_update();
		else if (b == 2) check_now();
	} else if (type == ES_MEDIA_PLAYER_CMD && x->k == K_MEDIA) {
		on_media(d, n);
	}
	noise_wipe(s, sizeof s);
	push_states();
}

/* ------------------------------------------------------------------ */
/* The ESPHome server's side of things                                 */

static void set_txt(void)
{
	char t[MDNS_MAX_TXT][128];
	const char *p[MDNS_MAX_TXT];
	int n = 0;
	snprintf(t[n++], sizeof t[0], "friendly_name=%s", C.friendly);
	snprintf(t[n++], sizeof t[0], "version=%s", ESPHOME_VERSION);
	snprintf(t[n++], sizeof t[0], "mac=%s", C.hex);
	snprintf(t[n++], sizeof t[0], "platform=BurbuMara");
	snprintf(t[n++], sizeof t[0], "board=%.100s", C.model);
	snprintf(t[n++], sizeof t[0], "network=wifi");
	snprintf(t[n++], sizeof t[0], "%s=Noise_NNpsk0_25519_ChaChaPoly_SHA256",
		 C.has_key ? "api_encryption" : "api_encryption_supported");
	if (!C.has_key) snprintf(t[n++], sizeof t[0], "api_provisioning=zero-psk");
	snprintf(t[n++], sizeof t[0], "project_name=BurbuMara.camera");
	snprintf(t[n++], sizeof t[0], "project_version=%s", C.version);
	for (int i = 0; i < n; i++) p[i] = t[i];
	mdns_set_txt(p, n);
}

static void h_device_info(pb_t *m)
{
	char model[96];
	/* Home Assistant splits project_name at the dot: maker, model. */
	scopy(model, sizeof model, C.model);
	for (char *q = model; *q; q++)
		if (*q == '.') *q = ' ';
	char project[128];
	snprintf(project, sizeof project, "BurbuMara.%s", model);
	pb_str_force(m, 2, C.name);
	pb_str_force(m, 3, C.mac);
	pb_str_force(m, 4, ESPHOME_VERSION);
	pb_str_force(m, 5, __DATE__ ", " __TIME__);
	pb_str_force(m, 6, model);
	pb_str_force(m, 8, project);
	pb_str_force(m, 9, C.version);
	pb_str_force(m, 12, "BurbuMara");
	pb_str_force(m, 13, C.friendly);
	pb_uint(m, 17, voz_features());
}

static void h_capabilities(pb_t *m)
{
	pb_t va = {0};
	pb_uint(&va, 1, voz_features());     /* VoiceAssistantCapabilities.feature_flags */
	pb_msg(m, 2, &va);
	pb_free(&va);
}

static void h_list(es_conn_t *c)
{
	for (size_t i = 0; i < NX; i++) {
		pb_t m = {0};
		unsigned t = list_msg(&X[i], &m);
		es_send(c, t, &m);
		pb_free(&m);
	}
}

static void h_states(es_conn_t *c)
{
	for (size_t i = 0; i < NX; i++) {
		pb_t m = {0};
		unsigned t = state_msg(&X[i], &m);
		if (t) {
			es_send(c, t, &m);
			pb_clear(&last_state[i]);
			pb_raw(&last_state[i], m.p, m.n);
		}
		pb_free(&m);
	}
}

static int h_save_key(const uint8_t key[NOISE_KEY])
{
	char b64[48] = "";
	if (key) es_base64_encode(key, NOISE_KEY, b64);
	char *argv[] = { CONF_TOOL, "set", "API_KEY", "-", NULL };
	int r = run_in(argv, b64, NULL, 0);
	noise_wipe(b64, sizeof b64);
	if (r != 0) return -1;
	C.has_key = key != NULL;
	if (key) memcpy(C.key, key, NOISE_KEY);
	else noise_wipe(C.key, sizeof C.key);
	set_txt();
	return 0;
}

static const es_handlers_t HANDLERS = {
	.device_info = h_device_info,
	.capabilities = h_capabilities,
	.list_entities = h_list,
	.states = h_states,
	.message = on_command,
	.save_key = h_save_key,
	.closed = voz_closed,
};

/* The camera may listen: awake, microphone on, and prudynt's tap there (it
 * is not yet right after boot: asking then only made runs that failed). */
static int may_listen(void)
{
	return access(RUN_DIR "/standby", F_OK) != 0 && conf_on("MIC") && access(PCM_TAP, F_OK) == 0;
}
static int noise_level(void)
{
	char v[8];
	int n = kv_get(conf_state, "VOICE_NS", v, sizeof v) ? atoi(v) : 0;
	return n < 0 ? 0 : n > 4 ? 4 : n;
}
static int wake_on(void) { return conf_on("VOICE_WAKE"); }
static int wake_sound_on(void) { return conf_on("WAKE_SOUND"); }
static int wake_pause_ms(void)
{
	char v[8];
	int n = kv_get(conf_state, "WAKE_PAUSE", v, sizeof v) ? atoi(v) : 0;
	return n < 0 ? 0 : n > 2000 ? 2000 : n;
}
static const voz_ops_t VOZ = {
	.play = speaker_queue, .busy = speaker_busy, .may_listen = may_listen, .wake = wake_on,
	.wake_sound = wake_sound_on, .wake_pause = wake_pause_ms, .noise = noise_level, .log = lg,
};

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
	refresh_conf_state();
	build_entities();
	read_slow();
	read_fast();
	if (es_start(&HANDLERS, C.name, C.hex, C.has_key ? C.key : NULL) != 0) return 1;
	mdns_start(C.name, MDNS_IF);
	set_txt();
	voz_init(&VOZ, PCM_TAP);

	time_t now = mono(), next_tick = 0, next_slow = now + SENSOR_EVERY, next_fast = 0,
	       next_update = now + FIRST_CHECK;
	while (!stop) {
		struct pollfd fds[ES_MAX_CLIENTS + 5];
		int ne = es_poll_fds(fds, ES_MAX_CLIENTS + 1);
		int nm_ = mdns_poll_fds(fds + ne, 1);
		int nv = voz_poll_fds(fds + ne + nm_, 1);
		int nj = 0;
		if (job_fd >= 0) { fds[ne + nm_ + nv] = (struct pollfd){ .fd = job_fd, .events = POLLIN }; nj = 1; }
		/* A child may end at any time: check at least every 200 ms then. */
		int pr = poll(fds, (nfds_t)(ne + nm_ + nv + nj), es_poll_timeout(job_pid ? 200 : 1000));
		if (pr < 0 && errno != EINTR) break;
		if (pr > 0) {
			es_poll_handle(fds, ne);
			mdns_poll_handle(fds + ne, nm_);
			voz_poll_handle(fds + ne + nm_, nv);
			if (nj && fds[ne + nm_ + nv].revents) job_read();
		}
		job_check();
		voz_tick();

		now = mono();
		if (now >= next_tick) {
			next_tick = now + 1;
			es_tick();
			mdns_tick();
			/* A finished update process (a good update reboots first). */
			if (update_pid && waitpid(update_pid, NULL, WNOHANG) == update_pid) update_pid = 0;
			/* The speaker, every second while it plays. */
			int playing = mp_state == MP_PLAYING || mp_state == MP_ANNOUNCING || FA.speaking;
			if (now >= next_fast || playing) {
				next_fast = now + SOUND_EVERY;
				read_fast();
				speaker_watch();
			}
			if (now >= next_slow) {
				next_slow = now + SENSOR_EVERY;
				read_slow();
			}
			if (now >= next_update) {
				next_update = now + UPDATE_EVERY;
				check_latest();
			}
			push_states();
		}
	}
	mdns_stop();
	es_stop();
	return 0;
}
