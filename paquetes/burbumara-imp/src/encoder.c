/*
 * IMP_Encoder_*: an encoder channel is a VENC channel.
 *
 * Ingenic creates a channel, registers it with a group and binds the group
 * to a FrameSource, in any order. The VENC channel is only created once all
 * three are known (bm_enc_sync), because on HiSilicon its picture size must
 * be the VPSS channel's: the encoder does not scale.
 *
 * GetStream hands prudynt one frame, one pack per NAL unit, each starting
 * with a 4-byte start code (prudynt reads the NAL header at offset 4), in
 * one contiguous buffer, so pack offsets never wrap.
 */
#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "bm.h"

typedef struct {
    int created, grp, want_recv;
    int hw, hw_fs, receiving;  /* VENC channel state */
    IMPEncoderChnAttr attr;
    bm_frame frame;
    IMPEncoderPack pack[BM_PACK_MAX];
    uint32_t seq;
} enc_chn;

static enc_chn chn[BM_ENC_MAX];
static int grp_on[BM_GRP_MAX];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

#define CHN_OK(n) ((n) >= 0 && (n) < BM_ENC_MAX)
#define GRP_OK(g) ((g) >= 0 && (g) < BM_GRP_MAX)

static int type_of(const IMPEncoderChnAttr *a)
{
    return (a->encAttr.eProfile >> 24) & 0xff;
}

int IMP_Encoder_CreateGroup(int g)
{
    if (!GRP_OK(g)) return -1;
    grp_on[g] = 1;
    return 0;
}

int IMP_Encoder_DestroyGroup(int g)
{
    if (!GRP_OK(g)) return -1;
    for (int i = 0; i < BM_ENC_MAX; i++)
        if (chn[i].created && chn[i].grp == g) return -1;
    grp_on[g] = 0;
    return 0;
}

int IMP_Encoder_SetDefaultParam(IMPEncoderChnAttr *a, IMPEncoderProfile profile,
    IMPEncoderRcMode rcMode, uint16_t w, uint16_t h, uint32_t num,
    uint32_t den, uint32_t gop, int maxSameScene, int initQP, uint32_t kbps)
{
    if (!a) return -1;
    memset(a, 0, sizeof(*a));
    a->encAttr.eProfile = profile;
    a->encAttr.uWidth = w;
    a->encAttr.uHeight = h;
    a->encAttr.ePicFormat = IMP_ENC_PIC_FORMAT_420_8BITS;
    a->rcAttr.outFrmRate.frmRateNum = num;
    a->rcAttr.outFrmRate.frmRateDen = den ? den : 1;
    a->gopAttr.uGopCtrlMode = IMP_ENC_GOP_CTRL_MODE_DEFAULT;
    a->gopAttr.uGopLength = gop;
    a->gopAttr.uMaxSameSenceCnt = maxSameScene;

    IMPEncoderAttrRcMode *rc = &a->rcAttr.attrRcMode;
    rc->rcMode = rcMode;
    switch (rcMode) {
    case IMP_ENC_RC_MODE_FIXQP:
        rc->attrFixQp.iInitialQP = initQP;
        break;
    case IMP_ENC_RC_MODE_CBR:
        rc->attrCbr.uTargetBitRate = kbps;
        rc->attrCbr.iInitialQP = initQP;
        rc->attrCbr.iMinQP = 15;
        rc->attrCbr.iMaxQP = 48;
        break;
    case IMP_ENC_RC_MODE_VBR:
        rc->attrVbr.uTargetBitRate = kbps;
        rc->attrVbr.uMaxBitRate = kbps * 4 / 3;
        rc->attrVbr.iInitialQP = initQP;
        rc->attrVbr.iMinQP = 15;
        rc->attrVbr.iMaxQP = 48;
        break;
    case IMP_ENC_RC_MODE_CAPPED_VBR:
    case IMP_ENC_RC_MODE_CAPPED_QUALITY:
        rc->attrCappedVbr.uTargetBitRate = kbps;
        rc->attrCappedVbr.uMaxBitRate = kbps * 4 / 3;
        rc->attrCappedVbr.iInitialQP = initQP;
        rc->attrCappedVbr.iMinQP = 15;
        rc->attrCappedVbr.iMaxQP = 48;
        rc->attrCappedVbr.uMaxPSNR = 42;
        break;
    default:
        return -1;
    }
    return 0;
}

/* IMP attributes -> what the VENC channel needs. The picture size is the
   FrameSource's: the VENC cannot scale. */
static int venc_cfg(const enc_chn *c, int fs, bm_venc_cfg *v)
{
    const IMPEncoderChnAttr *a = &c->attr;
    const IMPEncoderAttrRcMode *rc = &a->rcAttr.attrRcMode;
    int fs_w, fs_h, fs_fps;

    if (bm_fs_size(fs, &fs_w, &fs_h, &fs_fps)) return -1;
    memset(v, 0, sizeof(*v));

    switch (type_of(a)) {
    case IMP_ENC_TYPE_AVC: v->codec = 0; break;
    case IMP_ENC_TYPE_HEVC: v->codec = 1; break;
    case IMP_ENC_TYPE_JPEG: v->codec = 2; break;
    default: return -1;
    }
    v->profile = a->encAttr.eProfile & 0xff; /* 66 / 77 / 100 */
    v->width = fs_w;
    v->height = fs_h;
    if (a->encAttr.uWidth != fs_w || a->encAttr.uHeight != fs_h)
        BM_LOG("encoder %d: %ux%u asked, the FrameSource gives %dx%d: using that",
            (int)(c - chn), a->encAttr.uWidth, a->encAttr.uHeight, fs_w, fs_h);

    uint32_t den = a->rcAttr.outFrmRate.frmRateDen ? a->rcAttr.outFrmRate.frmRateDen : 1;
    v->fps = a->rcAttr.outFrmRate.frmRateNum / den;
    if (v->fps <= 0 || v->fps > fs_fps) v->fps = fs_fps;
    v->gop = a->gopAttr.uGopLength ? a->gopAttr.uGopLength : v->fps * 2;
    /* As Ingenic's libimp does (imp_encoder.h, IMP_Encoder_SetDefaultParam:
     * "GOPLength = uGopLength * uMaxSameSenceCnt"): an I frame every
     * gop x count frames. Measured on the T31 of the MJSXJ03HL: gop 15 and
     * count 2 give an I frame every 30. */
    if (a->gopAttr.uMaxSameSenceCnt > 1)
        v->gop *= a->gopAttr.uMaxSameSenceCnt;

    v->rc = rc->rcMode;
    switch (rc->rcMode) {
    case IMP_ENC_RC_MODE_FIXQP:
        v->qp = rc->attrFixQp.iInitialQP;
        break;
    case IMP_ENC_RC_MODE_CBR:
        v->bitrate = v->max_bitrate = rc->attrCbr.uTargetBitRate;
        v->min_qp = rc->attrCbr.iMinQP;
        v->max_qp = rc->attrCbr.iMaxQP;
        break;
    case IMP_ENC_RC_MODE_VBR:
        v->bitrate = rc->attrVbr.uTargetBitRate;
        v->max_bitrate = rc->attrVbr.uMaxBitRate;
        v->min_qp = rc->attrVbr.iMinQP;
        v->max_qp = rc->attrVbr.iMaxQP;
        break;
    default: /* capped VBR / capped quality */
        v->bitrate = rc->attrCappedVbr.uTargetBitRate;
        v->max_bitrate = rc->attrCappedVbr.uMaxBitRate;
        v->min_qp = rc->attrCappedVbr.iMinQP;
        v->max_qp = rc->attrCappedVbr.iMaxQP;
        break;
    }
    if (v->max_bitrate < v->bitrate) v->max_bitrate = v->bitrate;
    return 0;
}

static void hw_down(int n)
{
    enc_chn *c = &chn[n];
    if (!c->hw) return;
    if (c->receiving) bm_hw_venc_stop(n);
    bm_hw_venc_unbind(n, c->hw_fs);
    bm_hw_venc_destroy(n);
    c->hw = c->receiving = 0;
    c->hw_fs = -1;
}

static int hw_up(int n, int fs)
{
    enc_chn *c = &chn[n];
    bm_venc_cfg v;
    if (venc_cfg(c, fs, &v)) return -1;
    if (bm_hw_venc_create(n, &v)) return -1;
    if (bm_hw_venc_bind(n, fs)) { bm_hw_venc_destroy(n); return -1; }
    c->hw = 1;
    c->hw_fs = fs;
    if (c->want_recv && !bm_hw_venc_start(n)) c->receiving = 1;
    BM_DBG("encoder %d up: fs %d, codec %d, %dx%d@%d, rc %d, %d/%d kbps",
        n, fs, v.codec, v.width, v.height, v.fps, v.rc, v.bitrate,
        v.max_bitrate);
    return 0;
}

/* Brings every encoder channel in line with the graph. */
int bm_enc_sync(void)
{
    int ret = 0;
    if (!bm_hw_started()) return 0;
    pthread_mutex_lock(&lock);
    for (int n = 0; n < BM_ENC_MAX; n++) {
        enc_chn *c = &chn[n];
        int fs = (c->created && c->grp >= 0) ? bm_fs_of_group(c->grp) : -1;
        if (fs >= 0 && bm_fs_size(fs, NULL, NULL, NULL)) fs = -1;
        if (c->hw && c->hw_fs != fs) hw_down(n);
        if (!c->hw && fs >= 0 && hw_up(n, fs)) ret = -1;
    }
    pthread_mutex_unlock(&lock);
    return ret;
}

int IMP_Encoder_CreateChn(int n, const IMPEncoderChnAttr *attr)
{
    if (!CHN_OK(n) || !attr) return -1;
    int t = type_of(attr);
    if (t != IMP_ENC_TYPE_AVC && t != IMP_ENC_TYPE_HEVC && t != IMP_ENC_TYPE_JPEG)
        return -1;
    pthread_mutex_lock(&lock);
    int ret = chn[n].created ? -1 : 0;
    if (!ret) {
        bm_frame keep = chn[n].frame;
        memset(&chn[n], 0, sizeof(chn[n]));
        chn[n].frame = keep;
        chn[n].created = 1;
        chn[n].grp = -1;
        chn[n].hw_fs = -1;
        chn[n].attr = *attr;
    }
    pthread_mutex_unlock(&lock);
    return ret;
}

int IMP_Encoder_DestroyChn(int n)
{
    if (!CHN_OK(n)) return -1;
    pthread_mutex_lock(&lock);
    hw_down(n);
    chn[n].created = 0;
    chn[n].grp = -1;
    chn[n].want_recv = 0;
    pthread_mutex_unlock(&lock);
    return 0;
}

int IMP_Encoder_GetChnAttr(int n, IMPEncoderChnAttr *const attr)
{
    if (!CHN_OK(n) || !attr || !chn[n].created) return -1;
    *attr = chn[n].attr;
    return 0;
}

int IMP_Encoder_RegisterChn(int g, int n)
{
    if (!GRP_OK(g) || !CHN_OK(n) || !chn[n].created) return -1;
    pthread_mutex_lock(&lock);
    int ret = (chn[n].grp >= 0 && chn[n].grp != g) ? -1 : 0;
    if (!ret) chn[n].grp = g;
    pthread_mutex_unlock(&lock);
    return ret ? -1 : bm_enc_sync();
}

int IMP_Encoder_UnRegisterChn(int n)
{
    if (!CHN_OK(n)) return -1;
    pthread_mutex_lock(&lock);
    hw_down(n);
    chn[n].grp = -1;
    pthread_mutex_unlock(&lock);
    return 0;
}

int IMP_Encoder_StartRecvPic(int n)
{
    if (!CHN_OK(n) || !chn[n].created) return -1;
    pthread_mutex_lock(&lock);
    int ret = 0;
    chn[n].want_recv = 1;
    if (chn[n].hw && !chn[n].receiving) {
        ret = bm_hw_venc_start(n);
        if (!ret) chn[n].receiving = 1;
    }
    pthread_mutex_unlock(&lock);
    return ret ? -1 : 0;
}

int IMP_Encoder_StopRecvPic(int n)
{
    if (!CHN_OK(n) || !chn[n].created) return -1;
    pthread_mutex_lock(&lock);
    chn[n].want_recv = 0;
    if (chn[n].receiving) bm_hw_venc_stop(n);
    chn[n].receiving = 0;
    pthread_mutex_unlock(&lock);
    return 0;
}

int IMP_Encoder_PollingStream(int n, uint32_t timeoutMsec)
{
    if (!CHN_OK(n) || !chn[n].created) return -1;
    int fd = chn[n].receiving ? bm_hw_venc_fd(n) : -1;
    if (fd < 0) {
        /* not running yet: behave like an empty wait */
        usleep((timeoutMsec ? timeoutMsec : 1) * 1000);
        return -1;
    }
    struct pollfd p = { .fd = fd, .events = POLLIN };
    int r;
    do r = poll(&p, 1, (int)timeoutMsec);
    while (r < 0 && errno == EINTR);
    return r > 0 ? 0 : -1;
}

int IMP_Encoder_GetFd(int n)
{
    if (!CHN_OK(n) || !chn[n].receiving) return -1;
    return bm_hw_venc_fd(n);
}

/* Finds the next Annex-B start code at or after i; *sc gets its length. */
static uint32_t next_sc(const uint8_t *d, uint32_t len, uint32_t i, int *sc)
{
    for (; i + 3 <= len; i++) {
        if (d[i] || d[i + 1]) continue;
        if (d[i + 2] == 1) { *sc = 3; return i; }
        if (d[i + 2] == 0 && i + 4 <= len && d[i + 3] == 1) { *sc = 4; return i; }
    }
    *sc = 0;
    return len;
}

/* Rewrites the frame so every NAL starts with a 4-byte start code and fills
   one pack per NAL. Returns the number of packs. */
static int split(enc_chn *c, int hevc, int64_t ts)
{
    bm_frame *f = &c->frame;
    int sc, np = 0;
    uint32_t i = next_sc(f->data, f->len, 0, &sc);

    /* JPEG, or a stream with no start code: one pack */
    if (type_of(&c->attr) == IMP_ENC_TYPE_JPEG || sc == 0) {
        memset(&c->pack[0], 0, sizeof(c->pack[0]));
        c->pack[0].offset = 0;
        c->pack[0].length = f->len;
        c->pack[0].timestamp = ts;
        c->pack[0].frameEnd = 1;
        c->pack[0].sliceType = IMP_ENC_SLICE_I;
        return 1;
    }

    /* Three-byte start codes become four: count them to size the buffer. */
    uint32_t extra = 0, j = i;
    int s2;
    while (j < f->len) {
        if (sc == 3) extra++;
        j = next_sc(f->data, f->len, j + sc, &s2);
        sc = s2;
    }
    if (extra) {
        if (f->len + extra > f->cap) return -1;
        /* walk backwards, moving each NAL right by the codes still to add */
        uint32_t starts[BM_PACK_MAX * 4];
        int lens[BM_PACK_MAX * 4], k = 0;
        j = next_sc(f->data, f->len, 0, &sc);
        while (j < f->len && k < (int)(sizeof(starts) / sizeof(starts[0]))) {
            starts[k] = j;
            lens[k++] = sc;
            j = next_sc(f->data, f->len, j + sc, &sc);
        }
        uint32_t end = f->len, shift = extra;
        for (int m = k - 1; m >= 0; m--) {
            uint32_t body = starts[m] + lens[m];
            memmove(f->data + body + shift, f->data + body, end - body);
            if (lens[m] == 3) shift--;
            uint8_t *p = f->data + starts[m] + shift;
            p[0] = p[1] = p[2] = 0;
            p[3] = 1;
            end = starts[m];
        }
        f->len += extra;
    }

    j = next_sc(f->data, f->len, 0, &sc);
    while (j < f->len && np < BM_PACK_MAX) {
        int sc2;
        uint32_t nxt = next_sc(f->data, f->len, j + sc, &sc2);
        IMPEncoderPack *p = &c->pack[np++];
        memset(p, 0, sizeof(*p));
        p->offset = j;
        p->length = nxt - j;
        p->timestamp = ts;
        uint8_t h = (j + 4 < f->len) ? f->data[j + 4] : 0;
        if (hevc) {
            int t = (h >> 1) & 0x3f;
            p->nalType.h265NalType = t;
            p->sliceType = (t >= 16 && t <= 21) ? IMP_ENC_SLICE_I :
                (t < 16 ? IMP_ENC_SLICE_P : IMP_ENC_SLICE_MAX_ENUM);
        } else {
            int t = h & 0x1f;
            p->nalType.h264NalType = t;
            p->sliceType = (t == 5) ? IMP_ENC_SLICE_I :
                (t == 1 ? IMP_ENC_SLICE_P : IMP_ENC_SLICE_MAX_ENUM);
        }
        j = nxt;
        sc = sc2;
    }
    if (np) c->pack[np - 1].frameEnd = 1;
    return np;
}

static int alloc_buf(bm_frame *f, uint32_t want)
{
    if (f->cap >= want) return 0;
    if (f->data) munmap(f->data, f->cap);
    uint32_t cap = (want + 0xffff) & ~0xffffu;
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#ifdef MAP_32BIT
    /* IMPEncoderStream.virAddr is 32 bits: on a 64-bit test bench the buffer
       must live below 4 GiB. */
    flags |= MAP_32BIT;
#endif
    void *p = mmap(NULL, cap, PROT_READ | PROT_WRITE, flags, -1, 0);
    if (p == MAP_FAILED) { f->data = NULL; f->cap = 0; return -1; }
    f->data = p;
    f->cap = cap;
    return 0;
}

int IMP_Encoder_GetStream(int n, IMPEncoderStream *stream, bool block)
{
    if (!CHN_OK(n) || !stream || !chn[n].created) return -1;
    enc_chn *c = &chn[n];
    if (!c->receiving) return -1;

    /* worst case for a frame: the VENC stream buffer (w*h*3/4 for 1080p,
       see hisi.c) plus a byte per NAL for start-code rewrites */
    if (alloc_buf(&c->frame, 2 * 1024 * 1024)) return -1;
    int r = bm_hw_venc_read(n, &c->frame, block ? 2000 : 0);
    if (r) return -1;

    int64_t ts = bm_ts_rebase(c->frame.pts);
    int hevc = type_of(&c->attr) == IMP_ENC_TYPE_HEVC;
    int np = split(c, hevc, ts);
    if (np <= 0) return -1;

    memset(stream, 0, sizeof(*stream));
    stream->phyAddr = 0;
    stream->virAddr = (uint32_t)(uintptr_t)c->frame.data;
    stream->streamSize = c->frame.len;
    stream->pack = c->pack;
    stream->packCount = np;
    stream->seq = c->seq++;
    stream->isVI = 0;
    if (type_of(&c->attr) == IMP_ENC_TYPE_JPEG)
        stream->jpegInfo.iNumBytes = c->frame.len;
    else
        stream->streamInfo.iNumBytes = c->frame.len;
    return 0;
}

/* The MPI buffer was already released when the frame was copied. */
int IMP_Encoder_ReleaseStream(int n, IMPEncoderStream *stream)
{
    (void)stream;
    return CHN_OK(n) ? 0 : -1;
}

int IMP_Encoder_Query(int n, IMPEncoderChnStat *stat)
{
    if (!CHN_OK(n) || !stat) return -1;
    memset(stat, 0, sizeof(*stat));
    stat->registered = chn[n].grp >= 0;
    stat->work_done = !chn[n].receiving;
    return 0;
}

/* A channel whose frame source is off has no VENC: the one it gets when the
 * source comes back starts with an IDR, so there is nothing to ask for. */
int IMP_Encoder_RequestIDR(int n)
{
    if (!CHN_OK(n) || !chn[n].created) return -1;
    if (!chn[n].hw) return 0;
    return bm_hw_venc_idr(n) ? -1 : 0;
}

int IMP_Encoder_FlushStream(int n)
{
    /* Ingenic: drop the queued frames and start again with an IDR. */
    if (!CHN_OK(n) || !chn[n].created) return -1;
    if (!chn[n].hw) return 0;
    return bm_hw_venc_idr(n) ? -1 : 0;
}

int IMP_Encoder_GetChnAttrRcMode(int n, IMPEncoderAttrRcMode *rc)
{
    if (!CHN_OK(n) || !rc || !chn[n].created) return -1;
    *rc = chn[n].attr.rcAttr.attrRcMode;
    return 0;
}

/* Changes that need a new VENC channel: recreate it with the new values. */
static int rebuild(int n)
{
    if (!chn[n].hw) return 0;
    int fs = chn[n].hw_fs;
    hw_down(n);
    return hw_up(n, fs);
}

int IMP_Encoder_SetChnAttrRcMode(int n, const IMPEncoderAttrRcMode *rc)
{
    if (!CHN_OK(n) || !rc || !chn[n].created) return -1;
    pthread_mutex_lock(&lock);
    chn[n].attr.rcAttr.attrRcMode = *rc;
    int ret = rebuild(n);
    pthread_mutex_unlock(&lock);
    return ret ? -1 : 0;
}

int IMP_Encoder_SetChnBitRate(int n, int target, int max)
{
    /* documented in bit/s; the attributes and the VENC use kbit/s */
    if (!CHN_OK(n) || !chn[n].created || target <= 0) return -1;
    int kt = target >= 100000 ? target / 1000 : target;
    int km = max >= 100000 ? max / 1000 : max;
    if (km < kt) km = kt;
    pthread_mutex_lock(&lock);
    IMPEncoderAttrRcMode *rc = &chn[n].attr.rcAttr.attrRcMode;
    switch (rc->rcMode) {
    case IMP_ENC_RC_MODE_CBR: rc->attrCbr.uTargetBitRate = kt; break;
    case IMP_ENC_RC_MODE_VBR:
        rc->attrVbr.uTargetBitRate = kt; rc->attrVbr.uMaxBitRate = km; break;
    case IMP_ENC_RC_MODE_CAPPED_VBR:
    case IMP_ENC_RC_MODE_CAPPED_QUALITY:
        rc->attrCappedVbr.uTargetBitRate = kt;
        rc->attrCappedVbr.uMaxBitRate = km; break;
    default: break;
    }
    int ret = chn[n].hw ? bm_hw_venc_bitrate(n, kt, km) : 0;
    pthread_mutex_unlock(&lock);
    return ret ? -1 : 0;
}

int IMP_Encoder_SetChnFrmRate(int n, const IMPEncoderFrmRate *fps)
{
    if (!CHN_OK(n) || !fps || !chn[n].created || !fps->frmRateNum) return -1;
    pthread_mutex_lock(&lock);
    chn[n].attr.rcAttr.outFrmRate = *fps;
    int f = fps->frmRateNum / (fps->frmRateDen ? fps->frmRateDen : 1);
    int ret = chn[n].hw ? bm_hw_venc_fps(n, f) : 0;
    pthread_mutex_unlock(&lock);
    return ret ? -1 : 0;
}

int IMP_Encoder_GetChnFrmRate(int n, IMPEncoderFrmRate *fps)
{
    if (!CHN_OK(n) || !fps || !chn[n].created) return -1;
    *fps = chn[n].attr.rcAttr.outFrmRate;
    return 0;
}

int IMP_Encoder_SetChnGopLength(int n, int gop)
{
    if (!CHN_OK(n) || !chn[n].created || gop <= 0) return -1;
    pthread_mutex_lock(&lock);
    chn[n].attr.gopAttr.uGopLength = gop;
    int ret = chn[n].hw ? bm_hw_venc_gop(n, gop) : 0;
    pthread_mutex_unlock(&lock);
    return ret ? -1 : 0;
}

static int set_qp(int n, int qp, int min, int max)
{
    if (!CHN_OK(n) || !chn[n].created) return -1;
    pthread_mutex_lock(&lock);
    IMPEncoderAttrRcMode *rc = &chn[n].attr.rcAttr.attrRcMode;
    switch (rc->rcMode) {
    case IMP_ENC_RC_MODE_FIXQP: if (qp >= 0) rc->attrFixQp.iInitialQP = qp; break;
    case IMP_ENC_RC_MODE_CBR:
        if (min >= 0) { rc->attrCbr.iMinQP = min; rc->attrCbr.iMaxQP = max; } break;
    case IMP_ENC_RC_MODE_VBR:
        if (min >= 0) { rc->attrVbr.iMinQP = min; rc->attrVbr.iMaxQP = max; } break;
    default:
        if (min >= 0) { rc->attrCappedVbr.iMinQP = min; rc->attrCappedVbr.iMaxQP = max; }
        break;
    }
    int ret = rebuild(n);
    pthread_mutex_unlock(&lock);
    return ret ? -1 : 0;
}

int IMP_Encoder_SetChnQp(int n, int qp) { return set_qp(n, qp, -1, -1); }

int IMP_Encoder_SetChnQpBounds(int n, int min, int max)
{
    if (min < 0 || max < min || max > 51) return -1;
    return set_qp(n, -1, min, max);
}

/* The VENC derives the I/P quality step from the GOP; accept and keep. */
int IMP_Encoder_SetChnQpIPDelta(int n, int delta)
{
    (void)delta;
    return CHN_OK(n) && chn[n].created ? 0 : -1;
}

/* A JPEG channel smaller than its FrameSource: the VENC cannot scale, so
   snapshots come out at the FrameSource's size (logged in venc_cfg). */
int IMP_Encoder_SetChnResizeMode(int n, int en)
{
    (void)en;
    return CHN_OK(n) && chn[n].created ? 0 : -1;
}

/* Ingenic-only features: report success, as there is nothing to share. */
int IMP_Encoder_SetbufshareChn(int n, int share)
{
    (void)share;
    return CHN_OK(n) ? 0 : -1;
}

int IMP_Encoder_SetFisheyeEnableStatus(int n, int en)
{
    return CHN_OK(n) && !en ? 0 : -1;
}

int IMP_Encoder_SetStreamBufSize(int n, uint32_t size)
{
    (void)size;
    return CHN_OK(n) ? 0 : -1;
}

int IMP_Encoder_SetMaxStreamCnt(int n, int cnt)
{
    (void)cnt;
    return CHN_OK(n) ? 0 : -1;
}

int IMP_Encoder_GetChnEncType(int n, IMPEncoderEncType *t)
{
    if (!CHN_OK(n) || !t || !chn[n].created) return -1;
    *t = (IMPEncoderEncType)type_of(&chn[n].attr);
    return 0;
}
