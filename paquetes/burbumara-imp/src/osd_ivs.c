/*
 * IMP_OSD_* and IMP_IVS_*.
 *
 * OSD: regions are kept so prudynt's bookkeeping works, but nothing is drawn
 * (HiSilicon RGN is not wired yet). Privacy does not depend on it: prudynt
 * hides the scene by replacing the frames with a generated black keyframe.
 *
 * IVS (motion detection): not available; creating a group fails and prudynt
 * runs without motion. Frigate detects motion on its own.
 */
#include <string.h>

#include <imp/imp_ivs.h>
#include <imp/imp_ivs_move.h>
#include <imp/imp_osd.h>

#include "bm.h"

#define RGN_MAX 32

static struct {
    int used;
    IMPOSDRgnAttr attr;
    IMPOSDGrpRgnAttr grp[BM_GRP_MAX];
    int reg[BM_GRP_MAX];
} rgn[RGN_MAX];

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int warned;

#define RGN_OK(h) ((h) >= 0 && (h) < RGN_MAX && rgn[h].used)
#define GRP_OK(g) ((g) >= 0 && (g) < BM_GRP_MAX)

int IMP_OSD_SetPoolSize(int size) { (void)size; return 0; }
int IMP_OSD_CreateGroup(int g) { return GRP_OK(g) ? 0 : -1; }
int IMP_OSD_DestroyGroup(int g) { return GRP_OK(g) ? 0 : -1; }
int IMP_OSD_Start(int g) { return GRP_OK(g) ? 0 : -1; }
int IMP_OSD_Stop(int g) { return GRP_OK(g) ? 0 : -1; }

IMPRgnHandle IMP_OSD_CreateRgn(IMPOSDRgnAttr *attr)
{
    pthread_mutex_lock(&lock);
    if (!warned) {
        BM_LOG("OSD regions are accepted but not drawn on this camera");
        warned = 1;
    }
    int h = INVHANDLE;
    for (int i = 0; i < RGN_MAX; i++)
        if (!rgn[i].used) {
            memset(&rgn[i], 0, sizeof(rgn[i]));
            rgn[i].used = 1;
            if (attr) rgn[i].attr = *attr;
            h = i;
            break;
        }
    pthread_mutex_unlock(&lock);
    return h;
}

void IMP_OSD_DestroyRgn(IMPRgnHandle h)
{
    pthread_mutex_lock(&lock);
    if (RGN_OK(h)) rgn[h].used = 0;
    pthread_mutex_unlock(&lock);
}

int IMP_OSD_RegisterRgn(IMPRgnHandle h, int g, IMPOSDGrpRgnAttr *a)
{
    if (!RGN_OK(h) || !GRP_OK(g)) return -1;
    rgn[h].reg[g] = 1;
    if (a) rgn[h].grp[g] = *a;
    return 0;
}

int IMP_OSD_UnRegisterRgn(IMPRgnHandle h, int g)
{
    if (!RGN_OK(h) || !GRP_OK(g)) return -1;
    rgn[h].reg[g] = 0;
    return 0;
}

int IMP_OSD_SetRgnAttr(IMPRgnHandle h, IMPOSDRgnAttr *a)
{
    if (!RGN_OK(h) || !a) return -1;
    rgn[h].attr = *a;
    return 0;
}

int IMP_OSD_GetRgnAttr(IMPRgnHandle h, IMPOSDRgnAttr *a)
{
    if (!RGN_OK(h) || !a) return -1;
    *a = rgn[h].attr;
    return 0;
}

int IMP_OSD_UpdateRgnAttrData(IMPRgnHandle h, IMPOSDRgnAttrData *d)
{
    if (!RGN_OK(h) || !d) return -1;
    rgn[h].attr.data = *d;
    return 0;
}

int IMP_OSD_SetGrpRgnAttr(IMPRgnHandle h, int g, IMPOSDGrpRgnAttr *a)
{
    if (!RGN_OK(h) || !GRP_OK(g) || !a || !rgn[h].reg[g]) return -1;
    rgn[h].grp[g] = *a;
    return 0;
}

int IMP_OSD_GetGrpRgnAttr(IMPRgnHandle h, int g, IMPOSDGrpRgnAttr *a)
{
    if (!RGN_OK(h) || !GRP_OK(g) || !a || !rgn[h].reg[g]) return -1;
    *a = rgn[h].grp[g];
    return 0;
}

int IMP_OSD_ShowRgn(IMPRgnHandle h, int g, int show)
{
    if (!RGN_OK(h) || !GRP_OK(g) || !rgn[h].reg[g]) return -1;
    rgn[h].grp[g].show = show;
    return 0;
}

/* ---- IVS ---- */

int IMP_IVS_CreateGroup(int g) { (void)g; return -1; }
int IMP_IVS_DestroyGroup(int g) { (void)g; return 0; }
IMPIVSInterface *IMP_IVS_CreateMoveInterface(IMP_IVS_MoveParam *p) { (void)p; return NULL; }
void IMP_IVS_DestroyMoveInterface(IMPIVSInterface *i) { (void)i; }
int IMP_IVS_CreateChn(int c, IMPIVSInterface *h) { (void)c; (void)h; return -1; }
int IMP_IVS_DestroyChn(int c) { (void)c; return 0; }
int IMP_IVS_RegisterChn(int g, int c) { (void)g; (void)c; return -1; }
int IMP_IVS_UnRegisterChn(int c) { (void)c; return 0; }
int IMP_IVS_StartRecvPic(int c) { (void)c; return -1; }
int IMP_IVS_StopRecvPic(int c) { (void)c; return 0; }
int IMP_IVS_PollingResult(int c, int ms) { (void)c; (void)ms; return -1; }
int IMP_IVS_GetResult(int c, void **r) { (void)c; (void)r; return -1; }
int IMP_IVS_ReleaseResult(int c, void *r) { (void)c; (void)r; return 0; }
