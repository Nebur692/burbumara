/*
 * The voice assistant (see voz.h). Written after ESPHome's voice_assistant
 * component (2026-12) and api.proto: the same requests, the same reactions
 * to Home Assistant's pipeline events.
 *
 *   idle -> starting (VoiceAssistantRequest start) -> listening (audio to
 *   Home Assistant) -> waiting (microphone off: speech ended) -> answering
 *   (the speaker plays the answer) -> idle, or listening again: for the
 *   wake word, or when the answer asks something back.
 *
 * BurbuMara (c) Nebur692 - GPL-2.0
 */
#define _GNU_SOURCE
#include "voz.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#include "pb.h"

/* Feature flags (api.proto, VoiceAssistantFeature). */
#define F_VOICE_ASSISTANT    (1u << 0)
#define F_API_AUDIO          (1u << 2)
#define F_TIMERS             (1u << 3)
#define F_ANNOUNCE           (1u << 4)
#define F_START_CONVERSATION (1u << 5)
/* VoiceAssistantRequestFlag */
#define R_USE_VAD       1
#define R_USE_WAKE_WORD 2
/* VoiceAssistantEvent */
enum {
	EV_ERROR = 0, EV_RUN_START = 1, EV_RUN_END = 2, EV_STT_START = 3, EV_STT_END = 4,
	EV_INTENT_START = 5, EV_INTENT_END = 6, EV_TTS_START = 7, EV_TTS_END = 8,
	EV_WAKE_WORD_START = 9, EV_WAKE_WORD_END = 10, EV_STT_VAD_START = 11, EV_STT_VAD_END = 12,
};
#define TIMER_FINISHED 3

#define CHUNK          1024          /* bytes per audio message: 32 ms at 16 kHz */
#define START_TIMEOUT  5             /* s for Home Assistant to answer a start */
#define LISTEN_MAX     30            /* s of speech at most, without the wake word */
#define WAIT_MAX       60            /* s for an answer once speech ended */
#define CONV_KEEP      300           /* s a conversation id is kept */

enum vst { V_IDLE, V_STARTING, V_LISTENING, V_WAITING, V_ANSWERING };

static const voz_ops_t *O;
static char pcm_path[96];
static es_conn_t *ha;                /* the client subscribed to the voice assistant */
static enum vst st;
static int wake_run;                 /* this run waits for the wake word */
static int again;                    /* listen again after the answer (no wake word) */
/* What plays, a spoken answer or an announcement, ends with "finished" to
 * Home Assistant: with a spoken answer its satellite stays "responding"
 * until then (tts_response_finished), as with ESPHome's own satellites. */
static int finish_wait;
static int announce, announce_conv;  /* it is an announcement, and then listen */
static time_t since, backoff_until, conv_at;
/* A wake word run Home Assistant ends at once, with no wake word heard (its
 * wake word service restarting, seen 18-12-2026: eleven runs in two
 * seconds), waits before the next one: 1, 2, 4... up to 30 s. */
static time_t run_at;
static int quick_ends, heard;
/* A run the camera stops after Home Assistant started it (its RUN_START came)
 * still gets its own RUN_END, after the next run has started: that end, and
 * whatever else the old run sends, must not end the new one (seen 18-12-2026:
 * the "Ask" button while listening for the wake word, eight runs in three
 * seconds). Its events are dropped until its RUN_END, 3 s at most. */
static int run_started, stale;
/* The noise reduction level a run asked for: a new one takes effect at once
 * on a run listening for the wake word (it is closed and opened again). */
static int run_noise;
static time_t stale_at;
static char conv_id[64], answer[2048];
static int pcm = -1;
static uint8_t buf[CHUNK];
static size_t buf_n;

static time_t now_s(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec;
}

static void set(enum vst s) { st = s; since = now_s(); }

static long long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* The wake sound: a short ding when Home Assistant hears the wake word, so
 * the person knows when to speak (off by default: the lights may be the
 * sign). The microphone hears the ding, loud; while it plays, Home Assistant
 * gets silence instead, so the ding does not start its speech detection.
 * When it plays depends on the speaker's queue, so the camera listens for
 * it: silence until the ding has been heard and has died away, never longer
 * than DING_MAX_MS, and no longer than DING_WAIT_MS if it is never heard. */
#define DING_LOUD    1000        /* RMS of a 32 ms block, about -30 dBFS */
#define DING_WAIT_MS 900
#define DING_TAIL_MS 160
#define DING_MAX_MS  1500
static int ding;                 /* 1: waiting to hear it, 2: heard */
static long long ding_t0, ding_loud;
/* The pause after the wake word (set in Home Assistant, 0 by default):
 * silence to Home Assistant for that long, so the end of the wake word or a
 * breath does not open its speech detection, which then closes while the
 * person waits to speak. */
static long long pause_until;

static void ding_mute(uint8_t *d, size_t n)
{
	long long t = now_ms();
	if (t < pause_until) {
		memset(d, 0, n);
		if (!ding) return;
	}
	if (!ding) return;
	double e = 0;
	for (size_t i = 0; i + 1 < n; i += 2) {
		int16_t v = (int16_t)(d[i] | d[i + 1] << 8);
		e += (double)v * v;
	}
	int loud = n >= 2 && e / (n / 2) > (double)DING_LOUD * DING_LOUD;
	if (loud) { ding = 2; ding_loud = t; }
	if (t - ding_t0 > DING_MAX_MS || (ding == 1 && t - ding_t0 > DING_WAIT_MS) ||
	    (ding == 2 && !loud && t - ding_loud >= DING_TAIL_MS)) {
		ding = 0;
		return;
	}
	memset(d, 0, n);
}

/* Copy a string, cut to fit on purpose (an id, a URL). */
static void cp(char *d, size_t size, const char *s)
{
	size_t n = strlen(s);
	if (n >= size) n = size - 1;
	memcpy(d, s, n);
	d[n] = 0;
}

const char *voz_state(void)
{
	static const char *N[] = { "idle", "starting", "listening", "waiting", "answering" };
	return N[st];
}

uint32_t voz_features(void)
{
	return F_VOICE_ASSISTANT | F_API_AUDIO | F_TIMERS | F_ANNOUNCE | F_START_CONVERSATION;
}

void voz_init(const voz_ops_t *ops, const char *path)
{
	O = ops;
	cp(pcm_path, sizeof pcm_path, path);
}

/* ------------------------------------------------------------------ */
/* The microphone                                                      */

static void mic_close(void)
{
	if (pcm >= 0) close(pcm);
	pcm = -1;
	buf_n = 0;
}

static int mic_open(void)
{
	if (pcm >= 0) return 0;
	/* Non-blocking: prudynt writes into it while it has a reader. */
	pcm = open(pcm_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (pcm < 0) {
		O->log(LOG_WARNING, "E-voz: no microphone audio (%s): %m", pcm_path);
		return -1;
	}
	/* Whatever waited in the pipe is old: from now on. */
	uint8_t t[4096];
	while (read(pcm, t, sizeof t) > 0) {}
	buf_n = 0;
	return 0;
}

static void send_audio(const uint8_t *d, size_t n, int end)
{
	pb_t m = {0};
	pb_bytes(&m, 1, d, n);
	pb_bool(&m, 2, end);
	es_send(ha, ES_VA_AUDIO, &m);
	pb_free(&m);
}

/* ------------------------------------------------------------------ */
/* Runs                                                                */

static void request(int start, uint32_t flags)
{
	pb_t m = {0}, a = {0};
	pb_bool(&m, 1, start);
	if (start) {
		if (conv_id[0] && now_s() - conv_at < CONV_KEEP) pb_str(&m, 2, conv_id);
		pb_uint(&m, 3, flags);
		/* The camera's own chain already levelled the voice; Home
		 * Assistant's noise suppression as the user set it (fans). */
		pb_uint(&a, 1, (uint64_t)O->noise());
		pb_uint(&a, 2, 0);
		pb_float(&a, 3, 1.0f);
		pb_msg(&m, 4, &a);
	}
	es_send(ha, ES_VA_REQUEST, &m);
	pb_free(&a);
	pb_free(&m);
}

static void start(int wake)
{
	if (!ha || st != V_IDLE || !O->may_listen()) return;
	wake_run = wake;
	again = 0;
	answer[0] = 0;
	run_noise = O->noise();
	request(1, (wake ? R_USE_WAKE_WORD : 0) | R_USE_VAD);
	set(V_STARTING);
	run_at = since;
	heard = 0;
	run_started = 0;
	O->log(LOG_INFO, "voz: %s (noise reduction %d)", wake ? "listening for the wake word" : "listening", run_noise);
}

/* Stop listening; the run may go on (an answer is coming) or end. */
static void stop_mic(enum vst next)
{
	if (pcm >= 0 && ha && buf_n) {
		ding_mute(buf, buf_n);
		send_audio(buf, buf_n, 0);
	}
	mic_close();
	set(next);
}

static void end_run(void)
{
	if (st == V_STARTING || st == V_LISTENING || st == V_WAITING) {
		mic_close();
		if (ha) request(0, 0);
		if (run_started) {
			stale = 1;
			stale_at = now_s();
		}
	}
	run_started = 0;
	ding = 0;
	pause_until = 0;
	/* What played is cut short: a new run or announcement follows. */
	finish_wait = announce = announce_conv = 0;
	set(V_IDLE);
}

void voz_ask(void)
{
	if (st != V_IDLE) end_run();
	start(0);
}

void voz_changed(void)
{
	/* The camera went to standby or the microphone off: stop listening. */
	if (!O->may_listen() && (st == V_STARTING || st == V_LISTENING)) end_run();
	/* The wake word switch went off: a run that waits for it ends. */
	if (!O->wake() && wake_run && (st == V_STARTING || st == V_LISTENING)) end_run();
	/* Another noise reduction level: a run waiting for the wake word starts
	 * again with it (one that is hearing a question finishes first). */
	if (wake_run && O->noise() != run_noise && (st == V_STARTING || st == V_LISTENING)) end_run();
	backoff_until = 0;
}

/* ------------------------------------------------------------------ */
/* Messages from Home Assistant                                        */

/* data: repeated VoiceAssistantEventData { name = 1; value = 2; } */
static int event_data(const uint8_t *d, size_t n, const char *name, char *out, size_t size)
{
	pb_in_t in, sub;
	pb_field_t f, g;
	int found = 0;
	pb_in(&in, d, n);
	while (pb_next(&in, &f)) {
		if (f.field != 2 || f.wire != PB_LEN) continue;
		char k[48] = "", v[2048] = "";
		pb_in(&sub, f.data, f.len);
		while (pb_next(&sub, &g)) {
			if (g.field == 1) pb_as_str(&g, k, sizeof k);
			if (g.field == 2) pb_as_str(&g, v, sizeof v);
		}
		if (!strcmp(k, name)) {
			cp(out, size, v);
			found = 1;
		}
	}
	return found;
}

static void send_finished(void)
{
	pb_t m = {0};
	pb_bool(&m, 1, 1);
	if (ha) es_send(ha, ES_VA_ANNOUNCE_FINISHED, &m);
	pb_free(&m);
}

static void on_event(const uint8_t *d, size_t n)
{
	pb_in_t in;
	pb_field_t f;
	int ev = -1;
	char v[2048];
	pb_in(&in, d, n);
	while (pb_next(&in, &f))
		if (f.field == 1) ev = (int)f.v;
	if (stale && now_s() - stale_at > 3) stale = 0;
	if (stale) {
		/* The run the camera stopped: its events, then its end. */
		if (ev == EV_RUN_END) stale = 0;
		return;
	}
	switch (ev) {
	case EV_RUN_START:
		run_started = 1;
		break;
	case EV_WAKE_WORD_END:
		heard = 1;
		quick_ends = 0;
		O->log(LOG_INFO, "voz: wake word heard");
		pause_until = now_ms() + O->wake_pause();
		if (O->wake_sound() && !O->busy() && O->play("ding", 0) == 0) {
			ding = 1;
			ding_t0 = now_ms();
		}
		break;
	case EV_STT_VAD_END:
	case EV_STT_END:
		/* The speech has ended: the microphone stops, the answer comes. */
		if (st == V_LISTENING || st == V_STARTING) stop_mic(V_WAITING);
		if (ev == EV_STT_END && event_data(d, n, "text", v, sizeof v)) O->log(LOG_INFO, "voz: heard \"%s\"", v);
		break;
	case EV_INTENT_END:
		if (event_data(d, n, "conversation_id", v, sizeof v) && v[0]) {
			cp(conv_id, sizeof conv_id, v);
			conv_at = now_s();
		}
		/* The answer asks something back: listen again, no wake word. */
		if (event_data(d, n, "continue_conversation", v, sizeof v)) again = !strcmp(v, "1");
		break;
	case EV_TTS_END:
		if (event_data(d, n, "url", v, sizeof v) && v[0]) cp(answer, sizeof answer, v);
		break;
	case EV_RUN_END:
		if (wake_run && !heard && now_s() - run_at < 3) {
			int wait = quick_ends < 5 ? 1 << quick_ends : 30;
			quick_ends++;
			/* Never shorter than a wait already set (an error's). */
			if (now_s() + wait > backoff_until) backoff_until = now_s() + wait;
			if (quick_ends == 3)
				O->log(LOG_WARNING, "E-voz: Home Assistant ends the wake word runs at once; waiting between them");
		} else if (wake_run) {
			quick_ends = 0;
		}
		if (st == V_STARTING || st == V_LISTENING) mic_close();
		if (answer[0] && O->play(answer, 1) == 0) {
			finish_wait = 1;
			set(V_ANSWERING);
		} else {
			/* A spoken answer that cannot play is finished now: Home
			 * Assistant would wait for it for ever. */
			if (answer[0]) send_finished();
			set(V_IDLE);
		}
		answer[0] = 0;
		break;
	case EV_ERROR: {
		char code[64] = "", msg[160] = "";
		event_data(d, n, "code", code, sizeof code);
		event_data(d, n, "message", msg, sizeof msg);
		/* Home Assistant's own ends of a wake word run: RUN_END follows. */
		if (!strcmp(code, "wake-word-timeout") || !strcmp(code, "wake_word_detection_aborted") ||
		    !strcmp(code, "no_wake_word"))
			break;
		if (!strcmp(code, "wake-provider-missing") || !strcmp(code, "wake-engine-missing")) {
			/* No wake word engine in Home Assistant: ask again later, not
			 * in a loop (installing openWakeWord takes a while). */
			O->log(LOG_WARNING, "E-voz: Home Assistant has no wake word engine; trying again in 10 minutes");
			backoff_until = now_s() + 600;
		} else {
			O->log(LOG_WARNING, "E-voz: Home Assistant: %s %s", code, msg);
			backoff_until = now_s() + 5;
		}
		mic_close();
		again = 0;
		set(V_IDLE);
		break;
	}
	default:
		break;
	}
}

static void on_announce(const uint8_t *d, size_t n)
{
	pb_in_t in;
	pb_field_t f;
	char media[2048] = "", pre[2048] = "";
	int conv = 0;
	pb_in(&in, d, n);
	while (pb_next(&in, &f)) {
		if (f.field == 1) pb_as_str(&f, media, sizeof media);
		if (f.field == 3) pb_as_str(&f, pre, sizeof pre);
		if (f.field == 4) conv = (int)f.v;
	}
	/* An announcement wins over listening for the wake word. */
	if (st != V_IDLE) end_run();
	int ok = media[0] != 0;
	if (pre[0]) O->play(pre, 1);
	if (ok) ok = O->play(media, 1) == 0;
	finish_wait = 1;
	announce = 1;
	announce_conv = ok && conv;
	set(V_ANSWERING);
	if (!ok) O->log(LOG_WARNING, "E-voz: the announcement could not be played");
}

int voz_message(es_conn_t *c, unsigned type, const uint8_t *d, size_t n)
{
	pb_in_t in;
	pb_field_t f;
	pb_t m = {0};
	switch (type) {
	case ES_VA_SUBSCRIBE: {
		int sub = 0;
		pb_in(&in, d, n);
		while (pb_next(&in, &f))
			if (f.field == 1) sub = (int)f.v;
		if (sub) {
			ha = c;
			backoff_until = 0;
		} else if (ha == c) {
			end_run();
			ha = NULL;
		}
		return 1;
	}
	case ES_VA_RESPONSE: {
		int error = 0;
		pb_in(&in, d, n);
		while (pb_next(&in, &f))
			if (f.field == 2) error = (int)f.v;
		if (st != V_STARTING || c != ha) return 1;
		if (error || mic_open() != 0) {
			O->log(LOG_WARNING, "E-voz: the run could not start%s", error ? " (Home Assistant)" : "");
			end_run();
			backoff_until = now_s() + 5;
		} else {
			set(V_LISTENING);
		}
		return 1;
	}
	case ES_VA_EVENT:
		if (c == ha) on_event(d, n);
		return 1;
	case ES_VA_AUDIO:                  /* audio from Home Assistant: we play URLs */
		return 1;
	case ES_VA_ANNOUNCE:
		if (c == ha || !ha) on_announce(d, n);
		return 1;
	case ES_VA_TIMER_EVENT: {
		int ev = -1;
		pb_in(&in, d, n);
		while (pb_next(&in, &f))
			if (f.field == 1) ev = (int)f.v;
		if (ev == TIMER_FINISHED) {
			O->log(LOG_INFO, "voz: a timer finished");
			O->play("chime", 1);
		}
		return 1;
	}
	case ES_VA_CONFIG_REQ:
		/* No wake word on the camera itself: Home Assistant's. */
		pb_uint(&m, 3, 0);
		es_send(c, ES_VA_CONFIG_RESP, &m);
		pb_free(&m);
		return 1;
	case ES_VA_SET_CONFIG:
		return 1;
	}
	return 0;
}

void voz_closed(es_conn_t *c)
{
	if (c != ha) return;
	ha = NULL;
	mic_close();
	if (st != V_ANSWERING) set(V_IDLE);
}

/* ------------------------------------------------------------------ */

int voz_poll_fds(struct pollfd *fds, int max)
{
	if (pcm < 0 || max < 1) return 0;
	fds[0] = (struct pollfd){ .fd = pcm, .events = POLLIN };
	return 1;
}

void voz_poll_handle(const struct pollfd *fds, int n)
{
	if (n < 1 || pcm < 0 || fds[0].fd != pcm || !fds[0].revents) return;
	for (;;) {
		ssize_t r = read(pcm, buf + buf_n, sizeof buf - buf_n);
		if (r < 0 && errno == EINTR) continue;
		if (r <= 0) break;
		buf_n += (size_t)r;
		if (buf_n == sizeof buf) {
			if (st == V_LISTENING && ha) {
				ding_mute(buf, buf_n);
				send_audio(buf, buf_n, 0);
			}
			buf_n = 0;
		}
	}
}

void voz_tick(void)
{
	time_t now = now_s();
	if (!ha) {
		if (st != V_IDLE && st != V_ANSWERING) { mic_close(); set(V_IDLE); }
	}
	switch (st) {
	case V_STARTING:
		if (now - since > START_TIMEOUT) {
			O->log(LOG_WARNING, "E-voz: Home Assistant did not start the run");
			end_run();
			backoff_until = now + 5;
		}
		break;
	case V_LISTENING:
		if (!O->may_listen() || (!wake_run && now - since > LISTEN_MAX)) end_run();
		break;
	case V_WAITING:
		if (now - since > WAIT_MAX) end_run();
		break;
	case V_ANSWERING:
		if (O->busy()) break;
		if (finish_wait) {
			send_finished();
			finish_wait = 0;
			if (announce) again = announce_conv;
			announce = announce_conv = 0;
		}
		set(V_IDLE);
		if (again) { again = 0; start(0); }
		break;
	case V_IDLE:
		break;
	}
	/* Listening for the wake word: whenever nothing else goes on. */
	if (st == V_IDLE && ha && O->wake() && O->may_listen() && now >= backoff_until && !O->busy()) start(1);
}
