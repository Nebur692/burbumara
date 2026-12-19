/*
 * The HiSilicon side: everything that talks to the MPI is here.
 *
 * The libraries are loaded and the sensor, VI, ISP and VPSS group are set up
 * with Divinus' v4 HAL (https://github.com/OpenIPC/divinus, MIT licence;
 * fetched and pinned by burbumara-imp.mk). The VENC set-up below follows
 * Divinus' v4_video_create, changed to take the H.264 profile asked for and
 * not to start receiving on its own.
 */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "hal/hisi/v4_hal.h"

#include "bm.h"

/* ---- what Divinus' HAL expects from its application ---- */
volatile char graceful = 0, keepRunning = 1;
char audioOn = 0;
void *aud_thread, *isp_thread, *vid_thread;
char chnCount;
hal_chnstate *chnState;
char chip[16] = "Hi3518EV300";
char family[32] = "hisi-gen4";
hal_platform plat = HAL_PLATFORM_V4;
char sensor[16];
int series;

extern v4_aud_impl v4_aud;
extern v4_isp_impl v4_isp;
extern v4_sys_impl v4_sys;
extern v4_vb_impl v4_vb;
extern v4_venc_impl v4_venc;
extern v4_vpss_impl v4_vpss;
extern v4_config_impl v4_config;
extern char _v4_vpss_grp, _v4_venc_dev, _v4_isp_dev, _v4_vi_pipe;

bm_sensor bm_snr;

/* MPI calls Divinus' tables do not carry, looked up in the same libraries */
static struct {
    int (*sys_pts)(unsigned long long *pts);
    int (*ao_attr)(int dev, v4_aud_cnf *cfg);
    int (*ao_enable)(int dev);
    int (*ao_disable)(int dev);
    int (*ao_chn_enable)(int dev, int chn);
    int (*ao_chn_disable)(int dev, int chn);
    int (*ao_send)(int dev, int chn, const v4_aud_frm *frm, int ms);
    int (*ao_volume)(int dev, int db);
    int (*ao_mute)(int dev, int mute, void *fade);
    int (*ao_clear)(int dev, int chn);
    int (*ai_talk_vqe)(int dev, int chn, int aodev, int aochn, const void *cfg);
    int (*ai_vqe_on)(int dev, int chn);
    int (*ai_vqe_off)(int dev, int chn);
    int (*isp_get_csc)(int pipe, void *attr);
    int (*isp_set_csc)(int pipe, void *attr);
    int (*isp_query_exp)(int pipe, void *info);
    int (*isp_query_wb)(int pipe, void *info);
} mx;

static int opened, started, isp_running;
static void meter_start(void);
static void meter_stop(void);
static pthread_t isp_tid;
static int mirror_on, flip_on;
static int fs_on[BM_FS_MAX], fs_w[BM_FS_MAX], fs_h[BM_FS_MAX], fs_fps[BM_FS_MAX];

#define MPI_SYM(field, lib, name) \
    (mx.field = (lib) ? dlsym((lib), (name)) : NULL)

int bm_hw_open(void)
{
    if (opened) return 0;
    if (v4_hal_init()) {
        BM_LOG("loading the HiSilicon MPI libraries failed");
        return -1;
    }
    /* everything lives in libmpi.so on this SDK */
    void *mpi = v4_sys.handle;
    MPI_SYM(sys_pts, mpi, "HI_MPI_SYS_GetCurPTS");
    MPI_SYM(ao_attr, mpi, "HI_MPI_AO_SetPubAttr");
    MPI_SYM(ao_enable, mpi, "HI_MPI_AO_Enable");
    MPI_SYM(ao_disable, mpi, "HI_MPI_AO_Disable");
    MPI_SYM(ao_chn_enable, mpi, "HI_MPI_AO_EnableChn");
    MPI_SYM(ao_chn_disable, mpi, "HI_MPI_AO_DisableChn");
    MPI_SYM(ao_send, mpi, "HI_MPI_AO_SendFrame");
    MPI_SYM(ao_volume, mpi, "HI_MPI_AO_SetVolume");
    MPI_SYM(ao_mute, mpi, "HI_MPI_AO_SetMute");
    MPI_SYM(ao_clear, mpi, "HI_MPI_AO_ClearChnBuf");
    MPI_SYM(ai_talk_vqe, mpi, "HI_MPI_AI_SetTalkVqeAttr");
    MPI_SYM(ai_vqe_on, mpi, "HI_MPI_AI_EnableVqe");
    MPI_SYM(ai_vqe_off, mpi, "HI_MPI_AI_DisableVqe");
    MPI_SYM(isp_get_csc, v4_isp.handle, "HI_MPI_ISP_GetCSCAttr");
    MPI_SYM(isp_set_csc, v4_isp.handle, "HI_MPI_ISP_SetCSCAttr");
    /* the exposure and white balance queries live in the AE and AWB
       libraries, not in libisp.so (same in Xiaomi's own build) */
    MPI_SYM(isp_query_exp, v4_isp.handleAe, "HI_MPI_ISP_QueryExposureInfo");
    MPI_SYM(isp_query_wb, v4_isp.handleAwb, "HI_MPI_ISP_QueryWBInfo");
    opened = 1;
    return 0;
}

/* The sensor ini (the one Majestic uses) says which driver to load and how
   the sensor is wired. The start script names it. */
static const char *sensor_ini(void)
{
    const char *p = getenv("BURBUMARA_SENSOR_INI");
    return (p && *p) ? p : "/etc/burbumara/sensor.ini";
}

int bm_hw_sensor(void)
{
    static int loaded;
    if (loaded) return 0;
    const char *ini = sensor_ini();
    if (v4_parse_sensor_config((char *)ini, &v4_config) != CONFIG_OK) {
        BM_LOG("cannot read the sensor ini %s", ini);
        return -1;
    }
    if (v4_sensor_init(v4_config.dll_file, v4_config.sensor_type)) {
        BM_LOG("cannot load the sensor driver %s", v4_config.dll_file);
        return -1;
    }
    strncpy(sensor, v4_config.sensor_type, sizeof(sensor) - 1);
    strncpy(bm_snr.name, v4_config.sensor_type, sizeof(bm_snr.name) - 1);
    bm_snr.width = v4_config.isp.capt.width;
    bm_snr.height = v4_config.isp.capt.height;
    bm_snr.fps = v4_config.isp.framerate > 0 ? v4_config.isp.framerate : 25;
    bm_snr.max_fps = bm_snr.fps;
    loaded = 1;
    return 0;
}

static void *isp_loop(void *arg)
{
    (void)arg;
    v4_image_thread(); /* returns when the ISP stops */
    return NULL;
}

/* Video buffers. 64 MB of RAM leaves about 29 MB to the MMZ: a pool of
   raw sensor frames for the VI (offline only), one of full-size pictures
   and one of pictures up to a quarter of the sensor for the second stream.
   The counts can be tuned without rebuilding. */
static int env_int(const char *name, int def)
{
    const char *p = getenv(name);
    return (p && *p) ? atoi(p) : def;
}

/* VI and VPSS online (BURBUMARA_VI_MODE=online, the default): the ISP hands
   its frames straight to the VPSS, so no pool of raw sensor frames is
   needed and about 5 MB of MMZ stay free. "offline" is Divinus' own way
   (VI writes raw frames to memory, the VPSS reads them back). Called from
   Divinus' v4_pipeline_create (burbumara-imp's Makefile puts the call in). */
static int vi_mode(void)
{
    const char *p = getenv("BURBUMARA_VI_MODE");
    if (p && !strcmp(p, "offline")) return V4_SYS_OPER_VIOFF_VPSSON;
    if (p && *p >= '0' && *p <= '9') return atoi(p); /* for trying the SDK's other modes */
    return V4_SYS_OPER_VION_VPSSON;
}

static int vi_online(void)
{
    int m = vi_mode();
    return m == V4_SYS_OPER_VION_VPSSON || m == V4_SYS_OPER_VION_VPSSOFF;
}

/* only the first VI pipe runs: the others keep Divinus' mode */
int bm_vi_vpss_mode(void)
{
    return vi_mode();
}

/* Two blocks per pool: measured on the Hi3518EV300 (32 MB of MMZ), three
   left VENC 0 without memory (0xa008800c); with two, both encoders run. */
static int vb_setup(void)
{
    int w = bm_snr.width, h = bm_snr.height, n = 0;
    v4_vb_pool pool;
    memset(&pool, 0, sizeof(pool));
    if (!vi_online()) {
        pool.comm[n].blockSize = v4_buffer_calculate_vi(w, h,
            V4_PIXFMT_RGB_BAYER_8BPP + v4_config.mipi.prec, V4_COMPR_NONE, 8);
        pool.comm[n++].blockCnt = env_int("BURBUMARA_VB_RAW", 2);
    }
    pool.comm[n].blockSize = v4_buffer_calculate_venc(w, h, V4_PIXFMT_YVU420SP, 8);
    pool.comm[n++].blockCnt = env_int("BURBUMARA_VB_MAIN", 2);
    pool.comm[n].blockSize = v4_buffer_calculate_venc(w / 2, h / 2,
        V4_PIXFMT_YVU420SP, 8);
    pool.comm[n++].blockCnt = env_int("BURBUMARA_VB_SUB", 2);
    pool.count = n;
    return v4_vb.fnConfigPool(&pool);
}

/*
 * The image tuning of the camera's maker, when it is on the camera: the
 * HiSilicon scene_auto library and its two profiles (day, infrared) in
 * BURBUMARA_SCENE_DIR (default /etc/burbumara/escena). Neither comes with
 * BurbuMara: herramientas/escena-mjsxj02hl.sh copies them from the owner's
 * own flash copy, with every module that would touch the encoder (frame
 * rate, GOP, bit rate) switched off, so the streams stay as Frigate expects.
 * Without them the sensor profile's values apply, as before.
 */
static struct {
    void *lib;
    int (*init)(const char *dir, int mode);
    int (*night)(int night);
    int (*exit)(void);
    int on;
} scn;

static void scene_start(void)
{
    const char *d = getenv("BURBUMARA_SCENE_DIR");
    char path[256];
    if (!d || !*d) d = "/etc/burbumara/escena";
    snprintf(path, sizeof(path), "%s/config_cfgaccess_hd.ini", d);
    if (access(path, R_OK)) return;
    snprintf(path, sizeof(path), "%s/libsceneauto.so", d);
    if (!scn.lib && !(scn.lib = dlopen(path, RTLD_NOW | RTLD_GLOBAL))) {
        BM_LOG("image tuning: %s", dlerror());
        return;
    }
    scn.init = (int (*)(const char *, int))dlsym(scn.lib, "sceneauto_init");
    scn.night = (int (*)(int))dlsym(scn.lib, "sceneauto_cut_night_mode");
    scn.exit = (int (*)(void))dlsym(scn.lib, "sceneauto_exit");
    if (!scn.init || !scn.night || !scn.exit) {
        BM_LOG("image tuning: not the expected library");
        return;
    }
    int ret = scn.init(d, 0);
    if (ret) { BM_LOG("image tuning: start %d", ret); return; }
    scn.on = 1;
    BM_LOG("image tuning: %s", d);
}

static void scene_stop(void)
{
    if (scn.on) scn.exit();
    scn.on = 0;
}
int bm_hw_start(void)
{
    int ret;
    if (started) return 0;
    if (!opened || !bm_snr.width) return -1;

    v4_sys.fnExit();
    v4_vb.fnExit();
    if ((ret = vb_setup())) { BM_LOG("VB pools: %#x", ret); return -1; }
    if ((ret = v4_vb.fnInit())) { BM_LOG("VB init: %#x", ret); return -1; }
    if ((ret = v4_sys.fnInit())) { BM_LOG("SYS init: %#x", ret); return -1; }
    if ((ret = v4_pipeline_create())) {
        BM_LOG("pipeline: %#x", ret);
        return -1;
    }
    if (pthread_create(&isp_tid, NULL, isp_loop, NULL)) {
        BM_LOG("cannot start the ISP thread");
        return -1;
    }
    isp_running = 1;
    started = 1;
    scene_start();
    meter_start();
    return 0;
}

int bm_hw_started(void) { return started; }

void bm_hw_stop(void)
{
    if (!started) return;
    meter_stop();
    scene_stop();
    for (int i = 0; i < BM_FS_MAX; i++) bm_hw_fs_disable(i);
    keepRunning = 0;
    v4_pipeline_destroy(); /* stops the ISP: its thread returns */
    if (isp_running) pthread_join(isp_tid, NULL);
    isp_running = 0;
    v4_sys.fnExit();
    v4_vb.fnExit();
    started = 0;
    keepRunning = 1;
}

/* ---- VPSS channels (FrameSource) ---- */

static int vpss_apply(int chn)
{
    v4_vpss_chn c;
    memset(&c, 0, sizeof(c));
    c.dest.width = fs_w[chn];
    c.dest.height = fs_h[chn];
    c.pixFmt = V4_PIXFMT_YVU420SP;
    c.hdr = V4_HDR_SDR8;
    c.compress = V4_COMPR_NONE;
    c.srcFps = bm_snr.fps;
    c.dstFps = fs_fps[chn];
    c.mirror = mirror_on;
    c.flip = flip_on;
    return v4_vpss.fnSetChannelConfig(_v4_vpss_grp, chn, &c);
}

int bm_hw_fs_enable(int chn, int width, int height, int fps)
{
    int ret;
    if (!started || chn < 0 || chn >= BM_FS_MAX) return -1;
    fs_w[chn] = width;
    fs_h[chn] = height;
    fs_fps[chn] = fps;
    if ((ret = vpss_apply(chn))) {
        BM_LOG("VPSS channel %d (%dx%d@%d): %#x", chn, width, height, fps, ret);
        return -1;
    }
    if ((ret = v4_vpss.fnEnableChannel(_v4_vpss_grp, chn))) {
        BM_LOG("VPSS channel %d enable: %#x", chn, ret);
        return -1;
    }
    fs_on[chn] = 1;
    return 0;
}

int bm_hw_fs_disable(int chn)
{
    if (chn < 0 || chn >= BM_FS_MAX || !fs_on[chn]) return 0;
    v4_vpss.fnDisableChannel(_v4_vpss_grp, chn);
    fs_on[chn] = 0;
    return 0;
}

/* ---- VENC ---- */

static unsigned h264_profile(int idc)
{
    switch (idc) {
    case 66: return 0;  /* baseline */
    case 77: return 1;  /* main */
    default: return 2;  /* high */
    }
}

static int rate_fill(v4_venc_chn *ch, const bm_venc_cfg *c)
{
    unsigned gop = c->gop, fps = c->fps;
    if (c->codec == 2) {
        ch->rate.mode = V4_VENC_RATEMODE_MJPGQP;
        int q = c->qp > 0 ? c->qp : 80;
        ch->rate.mjpgQp = (v4_venc_rate_mjpgqp){ .srcFps = bm_snr.fps,
            .dstFps = fps, .quality = q > 99 ? 99 : q };
        return 0;
    }
    int hevc = c->codec == 1;
    v4_venc_rate_h26xbr br = { .gop = gop, .statTime = 2,
        .srcFps = bm_snr.fps, .dstFps = fps, .maxBitrate = c->max_bitrate };
    switch (c->rc) {
    case IMP_ENC_RC_MODE_FIXQP: {
        unsigned q = c->qp > 0 ? c->qp : 30;
        v4_venc_rate_h26xqp qp = { .gop = gop, .srcFps = bm_snr.fps,
            .dstFps = fps, .interQual = q, .predQual = q, .bipredQual = q };
        ch->rate.mode = hevc ? V4_VENC_RATEMODE_H265QP : V4_VENC_RATEMODE_H264QP;
        if (hevc) ch->rate.h265Qp = qp; else ch->rate.h264Qp = qp;
        return 0;
    }
    case IMP_ENC_RC_MODE_CBR:
        br.maxBitrate = c->bitrate;
        ch->rate.mode = hevc ? V4_VENC_RATEMODE_H265CBR : V4_VENC_RATEMODE_H264CBR;
        if (hevc) ch->rate.h265Cbr = br; else ch->rate.h264Cbr = br;
        return 0;
    case IMP_ENC_RC_MODE_VBR:
        ch->rate.mode = hevc ? V4_VENC_RATEMODE_H265VBR : V4_VENC_RATEMODE_H264VBR;
        if (hevc) ch->rate.h265Vbr = br; else ch->rate.h264Vbr = br;
        return 0;
    default:
        /* Ingenic's capped modes aim at a quality within a ceiling: the
           closest HiSilicon mode is AVBR, which spends less on still scenes
           and stays under maxBitrate. */
        ch->rate.mode = hevc ? V4_VENC_RATEMODE_H265AVBR : V4_VENC_RATEMODE_H264AVBR;
        if (hevc) ch->rate.h265Avbr = br; else ch->rate.h264Avbr = br;
        return 0;
    }
}

int bm_hw_venc_create(int chn, const bm_venc_cfg *c)
{
    v4_venc_chn ch;
    memset(&ch, 0, sizeof(ch));
    ch.gop.mode = V4_VENC_GOPMODE_NORMALP;
    switch (c->codec) {
    case 0: ch.attrib.codec = V4_VENC_CODEC_H264; break;
    case 1: ch.attrib.codec = V4_VENC_CODEC_H265; break;
    default: ch.attrib.codec = V4_VENC_CODEC_MJPG; break;
    }
    if (c->codec != 2)
        ch.gop.normalP.ipQualDelta = c->fps ? c->gop / c->fps : 2;
    if (rate_fill(&ch, c)) return -1;
    ch.attrib.maxPic.width = c->width;
    ch.attrib.maxPic.height = c->height;
    ch.attrib.bufSize = ALIGN_UP(c->height * c->width * 3 / 4, 64);
    ch.attrib.profile = c->codec == 0 ? h264_profile(c->profile) : 0;
    ch.attrib.byFrame = 1;
    ch.attrib.pic.width = c->width;
    ch.attrib.pic.height = c->height;

    int ret = v4_venc.fnCreateChannel(chn, &ch);
    if (ret) { BM_LOG("VENC %d create: %#x", chn, ret); return -1; }
    v4_state[chn].enable = 1;
    v4_state[chn].payload = c->codec == 0 ? HAL_VIDCODEC_H264 :
        c->codec == 1 ? HAL_VIDCODEC_H265 : HAL_VIDCODEC_MJPG;
    v4_state[chn].fileDesc = -1;
    return 0;
}

int bm_hw_venc_destroy(int chn)
{
    v4_state[chn].enable = 0;
    v4_state[chn].payload = HAL_VIDCODEC_UNSPEC;
    if (v4_state[chn].fileDesc >= 0) v4_venc.fnFreeDescriptor(chn);
    v4_state[chn].fileDesc = -1;
    return v4_venc.fnDestroyChannel(chn) ? -1 : 0;
}

static void bind_cells(int chn, int fs, v4_sys_bind *src, v4_sys_bind *dst)
{
    *src = (v4_sys_bind){ .module = V4_SYS_MOD_VPSS, .device = _v4_vpss_grp,
        .channel = fs };
    *dst = (v4_sys_bind){ .module = V4_SYS_MOD_VENC, .device = _v4_venc_dev,
        .channel = chn };
}

int bm_hw_venc_bind(int chn, int fs)
{
    v4_sys_bind s, d;
    bind_cells(chn, fs, &s, &d);
    int ret = v4_sys.fnBind(&s, &d);
    if (ret) BM_LOG("bind VPSS %d -> VENC %d: %#x", fs, chn, ret);
    return ret ? -1 : 0;
}

int bm_hw_venc_unbind(int chn, int fs)
{
    v4_sys_bind s, d;
    if (fs < 0) return 0;
    bind_cells(chn, fs, &s, &d);
    return v4_sys.fnUnbind(&s, &d) ? -1 : 0;
}

int bm_hw_venc_start(int chn)
{
    int count = -1;
    int ret = v4_venc.fnStartReceivingEx(chn, &count);
    if (ret) BM_LOG("VENC %d start: %#x", chn, ret);
    return ret ? -1 : 0;
}

int bm_hw_venc_stop(int chn)
{
    return v4_venc.fnStopReceiving(chn) ? -1 : 0;
}

int bm_hw_venc_fd(int chn)
{
    if (v4_state[chn].fileDesc < 0 || !v4_state[chn].fileDesc) {
        int fd = v4_venc.fnGetDescriptor(chn);
        v4_state[chn].fileDesc = fd >= 0 ? fd : -1;
    }
    return v4_state[chn].fileDesc;
}

int bm_hw_venc_idr(int chn)
{
    return v4_venc.fnRequestIdr(chn, 1) ? -1 : 0;
}

/* Rate changes go through the channel's attributes, read back first. */
static int venc_update(int chn, int kbps, int max_kbps, int fps, int gop, int src)
{
    v4_venc_chn ch;
    int ret = v4_venc.fnGetChannelConfig(chn, &ch);
    if (ret) return -1;
    v4_venc_rate *r = &ch.rate;
    v4_venc_rate_h26xbr *br = NULL;
    v4_venc_rate_h26xqp *qp = NULL;
    switch (r->mode) {
    case V4_VENC_RATEMODE_H264CBR: br = &r->h264Cbr; break;
    case V4_VENC_RATEMODE_H264VBR: br = &r->h264Vbr; break;
    case V4_VENC_RATEMODE_H264AVBR: br = &r->h264Avbr; break;
    case V4_VENC_RATEMODE_H265CBR: br = &r->h265Cbr; break;
    case V4_VENC_RATEMODE_H265VBR: br = &r->h265Vbr; break;
    case V4_VENC_RATEMODE_H265AVBR: br = &r->h265Avbr; break;
    case V4_VENC_RATEMODE_H264QP: qp = &r->h264Qp; break;
    case V4_VENC_RATEMODE_H265QP: qp = &r->h265Qp; break;
    case V4_VENC_RATEMODE_MJPGQP:
        if (fps > 0) r->mjpgQp.dstFps = fps;
        if (src > 0) { r->mjpgQp.srcFps = src; if (r->mjpgQp.dstFps > (unsigned)src) r->mjpgQp.dstFps = src; }
        return v4_venc.fnSetChannelConfig(chn, &ch) ? -1 : 0;
    default: return -1;
    }
    if (br) {
        if (kbps > 0)
            br->maxBitrate = (r->mode == V4_VENC_RATEMODE_H264CBR ||
                r->mode == V4_VENC_RATEMODE_H265CBR) ? kbps : max_kbps;
        if (fps > 0) br->dstFps = fps;
        if (gop > 0) br->gop = gop;
        if (src > 0) { br->srcFps = src; if (br->dstFps > (unsigned)src) br->dstFps = src; }
    } else {
        if (fps > 0) qp->dstFps = fps;
        if (gop > 0) qp->gop = gop;
        if (src > 0) { qp->srcFps = src; if (qp->dstFps > (unsigned)src) qp->dstFps = src; }
    }
    return v4_venc.fnSetChannelConfig(chn, &ch) ? -1 : 0;
}

int bm_hw_venc_bitrate(int chn, int kbps, int max_kbps)
{
    return venc_update(chn, kbps, max_kbps, 0, 0, 0);
}

int bm_hw_venc_fps(int chn, int fps) { return venc_update(chn, 0, 0, fps, 0, 0); }
int bm_hw_venc_gop(int chn, int gop) { return venc_update(chn, 0, 0, 0, gop, 0); }

uint64_t bm_hw_now_us(void)
{
    unsigned long long pts;
    if (mx.sys_pts && !mx.sys_pts(&pts)) return pts;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

int bm_hw_venc_read(int chn, bm_frame *out, int timeout_ms)
{
    int fd = bm_hw_venc_fd(chn);
    v4_venc_stat stat;
    int ret;

    if (fd < 0) return -1;
    for (;;) {
        if ((ret = v4_venc.fnQuery(chn, &stat))) return -1;
        if (stat.curPacks) break;
        if (timeout_ms <= 0) return -1;
        struct pollfd p = { .fd = fd, .events = POLLIN };
        int r = poll(&p, 1, timeout_ms);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        timeout_ms = 0; /* one wait only */
        if ((ret = v4_venc.fnQuery(chn, &stat)) || !stat.curPacks) return -1;
        break;
    }

    v4_venc_pack packs[BM_PACK_MAX];
    v4_venc_strm strm;
    if (stat.curPacks > BM_PACK_MAX) return -1;
    memset(&strm, 0, sizeof(strm));
    strm.packet = packs;
    strm.count = stat.curPacks;
    if ((ret = v4_venc.fnGetStream(chn, &strm, 40))) return -1;

    uint32_t len = 0;
    int bad = 0;
    for (unsigned i = 0; i < strm.count; i++) {
        v4_venc_pack *p = &strm.packet[i];
        uint32_t n = p->length > p->offset ? p->length - p->offset : 0;
        /* leave room for three-byte start codes growing to four */
        if (len + n + (strm.count - i) * 1 > out->cap) { bad = 1; break; }
        memcpy(out->data + len, p->data + p->offset, n);
        len += n;
    }
    out->len = len;
    out->pts = strm.count ? strm.packet[0].timestamp : 0;
    out->seq = strm.sequence;
    v4_venc.fnFreeStream(chn, &strm);
    if (bad) BM_LOG("VENC %d: frame larger than the buffer, dropped", chn);
    return (bad || !len) ? -1 : 0;
}

/* ---- ISP ---- */

int bm_hw_isp_flip(int mirror, int flip)
{
    mirror_on = !!mirror;
    flip_on = !!flip;
    int ret = 0;
    for (int i = 0; i < BM_FS_MAX; i++)
        if (fs_on[i] && vpss_apply(i)) ret = -1;
    return ret;
}

/* The sensor's frame rate, through the ISP's public attributes (the ISP
   reprograms the sensor's frame length). Everything downstream converts
   from the sensor's rate, so the VPSS channels and the VENC channels are
   told the new source rate, and no stream asks for more than it gives. */
int bm_hw_sensor_fps(int fps)
{
    if (fps < 1 || fps > bm_snr.max_fps) return -1;
    if (fps == bm_snr.fps) return 0;
    if (!started) return -1;
    float old = v4_config.isp.framerate;
    v4_config.isp.framerate = fps;
    int ret = v4_isp.fnSetDeviceConfig(_v4_vi_pipe, &v4_config.isp);
    if (ret) {
        v4_config.isp.framerate = old;
        BM_LOG("sensor at %d fps: %#x", fps, ret);
        return -1;
    }
    bm_snr.fps = fps;
    for (int i = 0; i < BM_FS_MAX; i++) {
        if (!fs_on[i]) continue;
        if (fs_fps[i] > fps) fs_fps[i] = fps;
        if (vpss_apply(i)) ret = -1;
    }
    for (int c = 0; c < V4_VENC_CHN_NUM; c++)
        if (v4_state[c].enable && venc_update(c, 0, 0, 0, 0, fps)) ret = -1;
    bm_publish_sensor();
    return ret ? -1 : 0;
}

/*
 * Light meter for the day/night daemon.
 *
 * Thingino's daynightd decides from /proc/jz/isp/isp-m0, written by Ingenic's
 * ISP driver; its signal is "ISP EV value log2" = 65536 * log2(exposure in
 * sensor lines x total gain). Here the same lines are written, once a second,
 * to /run/burbumara/isp-m0 from HI_MPI_ISP_QueryExposureInfo, and daynightd is
 * built to read that file instead.
 *
 * ISP_EXP_INFO_S as in the Hi3516CV500/EV200 SDK (its layout differs from the
 * older SDKs'): u32 ExpTime (us), ShortExpTime, MedianExpTime, LongExpTime,
 * AGain, DGain, AGainSF, DGainSF, ISPDGain (gains 22.10, 1024 = 1x), ...,
 * a 1024-bin histogram, then u8 AveLum and u32 LinesPer500ms at byte 4148.
 * The values are checked for sense before use: a library with another layout
 * gives nonsense, and then nothing is written (the daemon keeps its mode).
 */
#define EXP_INFO_SIZE 32768
#define EXP_LINES_500MS 4148

static pthread_t meter_tid;
static int meter_running, night_on;

static int meter_sample(char *text, size_t size)
{
    static uint32_t info[EXP_INFO_SIZE / 4];
    memset(info, 0, sizeof(info));
    if (mx.isp_query_exp(_v4_isp_dev, info)) return -1;
    double exp_us = info[0];
    double gain = (double)info[4] / 1024 * info[5] / 1024 * info[8] / 1024;
    uint32_t lines_500ms;
    memcpy(&lines_500ms, (char *)info + EXP_LINES_500MS, 4);
    int fps = bm_snr.fps, h = bm_snr.height;
    if (exp_us < 1 || exp_us > 2000000) return -1;
    static const int gains[] = { 4, 5, 8 }; /* AGain, DGain, ISPDGain */
    for (int i = 0; i < 3; i++)
        if (info[gains[i]] < 1024 || info[gains[i]] > 1024u * 65536) return -1;
    /* A frame has between its visible lines and four times as many; if the
       reported rate says otherwise, take a frame as 1.125 x its height. */
    double line_us;
    if (fps > 0 && lines_500ms >= (uint32_t)fps * h / 2 && lines_500ms <= (uint32_t)fps * h * 2)
        line_us = 500000.0 / lines_500ms;
    else
        line_us = 1000000.0 / ((double)(fps > 0 ? fps : 25) * h * 1.125);
    double lines = exp_us / line_us;
    double ev = lines * gain;
    int frame_lines = (int)(1000000.0 / (fps > 0 ? fps : 25) / line_us);
    snprintf(text, size,
        "ISP Runing Mode : %s\n"
        "SENSOR Integration Time : %d lines\n"
        "SENSOR Max Integration Time : %d lines\n"
        "ISP EV value: %d\n"
        "ISP EV value log2: %d\n"
        "ISP EV value us: %d\n",
        night_on ? "Night" : "Day", (int)(lines + 0.5), frame_lines,
        (int)(ev + 0.5), ev >= 1 ? (int)(65536 * log2(ev) + 0.5) : 0, (int)exp_us);
    /* The colour of the light, for daynightd's night -> day rule (BurbuMara's
       patch compares it with its own night, so the units do not matter):
       ISP_WB_INFO_S starts with the R, Gr, Gb and B gains and then the
       saturation and the colour temperature, all u16. Left out when the
       SDK has no such call or answers nonsense: the rule then stands aside. */
    static uint16_t wb[512];
    if (mx.isp_query_wb && !mx.isp_query_wb(_v4_isp_dev, wb) && wb[0] && wb[3]) {
        size_t n = strlen(text);
        snprintf(text + n, size - n,
            "ISP WB weighted rgain: %d\n"
            "ISP WB weighted bgain: %d\n"
            "ISP WB color temperature: %d\n", wb[0], wb[3], wb[5]);
    }
    return 0;
}

static void *meter_loop(void *arg)
{
    (void)arg;
    const char *path = "/run/burbumara/isp-m0", *tmp = "/run/burbumara/isp-m0.new";
    int bad = 0;
    mkdir("/run/burbumara", 0755);
    while (meter_running) {
        char text[512];
        if (!meter_sample(text, sizeof(text))) {
            bad = 0;
            FILE *f = fopen(tmp, "w");
            if (f) {
                fputs(text, f);
                fclose(f);
                rename(tmp, path);
            }
        } else if (++bad == 3) {
            /* the daemon must not decide on a stale value */
            unlink(path);
            BM_LOG("exposure information unusable: no light meter for day/night");
        }
        for (int i = 0; i < 10 && meter_running; i++) usleep(100000);
    }
    unlink(path);
    return NULL;
}

static void meter_start(void)
{
    if (!mx.isp_query_exp) {
        BM_LOG("no HI_MPI_ISP_QueryExposureInfo: no light meter for day/night");
        return;
    }
    meter_running = 1;
    if (pthread_create(&meter_tid, NULL, meter_loop, NULL)) meter_running = 0;
}

static void meter_stop(void)
{
    if (!meter_running) return;
    meter_running = 0;
    pthread_join(meter_tid, NULL);
}

int bm_hw_isp_daynight(int night)
{
    if (!started || v4_channel_grayscale(night ? 1 : 0)) return -1;
    night_on = night ? 1 : 0;
    /* the maker's tuning has a profile for each: infrared at night */
    if (scn.on && scn.night(night_on)) BM_LOG("image tuning: no %s profile", night_on ? "night" : "day");
    return 0;
}

/*
 * ISP_CSC_ATTR_S starts { HI_BOOL bEnable; COLOR_GAMUT_E enColorGamut;
 * HI_U8 u8Hue, u8Luma, u8Contr, u8Satu; ... }. Only those four bytes are
 * changed, on a copy read back from the ISP; the rest is left as it was.
 * To be checked on the camera (phase B): see docs/hardware-mjsxj02hl.md.
 */
int bm_hw_isp_csc(int brightness, int contrast, int saturation, int hue)
{
    uint8_t buf[256];
    if (!started || !mx.isp_get_csc || !mx.isp_set_csc) return -1;
    memset(buf, 0, sizeof(buf));
    if (mx.isp_get_csc(_v4_isp_dev, buf)) return -1;
    if (hue >= 0) buf[8] = hue > 100 ? 100 : hue;
    if (brightness >= 0) buf[9] = brightness > 100 ? 100 : brightness;
    if (contrast >= 0) buf[10] = contrast > 100 ? 100 : contrast;
    if (saturation >= 0) buf[11] = saturation > 100 ? 100 : saturation;
    return mx.isp_set_csc(_v4_isp_dev, buf) ? -1 : 0;
}

float bm_hw_temperature(void)
{
    return v4_system_readtemp();
}

/* ---- audio ---- */

/* The inner codec (ACODEC, /dev/acodec): the microphone's analogue path.
   Nothing set it before 0.1.16, so the rack recorded from the codec's reset
   state: line input 1 and 6 dB, about -67 dBFS for a voice in the room.
   Requests from HiSilicon's acodec.h ('A', _IOWR, unsigned int), the same
   numbers in the Hi3516EV200 driver (checked in its acodec_ioctl):
   mixer 6 (0 = input 0, 1 = input 1, 2 = differential), mic gain 10/11
   (0..15 = 0..30 dB in 2 dB steps, 16 = -1.5 dB, read back from
   /proc/umap/acodec), boost 20/21, ADC high-pass 35.
   The board's input and boost come from placa.conf (MIC_INPUT, MIC_BOOST;
   S95prudynt passes them on); without them the reset state stays. */
#define BM_ACODEC_SET(nr) _IOWR('A', nr, unsigned int)

static int acodec_fd = -1;

static int acodec_set(int nr, unsigned v)
{
    if (acodec_fd < 0) return -1;
    int r = ioctl(acodec_fd, BM_ACODEC_SET(nr), &v);
    if (r) BM_LOG("ACODEC request %d (%u): %s", nr, v, strerror(errno));
    return r;
}

static void acodec_open(void)
{
    if (acodec_fd >= 0) return;
    const char *dev = getenv("BURBUMARA_ACODEC");
    acodec_fd = open(dev && *dev ? dev : "/dev/acodec", O_RDWR | O_CLOEXEC);
    if (acodec_fd < 0) {
        BM_LOG("no ACODEC (%s): the microphone keeps the codec's settings", strerror(errno));
        return;
    }
    acodec_set(35, 1); /* the ADC's own high-pass: no DC into the chain */
    const char *in = getenv("BURBUMARA_MIC_INPUT");
    if (in && *in) {
        int m = !strcmp(in, "in0") ? 0 : !strcmp(in, "in1") ? 1 : !strcmp(in, "diff") ? 2 : -1;
        if (m < 0) BM_LOG("MIC_INPUT '%s': in0, in1 or diff", in);
        else acodec_set(6, m);
    }
    const char *b = getenv("BURBUMARA_MIC_BOOST");
    if (b && *b) {
        acodec_set(20, atoi(b) ? 1 : 0);
        acodec_set(21, atoi(b) ? 1 : 0);
    }
}

/* Ingenic's analogue gain is in dB: IMP_AI_SetGain's 0..31 is -18..+28.5 in
   1.5 dB steps (audio.c turns it into dB). Here the nearest the codec has. */
int bm_hw_ai_gain(double db)
{
    unsigned code = db <= -1 ? 16 : db >= 30 ? 15 : (unsigned)lround(db < 0 ? 0 : db / 2);
    if (acodec_fd < 0) return -1;
    int r = acodec_set(10, code) | acodec_set(11, code);
    BM_LOG("microphone gain %.1f dB: codec %.1f dB", db, code == 16 ? -1.5 : code * 2.0);
    return r ? -1 : 0;
}

static int ai_on, ao_on, ai_frame, ao_frame, ai_vqe;

/* HiSilicon's noise reduction on the microphone (the talk VQE's ANR stage, in
   libupvqe.so, which dlopen()s libhive_ANR.so and the rest: the image must
   carry them). Xiaomi's firmware for the MJSXJ02HL runs exactly this on every
   start (read from its liblocalsdk.so, sdkaudio_get_vqe_config_inner): only
   the ANR stage on, in its own default tuning, with an 80 Hz high-pass and an
   AGC configured but left off. AI_TALKVQE_CONFIG_S of the Hi3516EV200 SDK,
   0x80 bytes: open mask, work rate, frame, work state, then HPF (0x10), AEC
   (0x18), ANR (0x4c), AGC (0x5c), EQ (0x6c). Xiaomi leaves the rate and the
   frame at 0; here they are the capture's own. The board asks for it in
   placa.conf (MIC_NR=hisi; S95prudynt passes BURBUMARA_MIC_NR). */
#define BM_TALKVQE_ANR 0x20
static void ai_vqe_start(int rate, int samples)
{
    const char *nr = getenv("BURBUMARA_MIC_NR");
    if (!nr || strcmp(nr, "hisi")) return;
    if (!mx.ai_talk_vqe || !mx.ai_vqe_on) {
        BM_LOG("MIC_NR=hisi: this libmpi has no talk VQE");
        return;
    }
    unsigned char c[0x80];
    memset(c, 0, sizeof(c));
    *(uint32_t *)(c + 0x00) = BM_TALKVQE_ANR;
    *(int32_t *)(c + 0x04) = rate;
    *(int32_t *)(c + 0x08) = samples;
    *(int32_t *)(c + 0x10) = 1;    /* HPF: user mode */
    *(int32_t *)(c + 0x14) = 80;   /* HPF: 80 Hz */
    *(int16_t *)(c + 0x50) = 15;   /* ANR: intensity (Xiaomi's) */
    *(int16_t *)(c + 0x52) = 60;   /* ANR: noise threshold, dB (Xiaomi's) */
    *(int32_t *)(c + 0x5c) = 1;    /* AGC: user mode (off: not in the mask) */
    c[0x60] = (unsigned char)-12;  /* AGC: target level, dB */
    c[0x61] = (unsigned char)-50;  /* AGC: noise floor, dB */
    c[0x62] = 1;                   /* AGC: max gain */
    c[0x63] = 1;                   /* AGC: adjust speed */
    int r = mx.ai_talk_vqe(0, 0, 0, 0, c);
    if (!r) r = mx.ai_vqe_on(0, 0);
    if (r) { BM_LOG("microphone noise reduction (HiSilicon ANR): %#x, left off", r); return; }
    ai_vqe = 1;
    BM_LOG("microphone noise reduction: HiSilicon ANR on (%d Hz, %d samples)", rate, samples);
}

static void aio_cfg(v4_aud_cnf *c, int rate, int samples)
{
    memset(c, 0, sizeof(*c));
    c->rate = rate;
    c->bit = V4_AUD_BIT_16;
    c->intf = V4_AUD_INTF_I2S_MASTER;
    c->stereoOn = 0;
    c->frmNum = 30;
    c->packNumPerFrm = samples;
    c->chnNum = 1;
    c->i2sType = V4_AUD_I2ST_INNERCODEC;
}

int bm_hw_ai_open(int rate, int samples)
{
    v4_aud_cnf c;
    if (ai_on) return 0;
    aio_cfg(&c, rate, samples);
    int ret = v4_aud.fnSetDeviceConfig(0, &c);
    if (!ret) ret = v4_aud.fnEnableDevice(0);
    if (!ret) ret = v4_aud.fnEnableChannel(0, 0);
    if (ret) { BM_LOG("AI open (%d Hz): %#x", rate, ret); return -1; }
    acodec_open();
    ai_vqe_start(rate, samples);
    ai_on = 1;
    ai_frame = samples;
    return 0;
}

int bm_hw_ai_close(void)
{
    if (!ai_on) return 0;
    if (ai_vqe && mx.ai_vqe_off) mx.ai_vqe_off(0, 0);
    ai_vqe = 0;
    v4_aud.fnDisableChannel(0, 0);
    v4_aud.fnDisableDevice(0);
    ai_on = 0;
    return 0;
}

int bm_hw_ai_read(int16_t *pcm, int samples, uint64_t *pts, int timeout_ms)
{
    v4_aud_frm f;
    v4_aud_efrm e;
    if (!ai_on) return -1;
    memset(&f, 0, sizeof(f));
    memset(&e, 0, sizeof(e));
    if (v4_aud.fnGetFrame(0, 0, &f, &e, timeout_ms)) return -1;
    int n = f.length / 2;
    if (n > samples) n = samples;
    memcpy(pcm, f.addr[0], n * 2);
    if (pts) *pts = f.timestamp;
    v4_aud.fnFreeFrame(0, 0, &f, &e);
    return n;
}

int bm_hw_ao_open(int rate, int samples)
{
    v4_aud_cnf c;
    if (ao_on) return 0;
    if (!mx.ao_attr || !mx.ao_enable || !mx.ao_chn_enable || !mx.ao_send)
        return -1;
    aio_cfg(&c, rate, samples);
    int ret = mx.ao_attr(0, &c);
    if (!ret) ret = mx.ao_enable(0);
    if (!ret) ret = mx.ao_chn_enable(0, 0);
    if (ret) { BM_LOG("AO open (%d Hz): %#x", rate, ret); return -1; }
    ao_on = 1;
    ao_frame = samples;
    return 0;
}

int bm_hw_ao_close(void)
{
    if (!ao_on) return 0;
    if (mx.ao_chn_disable) mx.ao_chn_disable(0, 0);
    if (mx.ao_disable) mx.ao_disable(0);
    ao_on = 0;
    return 0;
}

int bm_hw_ao_write(const int16_t *pcm, int samples, int block)
{
    if (!ao_on) return -1;
    v4_aud_frm f;
    memset(&f, 0, sizeof(f));
    f.bit = V4_AUD_BIT_16;
    f.addr[0] = (char *)pcm;
    f.length = samples * 2;
    return mx.ao_send(0, 0, &f, block ? -1 : 0) ? -1 : 0;
}

int bm_hw_ao_volume(int db)
{
    if (!mx.ao_volume) return -1;
    if (db < -121) db = -121;
    if (db > 6) db = 6;
    return mx.ao_volume(0, db) ? -1 : 0;
}

int bm_hw_ao_mute(int mute)
{
    return mx.ao_mute && !mx.ao_mute(0, !!mute, NULL) ? 0 : -1;
}

int bm_hw_ao_flush(void)
{
    return mx.ao_clear && !mx.ao_clear(0, 0) ? 0 : -1;
}
