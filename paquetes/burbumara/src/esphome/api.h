/*
 * The ESPHome native API, server side: TCP 6053, plaintext and Noise
 * framing, the connection handshake (hello, device info, entity list,
 * states, ping, disconnect, logs, the encryption key) and a send queue per
 * client. What the camera does with an entity, a command or the voice
 * assistant is the agent's business: it gets every other message through
 * es_handlers_t and answers with es_send / es_broadcast.
 *
 * Everything runs in the agent's one loop (es_poll_fds + es_poll_handle):
 * sockets never block it.
 *
 * BurbuMara (c) Nebur692 - GPL-2.0
 */
#ifndef BURBUMARA_ESPHOME_API_H
#define BURBUMARA_ESPHOME_API_H

#include <poll.h>
#include <stddef.h>
#include <stdint.h>

#include "noise.h"
#include "pb.h"

#define ES_PORT        6053
#define ES_MAX_CLIENTS 4

/* Message types of api.proto used by more than one file. */
enum {
	ES_HELLO_REQ = 1, ES_HELLO_RESP = 2, ES_AUTH_REQ = 3, ES_AUTH_RESP = 4,
	ES_DISCONNECT_REQ = 5, ES_DISCONNECT_RESP = 6, ES_PING_REQ = 7, ES_PING_RESP = 8,
	ES_DEVICE_INFO_REQ = 9, ES_DEVICE_INFO_RESP = 10, ES_LIST_REQ = 11,
	ES_LIST_BINARY_SENSOR = 12, ES_LIST_SENSOR = 16, ES_LIST_SWITCH = 17, ES_LIST_TEXT_SENSOR = 18,
	ES_LIST_DONE = 19, ES_SUBSCRIBE_STATES = 20,
	ES_BINARY_SENSOR_STATE = 21, ES_SENSOR_STATE = 25, ES_SWITCH_STATE = 26, ES_TEXT_SENSOR_STATE = 27,
	ES_SUBSCRIBE_LOGS = 28, ES_LOG = 29, ES_SWITCH_CMD = 33,
	ES_LIST_NUMBER = 49, ES_NUMBER_STATE = 50, ES_NUMBER_CMD = 51,
	ES_LIST_SELECT = 52, ES_SELECT_STATE = 53, ES_SELECT_CMD = 54,
	ES_LIST_BUTTON = 61, ES_BUTTON_CMD = 62,
	ES_LIST_MEDIA_PLAYER = 63, ES_MEDIA_PLAYER_STATE = 64, ES_MEDIA_PLAYER_CMD = 65,
	ES_VA_SUBSCRIBE = 89, ES_VA_REQUEST = 90, ES_VA_RESPONSE = 91, ES_VA_EVENT = 92,
	ES_LIST_TEXT = 97, ES_TEXT_STATE = 98, ES_TEXT_CMD = 99,
	ES_VA_AUDIO = 106, ES_VA_TIMER_EVENT = 115,
	ES_LIST_UPDATE = 116, ES_UPDATE_STATE = 117, ES_UPDATE_CMD = 118,
	ES_VA_ANNOUNCE = 119, ES_VA_ANNOUNCE_FINISHED = 120,
	ES_VA_CONFIG_REQ = 121, ES_VA_CONFIG_RESP = 122, ES_VA_SET_CONFIG = 123,
	ES_NOISE_SET_KEY = 124, ES_NOISE_SET_KEY_RESP = 125,
	ES_DEVICE_CAPS_REQ = 149, ES_DEVICE_CAPS_RESP = 150,
};

/* Log levels of SubscribeLogsResponse. */
enum { ES_LOG_ERROR = 1, ES_LOG_WARN = 2, ES_LOG_INFO = 3, ES_LOG_DEBUG = 5 };

typedef struct es_conn es_conn_t;

typedef struct {
	/* DeviceInfoResponse: the agent fills the fields it owns. */
	void (*device_info)(pb_t *msg);
	/* DeviceCapabilitiesResponse (API 1.15 on: Home Assistant asks for it
	 * and waits, on an authenticated connection). */
	void (*capabilities)(pb_t *msg);
	/* Every ListEntities*Response for this client (es_send), then the
	 * server sends ListEntitiesDone. */
	void (*list_entities)(es_conn_t *c);
	/* Every state for a client that just subscribed (es_send). */
	void (*states)(es_conn_t *c);
	/* Any other message from a client that finished the handshake. */
	void (*message)(es_conn_t *c, unsigned type, const uint8_t *data, size_t len);
	/* A client went away (the voice assistant follows its client). */
	void (*closed)(es_conn_t *c);
	/* The key Home Assistant gives (NULL: clear it). 0 once kept for good. */
	int (*save_key)(const uint8_t key[NOISE_KEY]);
} es_handlers_t;

/* Start listening. name: the device name (also in the Noise server hello),
 * mac: 12 lowercase hex digits. key: the encryption key, or NULL for a
 * camera that has none yet. 0, or -1 (logged). */
int es_start(const es_handlers_t *h, const char *name, const char *mac, const uint8_t *key);
void es_stop(void);

/* The loop: es_poll_fds adds the server's descriptors to fds (returns how
 * many), es_poll_handle handles what poll() found on them. es_tick does the
 * timeouts; call it about once a second. */
int es_poll_fds(struct pollfd *fds, int max);
/* The longest poll() may wait (ms), at most ms. */
int es_poll_timeout(int ms);
void es_poll_handle(const struct pollfd *fds, int n);
void es_tick(void);

/* Send one message: to one client, or to every client subscribed to the
 * states. */
void es_send(es_conn_t *c, unsigned type, const pb_t *msg);
void es_broadcast(unsigned type, const pb_t *msg);
/* A log line for the clients that subscribed to the logs at that level. */
void es_log(int level, const char *line);
/* How many clients are subscribed to the states (Home Assistant is). */
int es_subscribed(void);

/* Base64: encode n bytes into out (4 * ceil(n / 3) + 1 bytes); decode into
 * out (at most size bytes): the length, or -1 for anything not base64. */
void es_base64_encode(const uint8_t *in, size_t n, char *out);
int es_base64_decode(const char *in, uint8_t *out, size_t size);

#endif
