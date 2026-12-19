/*
 * The voice assistant: the camera as a Home Assistant Assist satellite,
 * the way an ESPHome voice_assistant with a media player is one.
 *
 * The microphone comes from prudynt's PCM tap (16 kHz mono, after
 * BurbuMara's own audio chain) and is streamed to Home Assistant while a
 * pipeline runs; the answer is a URL the speaker plays. Wake word: Home
 * Assistant's (openWakeWord), on the audio streamed while listening.
 * Announcements, conversations Home Assistant starts, and timers.
 *
 * BurbuMara (c) Nebur692 - GPL-2.0
 */
#ifndef BURBUMARA_VOZ_H
#define BURBUMARA_VOZ_H

#include <poll.h>
#include <stddef.h>
#include <stdint.h>

#include "api.h"

typedef struct {
	/* Queue a sound for the speaker (announce: an announcement). 0, or -1. */
	int (*play)(const char *what, int announce);
	/* The speaker is still busy (playing or with something queued). */
	int (*busy)(void);
	/* The camera may listen: not in standby, microphone on. */
	int (*may_listen)(void);
	/* The "listen for the wake word" switch is on. */
	int (*wake)(void);
	/* The "wake sound" switch is on: a ding when the wake word is heard. */
	int (*wake_sound)(void);
	/* The pause after the wake word, in ms (0: none). */
	int (*wake_pause)(void);
	/* Home Assistant's noise suppression for the assistant's audio, 0-4. */
	int (*noise)(void);
	void (*log)(int prio, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
} voz_ops_t;

/* pcm: prudynt's PCM tap (a FIFO). */
void voz_init(const voz_ops_t *ops, const char *pcm);
/* DeviceInfo's voice_assistant_feature_flags. */
uint32_t voz_features(void);
/* A voice assistant message from Home Assistant: 1 if it was one. */
int voz_message(es_conn_t *c, unsigned type, const uint8_t *d, size_t n);
void voz_closed(es_conn_t *c);
/* Ask Home Assistant to listen now (no wake word): a button. */
void voz_ask(void);
/* Something changed (the wake word switch, standby): look again. */
void voz_changed(void);

int voz_poll_fds(struct pollfd *fds, int max);
void voz_poll_handle(const struct pollfd *fds, int n);
/* Often (each loop): timeouts and what follows a finished answer. */
void voz_tick(void);
/* For the bench and the logs: idle, starting, listening, waiting, answering. */
const char *voz_state(void);

#endif
