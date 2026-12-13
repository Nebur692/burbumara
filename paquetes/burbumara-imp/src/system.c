/*
 * IMP_System_*, the cell graph (Bind/UnBind), IMP_ISP_Open/AddSensor/
 * EnableSensor and SU_Base: the start-up sequence prudynt runs.
 */
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <sysutils/su_base.h>

#include "bm.h"

int bm_debug;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int isp_open, sensor_added, sensor_on, sys_on;

/* Where each OSD / encoder group takes its pictures from (-1: unknown). */
static int osd_src[BM_GRP_MAX] = {-1, -1, -1, -1, -1, -1};
static int enc_src[BM_GRP_MAX] = {-1, -1, -1, -1, -1, -1};

/* IMP timestamps run from IMP_System_RebaseTimeStamp(); the MPI's from boot. */
static int64_t ts_offset;

static __attribute__((constructor)) void bm_init(void)
{
    const char *d = getenv("BURBUMARA_IMP_DEBUG");
    bm_debug = d && *d && *d != '0';
}

int64_t bm_ts_rebase(uint64_t mpi_us)
{
    return (int64_t)mpi_us + ts_offset;
}

int bm_fs_of_group(int grp)
{
    if (grp < 0 || grp >= BM_GRP_MAX) return -1;
    return enc_src[grp];
}

/* ---- version / info ---- */

int IMP_System_GetVersion(IMPVersion *pstVersion)
{
    if (!pstVersion) return -1;
    snprintf(pstVersion->aVersion, sizeof(pstVersion->aVersion),
        "IMP-burbumara-hisi-v4");
    return 0;
}

const char *IMP_System_GetCPUInfo(void)
{
    /* prudynt only logs it, and keys its T31 paths on PLATFORM_T31 at build
       time, not on this string. */
    static char cpu[32];
    FILE *f;
    if (cpu[0]) return cpu;
    strcpy(cpu, "Hi3518EV300");
    if ((f = fopen("/proc/device-tree/compatible", "r"))) {
        char buf[128] = {0};
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        /* "hisilicon,hi3518ev300..." */
        char *p = n ? strstr(buf, ",hi") : NULL;
        if (p) {
            p++;
            int i = 0;
            while (p[i] && p[i] != '-' && i < (int)sizeof(cpu) - 1) {
                cpu[i] = (i < 2) ? (p[i] & ~0x20) : p[i];
                if (i >= 2 && p[i] >= 'a' && p[i] <= 'z') cpu[i] &= ~0x20;
                i++;
            }
            cpu[i] = 0;
        }
    }
    return cpu;
}

int SU_Base_GetVersion(SUVersion *version)
{
    if (!version) return -1;
    memset(version, 0, sizeof(*version));
    snprintf(version->chr, sizeof(version->chr), "SU-burbumara-hisi");
    return 0;
}

/* ---- ISP / sensor: the HiSilicon pipeline is brought up in stages ---- */

int IMP_ISP_Open(void)
{
    int ret = 0;
    pthread_mutex_lock(&lock);
    if (!isp_open && !(ret = bm_hw_open())) isp_open = 1;
    pthread_mutex_unlock(&lock);
    return ret ? -1 : 0;
}

int IMP_ISP_Close(void)
{
    pthread_mutex_lock(&lock);
    /* prudynt closes and reopens the ISP before adding the sensor; nothing
       has been started then, so there is nothing to undo. Once the pipeline
       runs, a close is the end of the process. */
    if (sys_on) { bm_hw_stop(); sys_on = 0; sensor_on = 0; }
    sensor_added = 0;
    isp_open = 0;
    pthread_mutex_unlock(&lock);
    return 0;
}

int IMP_ISP_AddSensor(IMPSensorInfo *pinfo)
{
    int ret = 0;
    (void)pinfo; /* the sensor is the one the ini describes */
    pthread_mutex_lock(&lock);
    if (!isp_open) ret = -1;
    else if (!sensor_added) {
        if ((ret = bm_hw_sensor()) == 0) {
            sensor_added = 1;
            bm_publish_sensor();
        }
    }
    pthread_mutex_unlock(&lock);
    if (ret) BM_LOG("AddSensor failed");
    return ret ? -1 : 0;
}

int IMP_ISP_DelSensor(IMPSensorInfo *pinfo)
{
    (void)pinfo;
    pthread_mutex_lock(&lock);
    sensor_added = 0;
    pthread_mutex_unlock(&lock);
    return 0;
}

int IMP_ISP_EnableSensor(void)
{
    pthread_mutex_lock(&lock);
    int ret = sensor_added ? 0 : -1;
    if (!ret) sensor_on = 1;
    pthread_mutex_unlock(&lock);
    return ret;
}

int IMP_ISP_DisableSensor(void)
{
    pthread_mutex_lock(&lock);
    sensor_on = 0;
    pthread_mutex_unlock(&lock);
    return 0;
}

int IMP_ISP_EnableTuning(void) { return sys_on ? 0 : -1; }
int IMP_ISP_DisableTuning(void) { return 0; }

/* ---- system ---- */

int IMP_System_Init(void)
{
    int ret = 0;
    pthread_mutex_lock(&lock);
    if (!sensor_on) ret = -1;
    else if (!sys_on) {
        /* VB pools, SYS, VI, ISP and the VPSS group all start here: on
           HiSilicon the sensor cannot be enabled on its own. */
        if ((ret = bm_hw_start()) == 0) {
            sys_on = 1;
            ts_offset = 0;
        }
    }
    pthread_mutex_unlock(&lock);
    if (ret) BM_LOG("System_Init failed");
    return ret ? -1 : 0;
}

int IMP_System_Exit(void)
{
    pthread_mutex_lock(&lock);
    if (sys_on) bm_hw_stop();
    sys_on = 0;
    pthread_mutex_unlock(&lock);
    return 0;
}

int IMP_System_RebaseTimeStamp(int64_t basets)
{
    ts_offset = basets - (int64_t)bm_hw_now_us();
    return 0;
}

int64_t IMP_System_GetTimeStamp(void)
{
    return bm_ts_rebase(bm_hw_now_us());
}

/* ---- the cell graph ---- */

static int cell_ok(const IMPCell *c)
{
    return c && c->groupID >= 0 && c->groupID < BM_GRP_MAX;
}

int IMP_System_Bind(IMPCell *src, IMPCell *dst)
{
    if (!cell_ok(src) || !cell_ok(dst)) return -1;
    BM_DBG("Bind %d.%d.%d -> %d.%d.%d", src->deviceID, src->groupID,
        src->outputID, dst->deviceID, dst->groupID, dst->outputID);

    int from = -1;
    if (src->deviceID == DEV_ID_FS) from = src->groupID;
    else if (src->deviceID == DEV_ID_OSD) from = osd_src[src->groupID];
    else return 0; /* nothing else produces pictures here */

    if (from < 0 || from >= BM_FS_MAX) return -1;

    switch (dst->deviceID) {
    case DEV_ID_OSD: osd_src[dst->groupID] = from; break;
    case DEV_ID_ENC: enc_src[dst->groupID] = from; break;
    case DEV_ID_IVS: return 0; /* motion runs on its own (ivs.c) */
    default: return -1;
    }
    return bm_enc_sync();
}

int IMP_System_UnBind(IMPCell *src, IMPCell *dst)
{
    if (!cell_ok(src) || !cell_ok(dst)) return -1;
    if (dst->deviceID == DEV_ID_OSD) osd_src[dst->groupID] = -1;
    else if (dst->deviceID == DEV_ID_ENC) enc_src[dst->groupID] = -1;
    return bm_enc_sync();
}

/* ---- /proc/jz/sensor stand-in ---- */

static void put(const char *dir, const char *key, const char *fmt, ...)
{
    char path[128];
    snprintf(path, sizeof(path), "%s/%s", dir, key);
    FILE *f = fopen(path, "w");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

void bm_publish_sensor(void)
{
    /* prudynt reads the sensor's geometry from /proc/jz/sensor, which only
       Ingenic's kernel modules provide; our prudynt patch falls back to
       this directory. */
    const char *dir = "/run/burbumara/sensor";
    mkdir("/run/burbumara", 0755);
    mkdir(dir, 0755);
    put(dir, "name", "%s", bm_snr.name);
    put(dir, "width", "%d", bm_snr.width);
    put(dir, "height", "%d", bm_snr.height);
    put(dir, "max_fps", "%d", bm_snr.max_fps);
    put(dir, "min_fps", "%d", 1);
    put(dir, "fps", "%d", bm_snr.fps);
}
