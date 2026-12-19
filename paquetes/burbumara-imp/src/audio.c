/*
 * IMP_AI_* / IMP_AO_* on the HiSilicon AI/AO devices, and IMP_AENC_* /
 * IMP_ADEC_* in software (G.711 here, any other codec through the encoder
 * or decoder prudynt registers).
 *
 * Volume follows Ingenic's scale (60 = unchanged, 0.5 dB a step) and is
 * applied to the samples. Ingenic's echo canceller, noise suppression, AGC
 * and high-pass filter calls fail, which prudynt logs and carries on without;
 * the board's own noise reduction is HiSilicon's, set up with the device
 * (hisi.c, MIC_NR).
 *
 * The speaker's device runs only while there is something to play, as in
 * Xiaomi's firmware: opened by the first frame, closed (its buffer cleared)
 * once nothing has come for AO_IDLE_MS. Left running empty, its DMA puts a
 * click into the microphone every 20 ms (measured on the MJSXJ02HL, 19-12-2026:
 * +16 dB in every frame of the capture, gone with the device closed).
 */
#include <pthread.h>
#include <time.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "bm.h"

#define DEV_OK(d) ((d) == 0 || (d) == 1)
#define MAX_SAMPLES 4096

static void *alloc32(size_t n)
{
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#ifdef MAP_32BIT
    flags |= MAP_32BIT; /* IMPAudioFrame.phyAddr and friends are 32 bits */
#endif
    void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, flags, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

static int scale_q12(int vol)
{
    if (vol < -30) vol = -30;
    if (vol > 120) vol = 120;
    if (vol == -30) return 0;
    return (int)lrint(4096.0 * pow(10.0, (vol - 60) * 0.5 / 20.0));
}

static void apply_gain(int16_t *s, int n, int q12)
{
    if (q12 == 4096) return;
    for (int i = 0; i < n; i++) {
        int v = (s[i] * q12) >> 12;
        s[i] = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
    }
}

/* ---------------- AI ---------------- */

static struct {
    pthread_mutex_t lock;
    IMPAudioIOAttr attr;
    int has_attr, on, chn_on, vol_q12, vol, gain, gain_set, alc;
    IMPAudioIChnParam param;
    int16_t *buf;
    int ready;  /* a frame is waiting in buf */
    int busy;   /* handed to the caller, not yet released */
    int64_t ts;
    int seq;
} ai = { .lock = PTHREAD_MUTEX_INITIALIZER, .vol_q12 = 4096, .vol = 60 };

int IMP_AI_SetPubAttr(int dev, IMPAudioIOAttr *attr)
{
    if (!DEV_OK(dev) || !attr || ai.on) return -1;
    if (attr->bitwidth != AUDIO_BIT_WIDTH_16 || attr->soundmode != AUDIO_SOUND_MODE_MONO)
        return -1;
    ai.attr = *attr;
    if (ai.attr.numPerFrm <= 0) ai.attr.numPerFrm = attr->samplerate / 50;
    if (ai.attr.numPerFrm > MAX_SAMPLES) return -1;
    ai.has_attr = 1;
    return 0;
}

int IMP_AI_GetPubAttr(int dev, IMPAudioIOAttr *attr)
{
    if (!DEV_OK(dev) || !attr || !ai.has_attr) return -1;
    *attr = ai.attr;
    return 0;
}

static double ingenic_gain_db(int gain);

int IMP_AI_Enable(int dev)
{
    if (!DEV_OK(dev) || !ai.has_attr) return -1;
    if (ai.on) return 0;
    if (bm_hw_open()) return -1;
    if (!ai.buf && !(ai.buf = alloc32(MAX_SAMPLES * 2))) return -1;
    if (bm_hw_ai_open(ai.attr.samplerate, ai.attr.numPerFrm)) return -1;
    if (ai.gain_set) bm_hw_ai_gain(ingenic_gain_db(ai.gain));
    ai.on = 1;
    return 0;
}

int IMP_AI_Disable(int dev)
{
    if (!DEV_OK(dev)) return -1;
    pthread_mutex_lock(&ai.lock);
    if (ai.on) bm_hw_ai_close();
    ai.on = ai.chn_on = ai.ready = 0;
    pthread_mutex_unlock(&ai.lock);
    return 0;
}

int IMP_AI_EnableChn(int dev, int chn)
{
    if (!DEV_OK(dev) || chn != 0 || !ai.on) return -1;
    ai.chn_on = 1;
    return 0;
}

int IMP_AI_DisableChn(int dev, int chn)
{
    if (!DEV_OK(dev) || chn != 0) return -1;
    ai.chn_on = 0;
    return 0;
}

/* Reads one hardware frame into ai.buf if none is waiting. */
static int ai_fill(int timeout_ms)
{
    if (ai.ready) return 0;
    if (ai.busy) return -1; /* the caller still holds the last frame */
    uint64_t pts = 0;
    int n = bm_hw_ai_read(ai.buf, ai.attr.numPerFrm, &pts, timeout_ms);
    if (n <= 0) return -1;
    if (n < ai.attr.numPerFrm)
        memset(ai.buf + n, 0, (ai.attr.numPerFrm - n) * 2);
    apply_gain(ai.buf, ai.attr.numPerFrm, ai.vol_q12);
    ai.ts = bm_ts_rebase(pts);
    ai.ready = 1;
    return 0;
}

int IMP_AI_PollingFrame(int dev, int chn, unsigned int timeout_ms)
{
    if (!DEV_OK(dev) || chn != 0 || !ai.chn_on) return -1;
    pthread_mutex_lock(&ai.lock);
    int ret = ai_fill(timeout_ms ? (int)timeout_ms : -1);
    pthread_mutex_unlock(&ai.lock);
    return ret;
}

int IMP_AI_GetFrame(int dev, int chn, IMPAudioFrame *frm, IMPBlock block)
{
    if (!DEV_OK(dev) || chn != 0 || !frm || !ai.chn_on) return -1;
    pthread_mutex_lock(&ai.lock);
    int ret = ai_fill(block == BLOCK ? 1000 : 0);
    if (!ret) {
        memset(frm, 0, sizeof(*frm));
        frm->bitwidth = AUDIO_BIT_WIDTH_16;
        frm->soundmode = AUDIO_SOUND_MODE_MONO;
        frm->virAddr = (uint32_t *)ai.buf;
        frm->phyAddr = 0;
        frm->timeStamp = ai.ts;
        frm->seq = ai.seq++;
        frm->len = ai.attr.numPerFrm * 2;
        ai.ready = 0;
        ai.busy = 1;
    }
    pthread_mutex_unlock(&ai.lock);
    return ret;
}

int IMP_AI_ReleaseFrame(int dev, int chn, IMPAudioFrame *frm)
{
    (void)frm;
    if (!DEV_OK(dev) || chn != 0) return -1;
    ai.busy = 0;
    return 0;
}

int IMP_AI_SetChnParam(int dev, int chn, IMPAudioIChnParam *p)
{
    if (!DEV_OK(dev) || chn != 0 || !p) return -1;
    ai.param = *p;
    return 0;
}

int IMP_AI_GetChnParam(int dev, int chn, IMPAudioIChnParam *p)
{
    if (!DEV_OK(dev) || chn != 0 || !p) return -1;
    *p = ai.param;
    return 0;
}

int IMP_AI_SetVol(int dev, int chn, int vol)
{
    if (!DEV_OK(dev) || chn != 0) return -1;
    ai.vol = vol < -30 ? -30 : vol > 120 ? 120 : vol;
    ai.vol_q12 = scale_q12(ai.vol);
    return 0;
}

int IMP_AI_GetVol(int dev, int chn, int *vol)
{
    if (!DEV_OK(dev) || chn != 0 || !vol) return -1;
    *vol = ai.vol;
    return 0;
}

/* The analogue gain of the codec, as Ingenic's: 0..31 is -18..+28.5 dB in
   1.5 dB steps. Applied at once while the input is on, and when it opens. */
static double ingenic_gain_db(int gain) { return -18 + 1.5 * gain; }

int IMP_AI_SetGain(int dev, int chn, int gain)
{
    if (!DEV_OK(dev) || chn != 0 || gain < 0 || gain > 31) return -1;
    ai.gain = gain;
    ai.gain_set = 1;
    if (ai.on) bm_hw_ai_gain(ingenic_gain_db(gain));
    return 0;
}

int IMP_AI_GetGain(int dev, int chn, int *gain)
{
    if (!DEV_OK(dev) || chn != 0 || !gain) return -1;
    *gain = ai.gain;
    return 0;
}

int IMP_AI_SetAlcGain(int dev, int chn, int gain)
{
    (void)gain;
    (void)dev;
    (void)chn;
    return -1;
}

/* HiSilicon VQE: not wired yet. */
int IMP_AI_EnableAec(int aidev, int aichn, int aodev, int aochn)
{
    (void)aidev; (void)aichn; (void)aodev; (void)aochn;
    return -1;
}
int IMP_AI_DisableAec(int dev, int chn) { (void)dev; (void)chn; return 0; }
int IMP_AI_EnableNs(IMPAudioIOAttr *attr, int mode) { (void)attr; (void)mode; return -1; }
int IMP_AI_DisableNs(void) { return 0; }
int IMP_AI_SetAgcMode(int mode) { (void)mode; return -1; }
int IMP_AI_EnableAgc(IMPAudioIOAttr *attr, IMPAudioAgcConfig cfg)
{
    (void)attr; (void)cfg;
    return -1;
}
int IMP_AI_DisableAgc(void) { return 0; }
int IMP_AI_EnableHpf(IMPAudioIOAttr *attr) { (void)attr; return -1; }
int IMP_AI_SetHpfCoFrequency(int f) { (void)f; return -1; }
int IMP_AI_DisableHpf(void) { return 0; }
int IMP_AO_EnableHpf(IMPAudioIOAttr *attr) { (void)attr; return -1; }
int IMP_AO_SetHpfCoFrequency(int f) { (void)f; return -1; }
int IMP_AO_DisableHpf(void) { return 0; }

/* ---------------- AO ---------------- */

/* More than the device's queue (30 frames of 20 ms) can still hold. */
#define AO_IDLE_MS 2000

static struct {
    pthread_mutex_t lock;
    IMPAudioIOAttr attr;
    int has_attr, on, chn_on, vol_q12, vol, gain, mute;
    int hw;              /* the device is open (only while playing) */
    long long last;      /* when the last frame went to it, monotonic ms */
    int16_t *acc;  /* samples waiting for a whole hardware frame */
    int fill;
} ao = { .lock = PTHREAD_MUTEX_INITIALIZER, .vol_q12 = 4096, .vol = 60 };

static long long mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* One frame to the device, opening it first if it is closed. Under ao.lock. */
static int ao_play(const int16_t *pcm, int block)
{
    if (!ao.hw) {
        if (bm_hw_ao_open(ao.attr.samplerate, ao.attr.numPerFrm)) return -1;
        ao.hw = 1;
    }
    ao.last = mono_ms();
    return bm_hw_ao_write(pcm, ao.attr.numPerFrm, block);
}

/* Close the device once it has played everything and nothing new came. */
static void *ao_idle_loop(void *arg)
{
    (void)arg;
    for (;;) {
        usleep(200 * 1000);
        pthread_mutex_lock(&ao.lock);
        if (ao.hw && mono_ms() - ao.last >= AO_IDLE_MS) {
            bm_hw_ao_flush();
            bm_hw_ao_close();
            ao.hw = 0;
        }
        pthread_mutex_unlock(&ao.lock);
    }
    return NULL;
}

int IMP_AO_SetPubAttr(int dev, IMPAudioIOAttr *attr)
{
    if (!DEV_OK(dev) || !attr || ao.on) return -1;
    if (attr->bitwidth != AUDIO_BIT_WIDTH_16 || attr->soundmode != AUDIO_SOUND_MODE_MONO)
        return -1;
    ao.attr = *attr;
    if (ao.attr.numPerFrm <= 0) ao.attr.numPerFrm = attr->samplerate / 50;
    if (ao.attr.numPerFrm > MAX_SAMPLES) return -1;
    ao.has_attr = 1;
    return 0;
}

int IMP_AO_GetPubAttr(int dev, IMPAudioIOAttr *attr)
{
    if (!DEV_OK(dev) || !attr || !ao.has_attr) return -1;
    *attr = ao.attr;
    return 0;
}

/* The device itself opens with the first frame (ao_play). */
int IMP_AO_Enable(int dev)
{
    static int idle_started;
    if (!DEV_OK(dev) || !ao.has_attr) return -1;
    if (ao.on) return 0;
    if (bm_hw_open()) return -1;
    if (!ao.acc && !(ao.acc = malloc(MAX_SAMPLES * 2))) return -1;
    if (!idle_started) {
        pthread_t t;
        if (pthread_create(&t, NULL, ao_idle_loop, NULL)) return -1;
        pthread_detach(t);
        idle_started = 1;
    }
    ao.on = 1;
    ao.fill = 0;
    return 0;
}

int IMP_AO_Disable(int dev)
{
    if (!DEV_OK(dev)) return -1;
    pthread_mutex_lock(&ao.lock);
    if (ao.hw) bm_hw_ao_close();
    ao.on = ao.chn_on = ao.fill = ao.hw = 0;
    pthread_mutex_unlock(&ao.lock);
    return 0;
}

int IMP_AO_EnableChn(int dev, int chn)
{
    if (!DEV_OK(dev) || chn != 0 || !ao.on) return -1;
    ao.chn_on = 1;
    return 0;
}

int IMP_AO_DisableChn(int dev, int chn)
{
    if (!DEV_OK(dev) || chn != 0) return -1;
    ao.chn_on = 0;
    return 0;
}

int IMP_AO_SendFrame(int dev, int chn, IMPAudioFrame *data, IMPBlock block)
{
    if (!DEV_OK(dev) || chn != 0 || !data || !ao.chn_on || data->len < 0)
        return -1;
    const int16_t *in = (const int16_t *)data->virAddr;
    int n = data->len / 2, per = ao.attr.numPerFrm, ret = 0;
    pthread_mutex_lock(&ao.lock);
    while (n > 0 && !ret) {
        int take = per - ao.fill;
        if (take > n) take = n;
        memcpy(ao.acc + ao.fill, in, take * 2);
        ao.fill += take;
        in += take;
        n -= take;
        if (ao.fill == per) {
            if (ao.mute) memset(ao.acc, 0, per * 2);
            else apply_gain(ao.acc, per, ao.vol_q12);
            ret = ao_play(ao.acc, block == BLOCK);
            ao.fill = 0;
        }
    }
    pthread_mutex_unlock(&ao.lock);
    return ret ? -1 : 0;
}

int IMP_AO_ClearChnBuf(int dev, int chn)
{
    if (!DEV_OK(dev) || chn != 0) return -1;
    pthread_mutex_lock(&ao.lock);
    ao.fill = 0;
    int ret = ao.hw ? bm_hw_ao_flush() : 0;
    pthread_mutex_unlock(&ao.lock);
    return ret ? -1 : 0;
}

/* Ingenic: wait until what was sent has played. Pad the last partial frame
   with silence so it is played too. */
int IMP_AO_FlushChnBuf(int dev, int chn)
{
    if (!DEV_OK(dev) || chn != 0 || !ao.on) return -1;
    pthread_mutex_lock(&ao.lock);
    int ret = 0;
    if (ao.fill) {
        memset(ao.acc + ao.fill, 0, (ao.attr.numPerFrm - ao.fill) * 2);
        apply_gain(ao.acc, ao.fill, ao.mute ? 0 : ao.vol_q12);
        ret = ao_play(ao.acc, 1);
        ao.fill = 0;
    }
    pthread_mutex_unlock(&ao.lock);
    return ret ? -1 : 0;
}

int IMP_AO_SetVol(int dev, int chn, int vol)
{
    if (!DEV_OK(dev) || chn != 0) return -1;
    ao.vol = vol < -30 ? -30 : vol > 120 ? 120 : vol;
    ao.vol_q12 = scale_q12(ao.vol);
    return 0;
}

int IMP_AO_GetVol(int dev, int chn, int *vol)
{
    if (!DEV_OK(dev) || chn != 0 || !vol) return -1;
    *vol = ao.vol;
    return 0;
}

int IMP_AO_SetGain(int dev, int chn, int gain)
{
    if (!DEV_OK(dev) || chn != 0 || gain < 0 || gain > 31) return -1;
    ao.gain = gain;
    return 0;
}

int IMP_AO_SetVolMute(int dev, int chn, int mute)
{
    if (!DEV_OK(dev) || chn != 0) return -1;
    ao.mute = !!mute;
    return 0;
}

/* ---------------- G.711 ---------------- */

static uint8_t alaw_enc(int16_t pcm)
{
    int sign = (pcm >> 8) & 0x80, v = pcm, seg, mant;
    if (sign) v = -v - 1;
    if (v > 32635) v = 32635;
    if (v >= 256) {
        seg = 1;
        for (int t = v >> 8; t > 1; t >>= 1) seg++;
        if (seg > 7) seg = 7;
        mant = (v >> (seg + 3)) & 0x0f;
    } else {
        seg = 0;
        mant = v >> 4;
    }
    return (uint8_t)((sign ^ 0x80) | (seg << 4) | mant) ^ 0x55;
}

static int16_t alaw_dec(uint8_t a)
{
    a ^= 0x55;
    int t = (a & 0x0f) << 4, seg = (a & 0x70) >> 4;
    if (seg == 0) t += 8;
    else t = (t + 0x108) << (seg - 1);
    return (a & 0x80) ? t : -t;
}

static uint8_t ulaw_enc(int16_t pcm)
{
    const int BIAS = 0x84, CLIP = 32635;
    int sign = (pcm >> 8) & 0x80, v = pcm;
    if (sign) v = -v;
    if (v > CLIP) v = CLIP;
    v += BIAS;
    int exp = 7;
    for (int mask = 0x4000; !(v & mask) && exp > 0; mask >>= 1) exp--;
    int mant = (v >> (exp + 3)) & 0x0f;
    return (uint8_t)~(sign | (exp << 4) | mant);
}

static int16_t ulaw_dec(uint8_t u)
{
    u = ~u;
    int t = ((u & 0x0f) << 3) + 0x84;
    t <<= (u & 0x70) >> 4;
    return (u & 0x80) ? (0x84 - t) : (t - 0x84);
}

/* ---------------- AENC ---------------- */

#define ENC_MAX 4
#define CODEC_MAX 8

static IMPAudioEncEncoder encoders[CODEC_MAX];
static IMPAudioDecDecoder decoders[CODEC_MAX];

static struct {
    int on, type, ready;
    uint8_t *buf;
    int len;
    int64_t ts;
    int seq;
} aenc[ENC_MAX];

int IMP_AENC_RegisterEncoder(int *handle, IMPAudioEncEncoder *enc)
{
    if (!handle || !enc) return -1;
    for (int i = 0; i < CODEC_MAX; i++)
        if (!encoders[i].encoderFrm) {
            encoders[i] = *enc;
            *handle = PT_MAX + i;
            return 0;
        }
    return -1;
}

int IMP_AENC_UnRegisterEncoder(int *handle)
{
    if (!handle) return -1;
    int i = *handle - PT_MAX;
    if (i < 0 || i >= CODEC_MAX) return -1;
    memset(&encoders[i], 0, sizeof(encoders[i]));
    return 0;
}

int IMP_AENC_CreateChn(int c, IMPAudioEncChnAttr *attr)
{
    if (c < 0 || c >= ENC_MAX || !attr || aenc[c].on) return -1;
    int t = attr->type;
    if (t != PT_G711A && t != PT_G711U && t != PT_PCM &&
        !(t >= PT_MAX && t < PT_MAX + CODEC_MAX && encoders[t - PT_MAX].encoderFrm))
        return -1;
    if (!aenc[c].buf && !(aenc[c].buf = alloc32(MAX_SAMPLES * 2 + 1024)))
        return -1;
    aenc[c].on = 1;
    aenc[c].type = t;
    aenc[c].ready = 0;
    return 0;
}

int IMP_AENC_DestroyChn(int c)
{
    if (c < 0 || c >= ENC_MAX) return -1;
    aenc[c].on = aenc[c].ready = 0;
    return 0;
}

int IMP_AENC_SendFrame(int c, IMPAudioFrame *frm)
{
    if (c < 0 || c >= ENC_MAX || !aenc[c].on || !frm || frm->len < 0) return -1;
    const int16_t *in = (const int16_t *)frm->virAddr;
    int n = frm->len / 2;
    if (n > MAX_SAMPLES) n = MAX_SAMPLES;
    uint8_t *out = aenc[c].buf;
    switch (aenc[c].type) {
    case PT_G711A: for (int i = 0; i < n; i++) out[i] = alaw_enc(in[i]); aenc[c].len = n; break;
    case PT_G711U: for (int i = 0; i < n; i++) out[i] = ulaw_enc(in[i]); aenc[c].len = n; break;
    case PT_PCM: memcpy(out, in, n * 2); aenc[c].len = n * 2; break;
    default: {
        IMPAudioEncEncoder *e = &encoders[aenc[c].type - PT_MAX];
        int len = 0;
        if (e->encoderFrm(NULL, frm, out, &len) || len < 0) return -1;
        aenc[c].len = len;
    }
    }
    aenc[c].ts = frm->timeStamp;
    aenc[c].ready = 1;
    return 0;
}

int IMP_AENC_PollingStream(int c, unsigned int timeout_ms)
{
    (void)timeout_ms;
    if (c < 0 || c >= ENC_MAX || !aenc[c].on) return -1;
    return aenc[c].ready ? 0 : -1;
}

int IMP_AENC_GetStream(int c, IMPAudioStream *s, IMPBlock block)
{
    (void)block;
    if (c < 0 || c >= ENC_MAX || !s || !aenc[c].on || !aenc[c].ready) return -1;
    s->stream = aenc[c].buf;
    s->phyAddr = 0;
    s->len = aenc[c].len;
    s->timeStamp = aenc[c].ts;
    s->seq = aenc[c].seq++;
    return 0;
}

int IMP_AENC_ReleaseStream(int c, IMPAudioStream *s)
{
    (void)s;
    if (c < 0 || c >= ENC_MAX) return -1;
    aenc[c].ready = 0;
    return 0;
}

/* ---------------- ADEC ---------------- */

#define DEC_MAX 4

static struct {
    int on, type, ready, opened;
    int16_t *buf;
    int len;
    int64_t ts;
    int seq;
} adec[DEC_MAX];

int IMP_ADEC_RegisterDecoder(int *handle, IMPAudioDecDecoder *dec)
{
    if (!handle || !dec) return -1;
    for (int i = 0; i < CODEC_MAX; i++)
        if (!decoders[i].decodeFrm) {
            decoders[i] = *dec;
            *handle = PT_MAX + i;
            return 0;
        }
    return -1;
}

int IMP_ADEC_UnRegisterDecoder(int *handle)
{
    if (!handle) return -1;
    int i = *handle - PT_MAX;
    if (i < 0 || i >= CODEC_MAX) return -1;
    memset(&decoders[i], 0, sizeof(decoders[i]));
    return 0;
}

#define DEC_BUF (16384 * 2)

int IMP_ADEC_CreateChn(int c, IMPAudioDecChnAttr *attr)
{
    if (c < 0 || c >= DEC_MAX || !attr || adec[c].on) return -1;
    int t = attr->type;
    if (t != PT_G711A && t != PT_G711U && t != PT_PCM &&
        !(t >= PT_MAX && t < PT_MAX + CODEC_MAX && decoders[t - PT_MAX].decodeFrm))
        return -1;
    if (!adec[c].buf && !(adec[c].buf = alloc32(DEC_BUF))) return -1;
    adec[c].on = 1;
    adec[c].type = t;
    adec[c].ready = adec[c].opened = 0;
    return 0;
}

int IMP_ADEC_DestroyChn(int c)
{
    if (c < 0 || c >= DEC_MAX) return -1;
    int t = adec[c].type;
    if (adec[c].opened && t >= PT_MAX && decoders[t - PT_MAX].closeDecoder)
        decoders[t - PT_MAX].closeDecoder(NULL);
    adec[c].on = adec[c].ready = adec[c].opened = 0;
    return 0;
}

int IMP_ADEC_SendStream(int c, IMPAudioStream *s, IMPBlock block)
{
    (void)block;
    if (c < 0 || c >= DEC_MAX || !adec[c].on || !s || s->len < 0) return -1;
    int16_t *out = adec[c].buf;
    int n = s->len;
    switch (adec[c].type) {
    case PT_G711A:
        if (n > DEC_BUF / 2) n = DEC_BUF / 2;
        for (int i = 0; i < n; i++) out[i] = alaw_dec(s->stream[i]);
        adec[c].len = n * 2;
        break;
    case PT_G711U:
        if (n > DEC_BUF / 2) n = DEC_BUF / 2;
        for (int i = 0; i < n; i++) out[i] = ulaw_dec(s->stream[i]);
        adec[c].len = n * 2;
        break;
    case PT_PCM:
        if (n > DEC_BUF) n = DEC_BUF;
        memcpy(out, s->stream, n);
        adec[c].len = n;
        break;
    default: {
        IMPAudioDecDecoder *d = &decoders[adec[c].type - PT_MAX];
        /* the decoder keeps per-thread state: open it on the thread that
           decodes */
        if (!adec[c].opened) {
            if (d->openDecoder && d->openDecoder(NULL, NULL)) return -1;
            adec[c].opened = 1;
        }
        int len = DEC_BUF, chns = 1;
        if (d->decodeFrm(NULL, s->stream, s->len, (unsigned short *)out, &len,
            &chns) || len < 0)
            return -1;
        adec[c].len = len > DEC_BUF ? DEC_BUF : len;
    }
    }
    adec[c].ts = s->timeStamp;
    adec[c].ready = 1;
    return 0;
}

int IMP_ADEC_PollingStream(int c, unsigned int timeout_ms)
{
    (void)timeout_ms;
    if (c < 0 || c >= DEC_MAX || !adec[c].on) return -1;
    return adec[c].ready ? 0 : -1;
}

int IMP_ADEC_GetStream(int c, IMPAudioStream *s, IMPBlock block)
{
    (void)block;
    if (c < 0 || c >= DEC_MAX || !s || !adec[c].on || !adec[c].ready) return -1;
    s->stream = (uint8_t *)adec[c].buf;
    s->phyAddr = 0;
    s->len = adec[c].len;
    s->timeStamp = adec[c].ts;
    s->seq = adec[c].seq++;
    return 0;
}

int IMP_ADEC_ReleaseStream(int c, IMPAudioStream *s)
{
    (void)s;
    if (c < 0 || c >= DEC_MAX) return -1;
    adec[c].ready = 0;
    return 0;
}
