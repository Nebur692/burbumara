/*
 * IMP_FrameSource_*: a FrameSource channel is a VPSS channel of group 0,
 * scaled to the channel's picture size.
 */
#include <string.h>

#include "bm.h"

typedef struct {
    int created, enabled;
    IMPFSChnAttr attr;
    IMPFSChnFifoAttr fifo;
    int depth;
} fs_chn;

static fs_chn chn[BM_FS_MAX];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

#define CHN_OK(n) ((n) >= 0 && (n) < BM_FS_MAX)

static int fps_of(const IMPFSChnAttr *a)
{
    if (a->outFrmRateNum <= 0) return bm_snr.fps;
    int den = a->outFrmRateDen > 0 ? a->outFrmRateDen : 1;
    int fps = a->outFrmRateNum / den;
    if (fps < 1) fps = 1;
    if (bm_snr.fps && fps > bm_snr.fps) fps = bm_snr.fps;
    return fps;
}

int bm_fs_size(int n, int *w, int *h, int *fps)
{
    /* only a running channel has a VPSS output an encoder can be bound to */
    if (!CHN_OK(n) || !chn[n].enabled) return -1;
    if (w) *w = chn[n].attr.picWidth;
    if (h) *h = chn[n].attr.picHeight;
    if (fps) *fps = fps_of(&chn[n].attr);
    return 0;
}

int IMP_FrameSource_GetChnAttr(int n, IMPFSChnAttr *attr)
{
    if (!CHN_OK(n) || !attr) return -1;
    pthread_mutex_lock(&lock);
    if (chn[n].created) *attr = chn[n].attr;
    else {
        memset(attr, 0, sizeof(*attr));
        attr->picWidth = bm_snr.width;
        attr->picHeight = bm_snr.height;
        attr->pixFmt = PIX_FMT_NV12;
        attr->outFrmRateNum = bm_snr.fps;
        attr->outFrmRateDen = 1;
        attr->nrVBs = 2;
        attr->type = FS_PHY_CHANNEL;
    }
    pthread_mutex_unlock(&lock);
    return chn[n].created ? 0 : -1;
}

static int check(int n, const IMPFSChnAttr *a)
{
    if (a->picWidth <= 0 || a->picHeight <= 0) return -1;
    if (bm_snr.width && (a->picWidth > bm_snr.width ||
        a->picHeight > bm_snr.height)) {
        BM_LOG("FrameSource %d: %dx%d is larger than the sensor (%dx%d)", n,
            a->picWidth, a->picHeight, bm_snr.width, bm_snr.height);
        return -1;
    }
    if (a->crop.enable || a->fcrop.enable)
        BM_LOG("FrameSource %d: cropping is not supported, ignored", n);
    return 0;
}

int IMP_FrameSource_CreateChn(int n, IMPFSChnAttr *attr)
{
    if (!CHN_OK(n) || !attr || check(n, attr)) return -1;
    pthread_mutex_lock(&lock);
    int ret = chn[n].created ? -1 : 0;
    if (!ret) {
        chn[n].created = 1;
        chn[n].attr = *attr;
        chn[n].fifo.maxdepth = 0;
        chn[n].fifo.type = FIFO_CACHE_PRIORITY;
    }
    pthread_mutex_unlock(&lock);
    if (!ret) bm_enc_sync();
    return ret;
}

int IMP_FrameSource_SetChnAttr(int n, const IMPFSChnAttr *attr)
{
    if (!CHN_OK(n) || !attr || check(n, attr)) return -1;
    pthread_mutex_lock(&lock);
    int ret = chn[n].created ? 0 : -1;
    /* A running channel keeps its size: prudynt disables it first. */
    if (!ret && chn[n].enabled &&
        (attr->picWidth != chn[n].attr.picWidth ||
         attr->picHeight != chn[n].attr.picHeight)) ret = -1;
    if (!ret) chn[n].attr = *attr;
    pthread_mutex_unlock(&lock);
    return ret;
}

int IMP_FrameSource_EnableChn(int n)
{
    if (!CHN_OK(n)) return -1;
    pthread_mutex_lock(&lock);
    int ret = chn[n].created ? 0 : -1;
    if (!ret && !chn[n].enabled) {
        ret = bm_hw_fs_enable(n, chn[n].attr.picWidth, chn[n].attr.picHeight,
            fps_of(&chn[n].attr));
        if (!ret) chn[n].enabled = 1;
    }
    pthread_mutex_unlock(&lock);
    if (!ret) bm_enc_sync();
    return ret ? -1 : 0;
}

int IMP_FrameSource_DisableChn(int n)
{
    if (!CHN_OK(n)) return -1;
    pthread_mutex_lock(&lock);
    int was = chn[n].enabled;
    chn[n].enabled = 0;
    pthread_mutex_unlock(&lock);
    /* the encoders go first: VENC unbound before its VPSS channel stops */
    if (was) { bm_enc_sync(); bm_hw_fs_disable(n); }
    return 0;
}

int IMP_FrameSource_DestroyChn(int n)
{
    if (!CHN_OK(n)) return -1;
    pthread_mutex_lock(&lock);
    int ret = chn[n].enabled ? -1 : 0;
    if (!ret) memset(&chn[n], 0, sizeof(chn[n]));
    pthread_mutex_unlock(&lock);
    if (!ret) bm_enc_sync();
    return ret;
}

int IMP_FrameSource_GetChnFifoAttr(int n, IMPFSChnFifoAttr *attr)
{
    if (!CHN_OK(n) || !attr || !chn[n].created) return -1;
    *attr = chn[n].fifo;
    return 0;
}

int IMP_FrameSource_SetChnFifoAttr(int n, IMPFSChnFifoAttr *attr)
{
    if (!CHN_OK(n) || !attr || !chn[n].created) return -1;
    chn[n].fifo = *attr;
    return 0;
}

/* Frame depth is the number of pictures kept for IMP_FrameSource_GetFrame,
   which prudynt does not use (it sets 0). */
int IMP_FrameSource_SetFrameDepth(int n, int depth)
{
    if (!CHN_OK(n) || !chn[n].created || depth < 0) return -1;
    chn[n].depth = depth;
    return depth ? -1 : 0;
}

int IMP_FrameSource_GetFrameDepth(int n, int *depth)
{
    if (!CHN_OK(n) || !depth || !chn[n].created) return -1;
    *depth = chn[n].depth;
    return 0;
}

int IMP_FrameSource_ChnStatQuery(int n, IMPFSChannelState *state)
{
    if (!CHN_OK(n) || !state) return -1;
    *state = chn[n].enabled ? IMP_FSCHANNEL_STATE_RUN :
        chn[n].created ? IMP_FSCHANNEL_STATE_OPEN : IMP_FSCHANNEL_STATE_CLOSE;
    return 0;
}
