/*
 * Test bench: a stand-in for the HiSilicon MPI (libmpi.so, libisp.so and
 * the ISP algorithm libraries), so libimp.so and prudynt can run on the
 * build machine.
 *
 *  VENC  hands out a recorded H.264 stream (or a JPEG) at the channel's
 *        frame rate, one pack per NAL like the real MPI, some with a
 *        non-zero offset and some with three-byte start codes.
 *  AI    a 1 kHz tone at the configured rate.
 *  AO    appends what it is sent to $BANCO_OUT/ao.raw.
 *
 * It also checks how it is driven and logs "BANCO-ERROR ..." when the
 * library does something the real MPI would refuse (an encoder bound to a
 * VPSS channel of another size, a channel started before it is bound, ...).
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "hal/hisi/v4_aud.h"
#include "hal/hisi/v4_isp.h"
#include "hal/hisi/v4_sys.h"
#include "hal/hisi/v4_vb.h"
#include "hal/hisi/v4_venc.h"
#include "hal/hisi/v4_vi.h"
#include "hal/hisi/v4_vpss.h"

/* Divinus' headers declare these for its ISP glue; the bench does not use
   them but the headers need them defined somewhere. */
void *(*fnIsp_Malloc)(unsigned long);

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[fakempi] ");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

#define BAD(...) say("BANCO-ERROR " __VA_ARGS__)

static uint64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static const char *data_dir(void)
{
    const char *d = getenv("BANCO_DATA");
    return d ? d : "/banco/data";
}

static const char *out_dir(void)
{
    const char *d = getenv("BANCO_OUT");
    return d ? d : "/banco/out";
}

/* ---------------- SYS / VB ---------------- */

static int sys_on, vb_on;

int HI_MPI_SYS_Init(void) { sys_on = 1; return 0; }
int HI_MPI_SYS_Exit(void) { sys_on = 0; return 0; }
int HI_MPI_SYS_GetChipId(unsigned int *chip) { *chip = 0x3518e300; return 0; }
int HI_MPI_SYS_SetConfig(unsigned int *w) { return 0; }
int HI_MPI_SYS_GetVersion(v4_sys_ver *v)
{
    memset(v, 0, sizeof(*v));
    strcpy(v->version, "HI_VERSION=fake-mpi");
    return 0;
}
int HI_MPI_SYS_GetVIVPSSMode(v4_sys_oper *m) { memset(m, 0, sizeof(v4_sys_oper) * 4); return 0; }
int HI_MPI_SYS_SetVIVPSSMode(v4_sys_oper *m) { return 0; }
int HI_MPI_SYS_GetCurPTS(unsigned long long *pts) { *pts = now_us(); return 0; }

int HI_MPI_VB_SetConfig(v4_vb_pool *p)
{
    unsigned long long total = 0;
    for (unsigned i = 0; i < p->count; i++) {
        total += (unsigned long long)p->comm[i].blockSize * p->comm[i].blockCnt;
        say("VB pool %u: %llu x %u", i, (unsigned long long)p->comm[i].blockSize,
            p->comm[i].blockCnt);
    }
    say("VB total %.1f MB", total / 1048576.0);
    /* the rack's MMZ is about 29 MB; leave room for the VENC buffers */
    if (total > 22ull * 1048576) BAD("VB pools take %.1f MB", total / 1048576.0);
    return 0;
}
int HI_MPI_VB_Init(void) { vb_on = 1; return 0; }
int HI_MPI_VB_Exit(void) { vb_on = 0; return 0; }
int HI_MPI_VB_SetSupplementConfig(v4_vb_supl *v) { return 0; }

/* ---------------- VI / ISP ---------------- */

int HI_MPI_VI_SetDevAttr(int d, v4_vi_dev *c) { return sys_on ? 0 : -1; }
int HI_MPI_VI_EnableDev(int d) { return 0; }
int HI_MPI_VI_DisableDev(int d) { return 0; }
int HI_MPI_VI_SetDevBindPipe(int d, v4_vi_bind *b) { return 0; }
int HI_MPI_VI_CreatePipe(int p, v4_vi_pipe *c)
{
    say("VI pipe %ux%u", c->maxSize.width, c->maxSize.height);
    return 0;
}
int HI_MPI_VI_DestroyPipe(int p) { return 0; }
int HI_MPI_VI_StartPipe(int p) { return 0; }
int HI_MPI_VI_StopPipe(int p) { return 0; }
int HI_MPI_VI_SetChnAttr(int p, int c, v4_vi_chn *a) { return 0; }
int HI_MPI_VI_EnableChn(int p, int c) { return 0; }
int HI_MPI_VI_DisableChn(int p, int c) { return 0; }

static pthread_mutex_t isp_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t isp_cond = PTHREAD_COND_INITIALIZER;
static int isp_state; /* 0 idle, 1 running, 2 asked to stop */

int HI_MPI_ISP_MemInit(int p) { return 0; }
static int isp_fps;
int HI_MPI_ISP_SetPubAttr(int p, v4_isp_dev *c)
{
    if (isp_fps && (int)c->framerate != isp_fps) say("ISP: sensor at %d fps", (int)c->framerate);
    isp_fps = (int)c->framerate;
    return 0;
}
int HI_MPI_ISP_Init(int p) { return 0; }
int HI_MPI_ISP_Run(int p)
{
    pthread_mutex_lock(&isp_lock);
    isp_state = 1;
    while (isp_state == 1) pthread_cond_wait(&isp_cond, &isp_lock);
    isp_state = 0;
    pthread_mutex_unlock(&isp_lock);
    return 0;
}
int HI_MPI_ISP_Exit(int p)
{
    pthread_mutex_lock(&isp_lock);
    if (isp_state == 1) isp_state = 2;
    pthread_cond_broadcast(&isp_cond);
    pthread_mutex_unlock(&isp_lock);
    return 0;
}
int HI_MPI_AE_Register(int p, v4_isp_alg *l) { return 0; }
int HI_MPI_AE_UnRegister(int p, v4_isp_alg *l) { return 0; }
int HI_MPI_AWB_Register(int p, v4_isp_alg *l) { return 0; }
int HI_MPI_AWB_UnRegister(int p, v4_isp_alg *l) { return 0; }
int HI_MPI_ISP_IrAutoRunOnce(int p, void *a) { return 0; }
int ISP_AlgRegisterDehaze(int p) { return 0; }
int ISP_AlgRegisterDrc(int p) { return 0; }
int ISP_AlgRegisterLdci(int p) { return 0; }

/* ISP_CSC_ATTR_S: bEnable, enColorGamut, then hue, luma, contrast, saturation */
static uint8_t csc[256] = { 1, 0, 0, 0, 0, 0, 0, 0, 50, 50, 50, 50 };
int HI_MPI_ISP_GetCSCAttr(int p, void *a) { memcpy(a, csc, sizeof(csc)); return 0; }
int HI_MPI_ISP_SetCSCAttr(int p, const void *a)
{
    memcpy(csc, a, sizeof(csc));
    say("CSC hue %u luma %u contrast %u saturation %u", csc[8], csc[9], csc[10], csc[11]);
    return 0;
}

/* ISP_EXP_INFO_S of the Hi3516CV500/EV200 SDK, the fields the library reads:
 * u32 ExpTime (us), Short, Median, Long, AGain, DGain, AGainSF, DGainSF,
 * ISPDGain (1024 = 1x), Exposure, ..., u8 AveLum at 4144, u32 LinesPer500ms
 * at 4148. The scene is the bench's: $BANCO_OUT/escena holding "noche" is a
 * dark one (long exposure, high gain), anything else daylight. The sensor
 * here has 1125 lines a frame. */
int HI_MPI_ISP_QueryExposureInfo(int p, void *a)
{
    char path[256], scene[16] = "";
    snprintf(path, sizeof(path), "%s/escena", out_dir());
    FILE *f = fopen(path, "r");
    if (f) { if (!fgets(scene, sizeof(scene), f)) scene[0] = 0; fclose(f); }
    int night = !strncmp(scene, "noche", 5);
    uint32_t *u = a;
    memset(a, 0, 4160);
    int fps = isp_fps > 0 ? isp_fps : 25;
    u[0] = night ? 60000 : 1000;            /* ExpTime, us */
    u[4] = night ? 16 * 1024 : 1024;        /* AGain */
    u[5] = 1024;                            /* DGain */
    u[8] = night ? 2 * 1024 : 1024;         /* ISPDGain */
    uint32_t lines500 = (uint32_t)fps * 1125 / 2;
    memcpy((char *)a + 4148, &lines500, 4);
    return 0;
}

/* White balance: the R/B gains move with the colour of the light. The dark
   scene is lit by the camera's IR (one colour); the bright one by day. */
int HI_MPI_ISP_QueryWBInfo(int p, void *a)
{
    char path[256], scene[16] = "";
    snprintf(path, sizeof(path), "%s/escena", out_dir());
    FILE *f = fopen(path, "r");
    if (f) { if (!fgets(scene, sizeof(scene), f)) scene[0] = 0; fclose(f); }
    int night = !strncmp(scene, "noche", 5);
    uint16_t *u = a;
    memset(a, 0, 64);
    u[0] = night ? 400 : 470;   /* R */
    u[1] = u[2] = 256;          /* Gr, Gb */
    u[3] = night ? 400 : 520;   /* B */
    u[5] = night ? 2800 : 5200; /* colour temperature */
    return 0;
}

/* ---------------- VPSS ---------------- */

#define NCHN 4
static struct { int set, on, w, h, fps; } vpss[NCHN];
static int vpss_grp;

int HI_MPI_VPSS_CreateGrp(int g, v4_vpss_grp *c) { vpss_grp = 1; return 0; }
int HI_MPI_VPSS_DestroyGrp(int g) { vpss_grp = 0; return 0; }
int HI_MPI_VPSS_ResetGrp(int g) { return 0; }
int HI_MPI_VPSS_SetGrpAttr(int g, v4_vpss_grp *c) { return 0; }
int HI_MPI_VPSS_StartGrp(int g) { return 0; }
int HI_MPI_VPSS_StopGrp(int g) { return 0; }
int HI_MPI_VPSS_SetChnAttr(int g, int c, v4_vpss_chn *a)
{
    if (c < 0 || c >= NCHN || !vpss_grp) return -1;
    if (a->srcFps != isp_fps) BAD("VPSS %d told the sensor gives %d fps, it gives %d", c, a->srcFps, isp_fps);
    if (a->dstFps > a->srcFps) BAD("VPSS %d asks %d fps from %d", c, a->dstFps, a->srcFps);
    if (vpss[c].on && (vpss[c].w != (int)a->dest.width || vpss[c].h != (int)a->dest.height))
        BAD("VPSS %d resized while enabled", c);
    vpss[c].set = 1;
    vpss[c].w = a->dest.width;
    vpss[c].h = a->dest.height;
    vpss[c].fps = a->dstFps;
    say("VPSS %d: %dx%d @ %d (from %d) mirror %d flip %d", c, vpss[c].w,
        vpss[c].h, a->dstFps, a->srcFps, a->mirror, a->flip);
    return 0;
}
int HI_MPI_VPSS_EnableChn(int g, int c)
{
    if (c < 0 || c >= NCHN || !vpss[c].set) { BAD("VPSS %d enabled unset", c); return -1; }
    vpss[c].on = 1;
    return 0;
}
int HI_MPI_VPSS_DisableChn(int g, int c)
{
    if (c >= 0 && c < NCHN) vpss[c].on = 0;
    return 0;
}

/* ---------------- VENC ---------------- */

typedef struct { uint8_t *p; uint32_t len; int type; } nal;
typedef struct { int first, count; } au;

typedef struct {
    uint8_t *buf;
    size_t len;
    nal *nals;
    int nnal;
    au *aus;
    int nau;
} clip;

static clip clips[4]; /* main, sub, jpeg, main H.265 */
static pthread_once_t clips_once = PTHREAD_ONCE_INIT;

static int load_file(const char *name, clip *c)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/%s", data_dir(), name);
    FILE *f = fopen(path, "rb");
    if (!f) { say("cannot open %s", path); return -1; }
    fseek(f, 0, SEEK_END);
    c->len = ftell(f);
    fseek(f, 0, SEEK_SET);
    c->buf = malloc(c->len + 16);
    if (fread(c->buf, 1, c->len, f) != c->len) { fclose(f); return -1; }
    fclose(f);
    return 0;
}

static void split_nals(clip *c, int hevc)
{
    size_t i = 0;
    c->nals = calloc(c->len / 4 + 1, sizeof(nal));
    c->aus = calloc(c->len / 4 + 1, sizeof(au));
    long start = -1;
    while (i + 3 <= c->len) {
        if (!c->buf[i] && !c->buf[i + 1] &&
            (c->buf[i + 2] == 1 || (i + 3 < c->len && !c->buf[i + 2] && c->buf[i + 3] == 1))) {
            if (start >= 0) c->nals[c->nnal - 1].len = i - start;
            start = i;
            int sc = c->buf[i + 2] == 1 ? 3 : 4;
            c->nals[c->nnal].p = c->buf + i;
            c->nals[c->nnal].type = hevc ? (c->buf[i + sc] >> 1) & 0x3f : c->buf[i + sc] & 0x1f;
            c->nnal++;
            i += sc;
        } else i++;
    }
    if (start >= 0) c->nals[c->nnal - 1].len = c->len - start;
    /* access units: non-VCL NALs, then one VCL NAL (single-slice frames) */
    int first = 0;
    for (int n = 0; n < c->nnal; n++) {
        int t = c->nals[n].type;
        if (hevc ? t < 32 : (t == 1 || t == 5)) {
            c->aus[c->nau].first = first;
            c->aus[c->nau].count = n - first + 1;
            c->nau++;
            first = n + 1;
        }
    }
}

static void load_clips(void)
{
    if (!load_file("main.264", &clips[0])) split_nals(&clips[0], 0);
    if (!load_file("sub.264", &clips[1])) split_nals(&clips[1], 0);
    if (!load_file("main.265", &clips[3])) split_nals(&clips[3], 1);
    if (!load_file("snap.jpg", &clips[2])) {
        clips[2].nals = calloc(1, sizeof(nal));
        clips[2].aus = calloc(1, sizeof(au));
        clips[2].nals[0] = (nal){ clips[2].buf, clips[2].len, 0 };
        clips[2].nnal = clips[2].nau = 1;
        clips[2].aus[0] = (au){ 0, 1 };
    }
    for (int i = 0; i < 4; i++)
        say("clip %d: %d NALs, %d frames", i, clips[i].nnal, clips[i].nau);
}

typedef struct {
    int created, recv, bound, vpss, fd[2], fps, w, h, codec;
    int cur;            /* next access unit */
    int pending;        /* ticks not yet read */
    int out;            /* stream handed out, not released */
    int idr;            /* restart from the first IDR */
    int frames;
    pthread_t tick;
    pthread_mutex_t m;
    clip *src;
    v4_venc_chn attr;
} venc_t;

static venc_t venc[16];

static int vpss_of_venc(int c)
{
    return venc[c].bound ? venc[c].vpss : -1;
}

static void *ticker(void *arg)
{
    venc_t *v = arg;
    while (v->created) {
        int fps = v->fps > 0 ? v->fps : 25;
        usleep(1000000 / fps);
        pthread_mutex_lock(&v->m);
        if (v->recv && v->bound && v->pending < 8) {
            v->pending++;
            char b = 1;
            if (write(v->fd[1], &b, 1) < 0) {}
        }
        pthread_mutex_unlock(&v->m);
    }
    return NULL;
}

int HI_MPI_VENC_CreateChn(int c, v4_venc_chn *a)
{
    pthread_once(&clips_once, load_clips);
    if (c < 0 || c >= 16 || venc[c].created) return -1;
    venc_t *v = &venc[c];
    memset(v, 0, sizeof(*v));
    pthread_mutex_init(&v->m, NULL);
    v->attr = *a;
    v->codec = a->attrib.codec;
    v->w = a->attrib.pic.width;
    v->h = a->attrib.pic.height;
    if (a->attrib.maxPic.width != a->attrib.pic.width) BAD("VENC %d maxPic != pic", c);
    unsigned gop = 0; /* frames from one I frame to the next */
    switch (a->rate.mode) {
    case V4_VENC_RATEMODE_H264CBR: v->fps = a->rate.h264Cbr.dstFps; gop = a->rate.h264Cbr.gop; break;
    case V4_VENC_RATEMODE_H264VBR: v->fps = a->rate.h264Vbr.dstFps; gop = a->rate.h264Vbr.gop; break;
    case V4_VENC_RATEMODE_H264AVBR: v->fps = a->rate.h264Avbr.dstFps; gop = a->rate.h264Avbr.gop; break;
    case V4_VENC_RATEMODE_H264QP: v->fps = a->rate.h264Qp.dstFps; gop = a->rate.h264Qp.gop; break;
    case V4_VENC_RATEMODE_MJPGQP: v->fps = a->rate.mjpgQp.dstFps; break;
    case V4_VENC_RATEMODE_H265CBR: v->fps = a->rate.h265Cbr.dstFps; gop = a->rate.h265Cbr.gop; break;
    case V4_VENC_RATEMODE_H265VBR: v->fps = a->rate.h265Vbr.dstFps; gop = a->rate.h265Vbr.gop; break;
    case V4_VENC_RATEMODE_H265AVBR: v->fps = a->rate.h265Avbr.dstFps; gop = a->rate.h265Avbr.gop; break;
    case V4_VENC_RATEMODE_H265QP: v->fps = a->rate.h265Qp.dstFps; gop = a->rate.h265Qp.gop; break;
    default: v->fps = 25; break;
    }
    if (v->codec == V4_VENC_CODEC_MJPG || v->codec == V4_VENC_CODEC_JPEG) v->src = &clips[2];
    else if (v->codec == V4_VENC_CODEC_H264) v->src = v->w >= 1280 ? &clips[0] : &clips[1];
    else if (v->codec == V4_VENC_CODEC_H265) v->src = &clips[3];
    else { BAD("VENC %d codec %d not in the bench", c, v->codec); return -1; }
    if (!v->src->nau) { BAD("VENC %d: no clip", c); return -1; }
    if (pipe(v->fd)) return -1;
    fcntl(v->fd[0], F_SETFL, O_NONBLOCK);
    v->created = 1;
    pthread_create(&v->tick, NULL, ticker, v);
    say("VENC %d: codec %d %dx%d @ %d, gop %u, rate mode %d, profile %u", c, v->codec,
        v->w, v->h, v->fps, gop, a->rate.mode, a->attrib.profile);
    return 0;
}

int HI_MPI_VENC_DestroyChn(int c)
{
    if (c < 0 || c >= 16 || !venc[c].created) return -1;
    venc_t *v = &venc[c];
    if (v->recv) BAD("VENC %d destroyed while receiving", c);
    if (v->bound) BAD("VENC %d destroyed while bound", c);
    v->created = 0;
    pthread_join(v->tick, NULL);
    close(v->fd[0]);
    close(v->fd[1]);
    say("VENC %d destroyed after %d frames", c, v->frames);
    return 0;
}

int HI_MPI_VENC_GetChnAttr(int c, v4_venc_chn *a)
{
    if (c < 0 || c >= 16 || !venc[c].created) return -1;
    *a = venc[c].attr;
    return 0;
}

int HI_MPI_VENC_SetChnAttr(int c, v4_venc_chn *a)
{
    if (c < 0 || c >= 16 || !venc[c].created) return -1;
    if (a->attrib.pic.width != venc[c].attr.attrib.pic.width)
        BAD("VENC %d resized through SetChnAttr", c);
    venc[c].attr = *a;
    switch (a->rate.mode) {
    case V4_VENC_RATEMODE_H264CBR: venc[c].fps = a->rate.h264Cbr.dstFps;
        say("VENC %d: CBR %u kbps @ %u", c, a->rate.h264Cbr.maxBitrate, venc[c].fps); break;
    case V4_VENC_RATEMODE_H264VBR: venc[c].fps = a->rate.h264Vbr.dstFps;
        say("VENC %d: VBR max %u kbps @ %u", c, a->rate.h264Vbr.maxBitrate, venc[c].fps); break;
    case V4_VENC_RATEMODE_H264AVBR: venc[c].fps = a->rate.h264Avbr.dstFps;
        say("VENC %d: AVBR max %u kbps @ %u", c, a->rate.h264Avbr.maxBitrate, venc[c].fps); break;
    case V4_VENC_RATEMODE_H265AVBR: venc[c].fps = a->rate.h265Avbr.dstFps;
        say("VENC %d: H.265 AVBR max %u kbps @ %u", c, a->rate.h265Avbr.maxBitrate, venc[c].fps); break;
    default: break;
    }
    return 0;
}

int HI_MPI_VENC_GetChnParam(int c, v4_venc_para *p) { memset(p, 0, sizeof(*p)); return 0; }
int HI_MPI_VENC_SetChnParam(int c, v4_venc_para *p)
{
    say("VENC %d: grayscale %d", c, p->grayscaleOn);
    return 0;
}
int HI_MPI_VENC_GetJpegParam(int c, v4_venc_jpg *p) { memset(p, 0, sizeof(*p)); return 0; }
int HI_MPI_VENC_SetJpegParam(int c, v4_venc_jpg *p) { return 0; }
int HI_MPI_VENC_ResetChn(int c) { return 0; }

int HI_MPI_VENC_StartRecvFrame(int c, int *count)
{
    if (c < 0 || c >= 16 || !venc[c].created) return -1;
    if (!venc[c].bound) BAD("VENC %d started before it is bound", c);
    venc[c].recv = 1;
    return 0;
}

int HI_MPI_VENC_StopRecvFrame(int c)
{
    if (c < 0 || c >= 16 || !venc[c].created) return -1;
    venc[c].recv = 0;
    return 0;
}

int HI_MPI_VENC_GetFd(int c)
{
    return (c >= 0 && c < 16 && venc[c].created) ? venc[c].fd[0] : -1;
}

int HI_MPI_VENC_CloseFd(int c) { return 0; }

int HI_MPI_VENC_RequestIDR(int c, int instant)
{
    if (c < 0 || c >= 16 || !venc[c].created) return -1;
    venc[c].idr = 1;
    return 0;
}

int HI_MPI_VENC_QueryStatus(int c, v4_venc_stat *s)
{
    if (c < 0 || c >= 16 || !venc[c].created) return -1;
    venc_t *v = &venc[c];
    memset(s, 0, sizeof(*s));
    pthread_mutex_lock(&v->m);
    if (v->idr) {
        /* the clip starts with an IDR access unit */
        v->cur = 0;
        v->idr = 0;
    }
    if (v->pending) s->curPacks = v->src->aus[v->cur % v->src->nau].count;
    s->leftFrames = v->pending;
    pthread_mutex_unlock(&v->m);
    return 0;
}

int HI_MPI_VENC_GetStream(int c, v4_venc_strm *st, unsigned int timeout)
{
    if (c < 0 || c >= 16 || !venc[c].created) return -1;
    venc_t *v = &venc[c];
    pthread_mutex_lock(&v->m);
    if (!v->pending) { pthread_mutex_unlock(&v->m); return -1; }
    if (v->out) BAD("VENC %d: GetStream with a stream not released", c);
    au *a = &v->src->aus[v->cur % v->src->nau];
    if (st->count != (unsigned)a->count) BAD("VENC %d: asked %u packs, frame has %d", c, st->count, a->count);
    uint64_t pts = now_us();
    unsigned n = st->count < (unsigned)a->count ? st->count : (unsigned)a->count;
    for (unsigned i = 0; i < n; i++) {
        nal *x = &v->src->nals[a->first + i];
        v4_venc_pack *p = &st->packet[i];
        memset(p, 0, sizeof(*p));
        /* odd packs: data points before the NAL, offset says where it starts */
        unsigned off = (i & 1) ? 2 : 0;
        p->data = x->p - off;
        p->offset = off;
        p->length = x->len + off;
        p->timestamp = pts;
        if (v->codec == V4_VENC_CODEC_H265) p->naluType.h265Nalu = x->type;
        else p->naluType.h264Nalu = x->type;
        p->endFrame = i == n - 1;
    }
    st->count = n;
    st->sequence = v->frames;
    v->cur++;
    v->pending--;
    v->frames++;
    v->out = 1;
    char b;
    if (read(v->fd[0], &b, 1) < 0) {}
    pthread_mutex_unlock(&v->m);
    return 0;
}

int HI_MPI_VENC_ReleaseStream(int c, v4_venc_strm *st)
{
    if (c < 0 || c >= 16 || !venc[c].created) return -1;
    if (!venc[c].out) BAD("VENC %d: release without a stream", c);
    venc[c].out = 0;
    return 0;
}

int HI_MPI_SYS_Bind(v4_sys_bind *s, v4_sys_bind *d)
{
    if (s->module == V4_SYS_MOD_VPSS && d->module == V4_SYS_MOD_VENC) {
        int c = d->channel, p = s->channel;
        if (c < 0 || c >= 16 || !venc[c].created) { BAD("bind to VENC %d not created", c); return -1; }
        if (p < 0 || p >= NCHN || !vpss[p].set) { BAD("bind from VPSS %d not set", p); return -1; }
        if (vpss[p].w != venc[c].w || vpss[p].h != venc[c].h)
            BAD("VPSS %d is %dx%d, VENC %d is %dx%d", p, vpss[p].w, vpss[p].h, c, venc[c].w, venc[c].h);
        if (venc[c].bound) BAD("VENC %d bound twice", c);
        venc[c].bound = 1;
        venc[c].vpss = p;
        say("bind VPSS %d -> VENC %d", p, c);
    }
    return 0;
}

int HI_MPI_SYS_UnBind(v4_sys_bind *s, v4_sys_bind *d)
{
    if (s->module == V4_SYS_MOD_VPSS && d->module == V4_SYS_MOD_VENC) {
        int c = d->channel;
        if (c < 0 || c >= 16 || !venc[c].bound) { BAD("unbind VENC %d not bound", c); return -1; }
        venc[c].bound = 0;
        say("unbind VPSS %d -> VENC %d", s->channel, c);
    }
    return 0;
}

/* ---------------- audio ---------------- */

static v4_aud_cnf ai_cfg, ao_cfg;
static int ai_on, ao_on;
static int16_t ai_buf[8192];
static uint64_t ai_next;
static unsigned ai_seq, ai_phase;
static FILE *ao_file;

int HI_MPI_AI_SetPubAttr(int d, v4_aud_cnf *c)
{
    if (c->packNumPerFrm < 80 || c->packNumPerFrm > 2048) BAD("AI frame of %u samples", c->packNumPerFrm);
    ai_cfg = *c;
    say("AI %d Hz, %u samples a frame", c->rate, c->packNumPerFrm);
    return 0;
}
int HI_MPI_AI_Enable(int d) { ai_on = 1; ai_next = now_us(); return 0; }
int HI_MPI_AI_Disable(int d) { ai_on = 0; return 0; }
int HI_MPI_AI_EnableChn(int d, int c) { return ai_on ? 0 : -1; }
int HI_MPI_AI_DisableChn(int d, int c) { return 0; }
int HI_MPI_AI_GetFrame(int d, int c, v4_aud_frm *f, v4_aud_efrm *e, int ms)
{
    if (!ai_on) return -1;
    unsigned n = ai_cfg.packNumPerFrm;
    uint64_t frame_us = (uint64_t)n * 1000000 / ai_cfg.rate, t = now_us();
    if (t < ai_next) {
        if (ms == 0) return -1;
        usleep(ai_next - t);
    }
    ai_next += frame_us;
    /* A room as the cameras hear it, in cycles of 8 s: 2 s of "voice" (1 kHz,
       -44 dBFS RMS, a distant speaker), 2 s without, half a second of a shout
       (500 Hz, -11 dBFS RMS) and 3.5 s without; always a 20 Hz rumble
       (-33 dBFS RMS) on a DC offset, and a faint hiss (about -75 dBFS). The
       microphone chain must lift the voice, cap the shout without losing the
       voice's gain, drop the rumble and leave the quiet quiet (banco.sh,
       "cadena del micro"). */
    static uint32_t lcg = 1;
    for (unsigned i = 0; i < n; i++, ai_phase++) {
        double t = (double)ai_phase / ai_cfg.rate, c = fmod(t, 8.0);
        double v = c < 2.0 ? 300 * sin(2 * M_PI * 1000.0 * t)
                 : c >= 4.0 && c < 4.5 ? 12000 * sin(2 * M_PI * 500.0 * t) : 0;
        lcg = lcg * 1664525u + 1013904223u;
        ai_buf[i] = (int16_t)(v + 1000 * sin(2 * M_PI * 20.0 * t) + 200 + (int)(lcg >> 24) % 21 - 10);
    }
    memset(f, 0, sizeof(*f));
    f->bit = V4_AUD_BIT_16;
    f->addr[0] = (char *)ai_buf;
    f->length = n * 2;
    f->timestamp = ai_next - frame_us; /* when the frame was captured */
    f->sequence = ai_seq++;
    return 0;
}
int HI_MPI_AI_ReleaseFrame(int d, int c, v4_aud_frm *f, v4_aud_efrm *e) { return 0; }
/* The talk VQE: what burbumara-imp asks for, as the SDK's 0x80-byte
   AI_TALKVQE_CONFIG_S (mask, rate, frame; ANR intensity and threshold). */
int HI_MPI_AI_SetTalkVqeAttr(int d, int c, int aod, int aoc, const unsigned char *cfg)
{
    say("VQE talk mask %#x rate %d frame %d anr %d/%d", *(const unsigned *)cfg,
        *(const int *)(cfg + 4), *(const int *)(cfg + 8),
        *(const short *)(cfg + 0x50), *(const short *)(cfg + 0x52));
    return 0;
}
int HI_MPI_AI_EnableVqe(int d, int c) { say("VQE on"); return 0; }
int HI_MPI_AI_DisableVqe(int d, int c) { say("VQE off"); return 0; }

int HI_MPI_AO_SetPubAttr(int d, v4_aud_cnf *c)
{
    ao_cfg = *c;
    say("AO %d Hz, %u samples a frame", c->rate, c->packNumPerFrm);
    return 0;
}
int HI_MPI_AO_Enable(int d)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/ao.raw", out_dir());
    ao_file = fopen(path, "ab");
    ao_on = 1;
    say("AO open");
    return 0;
}
int HI_MPI_AO_Disable(int d) { if (ao_file) fclose(ao_file); ao_file = NULL; ao_on = 0; say("AO closed"); return 0; }
int HI_MPI_AO_EnableChn(int d, int c) { return ao_on ? 0 : -1; }
int HI_MPI_AO_DisableChn(int d, int c) { return 0; }
int HI_MPI_AO_SendFrame(int d, int c, const v4_aud_frm *f, int ms)
{
    if (!ao_on) return -1;
    if (f->length != ao_cfg.packNumPerFrm * 2)
        BAD("AO frame of %u bytes, expected %u", f->length, ao_cfg.packNumPerFrm * 2);
    if (ao_file) { fwrite(f->addr[0], 1, f->length, ao_file); fflush(ao_file); }
    if (ms != 0) usleep((uint64_t)(f->length / 2) * 1000000 / ao_cfg.rate);
    return 0;
}
int HI_MPI_AO_SetVolume(int d, int db) { say("AO volume %d dB", db); return 0; }
int HI_MPI_AO_SetMute(int d, int m, void *fade) { return 0; }
int HI_MPI_AO_ClearChnBuf(int d, int c) { return 0; }

/* ---------------- regions (not used by the library yet) ---------------- */

int HI_MPI_RGN_Create(void) { return 0; }
int HI_MPI_RGN_Destroy(void) { return 0; }
int HI_MPI_RGN_GetAttr(void) { return 0; }
int HI_MPI_RGN_SetAttr(void) { return 0; }
int HI_MPI_RGN_SetBitMap(void) { return 0; }
int HI_MPI_RGN_AttachToChn(void) { return 0; }
int HI_MPI_RGN_DetachFromChn(void) { return 0; }
int HI_MPI_RGN_GetDisplayAttr(void) { return 0; }
int HI_MPI_RGN_SetDisplayAttr(void) { return 0; }
