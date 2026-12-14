/*
 * burbumara-imp: the Ingenic IMP interface on top of the HiSilicon MPI.
 *
 * prudynt is written against Ingenic's libimp. On a HiSilicon camera this
 * library stands in for it: every IMP call is carried out with the
 * HiSilicon MPI, which is loaded through Divinus' v4 HAL (MIT licence,
 * fetched at build time, pinned).
 *
 * The cell graph prudynt builds maps onto the MPI like this:
 *   FrameSource channel N  -> VPSS group 0, channel N (scaled output)
 *   OSD group N            -> passed through (no hardware overlay yet)
 *   Encoder channel C      -> VENC channel C, bound to the VPSS channel
 *                             its group is fed from
 */
#pragma once

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include <imp/imp_audio.h>
#include <imp/imp_common.h>
#include <imp/imp_encoder.h>
#include <imp/imp_framesource.h>
#include <imp/imp_isp.h>
#include <imp/imp_system.h>

#define BM_FS_MAX 3   /* VPSS channels a FrameSource may use */
#define BM_GRP_MAX 6  /* encoder / OSD groups */
#define BM_ENC_MAX 8  /* encoder channels */
#define BM_PACK_MAX 32

extern int bm_debug;

#define BM_LOG(fmt, ...) fprintf(stderr, "[burbumara-imp] " fmt "\n", ##__VA_ARGS__)
#define BM_DBG(fmt, ...) \
    do { if (bm_debug) BM_LOG(fmt, ##__VA_ARGS__); } while (0)

/* ---- backend (hisi.c): the only file that talks to the MPI ---- */

typedef struct {
    char name[32];          /* sensor name, from the ini */
    int width, height, fps; /* what the sensor delivers now */
    int max_fps;            /* its rate in the ini: the most it can do */
} bm_sensor;

extern bm_sensor bm_snr;

int bm_hw_open(void);              /* loads the MPI libraries */
int bm_hw_sensor(void);            /* parses the ini, loads the driver */
int bm_hw_start(void);             /* VB, SYS, VI, ISP, VPSS group */
void bm_hw_stop(void);
int bm_hw_started(void);

int bm_hw_fs_enable(int chn, int width, int height, int fps);
int bm_hw_fs_disable(int chn);

/* codec: 0 H.264, 1 H.265, 2 MJPEG; rc as IMPEncoderRcMode */
typedef struct {
    int codec, profile, width, height, fps, gop;
    int rc, bitrate, max_bitrate, min_qp, max_qp, qp;
} bm_venc_cfg;

int bm_hw_venc_create(int chn, const bm_venc_cfg *cfg);
int bm_hw_venc_destroy(int chn);
int bm_hw_venc_bind(int chn, int fs);
int bm_hw_venc_unbind(int chn, int fs);
int bm_hw_venc_start(int chn);
int bm_hw_venc_stop(int chn);
int bm_hw_venc_fd(int chn);
int bm_hw_venc_idr(int chn);
int bm_hw_venc_bitrate(int chn, int bitrate, int max_bitrate);
int bm_hw_venc_fps(int chn, int fps);
int bm_hw_venc_gop(int chn, int gop);

/* One encoded frame, copied out of the MPI into a contiguous buffer
   (the MPI buffer is released before this returns). */
typedef struct {
    uint8_t *data;
    uint32_t len, cap;
    uint64_t pts;  /* µs, MPI clock */
    uint32_t seq;
} bm_frame;

int bm_hw_venc_read(int chn, bm_frame *out, int timeout_ms);
uint64_t bm_hw_now_us(void);       /* MPI clock, µs */

int bm_hw_isp_flip(int mirror, int flip);
int bm_hw_sensor_fps(int fps);      /* 1..max_fps, at run time */
int bm_hw_isp_daynight(int night); /* colour / grey */
int bm_hw_isp_csc(int brightness, int contrast, int saturation, int hue);
float bm_hw_temperature(void);

/* audio: one AI device (mic) and one AO device (speaker) */
int bm_hw_ai_open(int rate, int samples_per_frame);
int bm_hw_ai_close(void);
int bm_hw_ai_read(int16_t *pcm, int samples, uint64_t *pts, int timeout_ms);
int bm_hw_ai_gain(double db);       /* analogue mic gain, at run time; -1: none */
int bm_hw_ao_open(int rate, int samples_per_frame);
int bm_hw_ao_close(void);
int bm_hw_ao_write(const int16_t *pcm, int samples, int block);
int bm_hw_ao_volume(int db);
int bm_hw_ao_mute(int mute);
int bm_hw_ao_flush(void);

/* ---- shared state between the IMP modules ---- */

int bm_enc_sync(void);  /* binds encoder channels whose source is known */
int bm_fs_of_group(int grp);
int bm_fs_size(int chn, int *w, int *h, int *fps);
int64_t bm_ts_rebase(uint64_t mpi_us);  /* MPI µs -> IMP timestamp */

/* sensor values prudynt reads from /proc/jz/sensor */
void bm_publish_sensor(void);
