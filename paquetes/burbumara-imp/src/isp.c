/*
 * IMP_ISP_Tuning_*: what has a HiSilicon counterpart is carried out; the
 * rest fails, which prudynt logs and lives with.
 *
 * Wired: mirror / flip (VPSS), day / night colour (VENC grey), brightness,
 * contrast, saturation and hue (ISP CSC), sensor frame rate (read).
 */
#include <string.h>

#include "bm.h"

static unsigned char bright = 128, contrast = 128, sat = 128, hue = 128;
static int hflip, vflip;
static IMPISPRunningMode run_mode = IMPISP_RUNNING_MODE_DAY;

/* Ingenic 0..255 (128 neutral) -> HiSilicon CSC 0..100 (50 neutral) */
static int pct(unsigned char v) { return (v * 100 + 127) / 255; }

static int csc(void)
{
    return bm_hw_isp_csc(pct(bright), pct(contrast), pct(sat), pct(hue));
}

int IMP_ISP_Tuning_SetBrightness(unsigned char v) { bright = v; return csc(); }
int IMP_ISP_Tuning_SetContrast(unsigned char v) { contrast = v; return csc(); }
int IMP_ISP_Tuning_SetSaturation(unsigned char v) { sat = v; return csc(); }
int IMP_ISP_Tuning_SetBcshHue(unsigned char v) { hue = v; return csc(); }

int IMP_ISP_Tuning_GetBrightness(unsigned char *v) { if (!v) return -1; *v = bright; return 0; }
int IMP_ISP_Tuning_GetContrast(unsigned char *v) { if (!v) return -1; *v = contrast; return 0; }
int IMP_ISP_Tuning_GetSaturation(unsigned char *v) { if (!v) return -1; *v = sat; return 0; }
int IMP_ISP_Tuning_GetBcshHue(unsigned char *v) { if (!v) return -1; *v = hue; return 0; }

int IMP_ISP_Tuning_SetISPHflip(IMPISPTuningOpsMode m)
{
    hflip = m == IMPISP_TUNING_OPS_MODE_ENABLE;
    return bm_hw_isp_flip(hflip, vflip);
}

int IMP_ISP_Tuning_SetISPVflip(IMPISPTuningOpsMode m)
{
    vflip = m == IMPISP_TUNING_OPS_MODE_ENABLE;
    return bm_hw_isp_flip(hflip, vflip);
}

int IMP_ISP_Tuning_SetISPRunningMode(IMPISPRunningMode m)
{
    if (m != IMPISP_RUNNING_MODE_DAY && m != IMPISP_RUNNING_MODE_NIGHT) return -1;
    if (bm_hw_isp_daynight(m == IMPISP_RUNNING_MODE_NIGHT)) return -1;
    run_mode = m;
    return 0;
}

int IMP_ISP_Tuning_GetISPRunningMode(IMPISPRunningMode *m)
{
    if (!m) return -1;
    *m = run_mode;
    return 0;
}

int IMP_ISP_Tuning_GetSensorFPS(uint32_t *num, uint32_t *den)
{
    if (!num || !den || !bm_snr.fps) return -1;
    *num = bm_snr.fps;
    *den = 1;
    return 0;
}

/* Up to the rate in the sensor ini; prudynt lowers it to the main stream's. */
int IMP_ISP_Tuning_SetSensorFPS(uint32_t num, uint32_t den)
{
    if (!den || !num) return -1;
    return bm_hw_sensor_fps((num + den / 2) / den);
}

/* ---- not wired yet: fail ---- */

#define NOT_YET(decl) decl { return -1; }

NOT_YET(int IMP_ISP_Tuning_SetSharpness(unsigned char v))
NOT_YET(int IMP_ISP_Tuning_GetSharpness(unsigned char *v))
NOT_YET(int IMP_ISP_Tuning_SetAntiFlickerAttr(IMPISPAntiflickerAttr a))
NOT_YET(int IMP_ISP_Tuning_GetAntiFlickerAttr(IMPISPAntiflickerAttr *a))
NOT_YET(int IMP_ISP_Tuning_GetTotalGain(uint32_t *g))
NOT_YET(int IMP_ISP_Tuning_GetAeLuma(int *l))
NOT_YET(int IMP_ISP_Tuning_GetEVAttr(IMPISPEVAttr *a))
NOT_YET(int IMP_ISP_Tuning_GetAeAttr(IMPISPAEAttr *a))
NOT_YET(int IMP_ISP_Tuning_GetAeComp(int *c))
NOT_YET(int IMP_ISP_Tuning_SetAeComp(int c))
NOT_YET(int IMP_ISP_Tuning_GetAeHist(IMPISPAEHist *h))
NOT_YET(int IMP_ISP_Tuning_SetAeHist(IMPISPAEHist *h))
NOT_YET(int IMP_ISP_Tuning_GetAeHist_Origin(IMPISPAEHistOrigin *h))
NOT_YET(int IMP_ISP_Tuning_GetAeMin(IMPISPAEMin *m))
NOT_YET(int IMP_ISP_Tuning_SetAeMin(IMPISPAEMin *m))
NOT_YET(int IMP_ISP_Tuning_GetAeWeight(IMPISPWeight *w))
NOT_YET(int IMP_ISP_Tuning_SetAeWeight(IMPISPWeight *w))
NOT_YET(int IMP_ISP_Tuning_GetAeZone(IMPISPZone *z))
NOT_YET(int IMP_ISP_Tuning_AE_GetROI(IMPISPWeight *w))
NOT_YET(int IMP_ISP_Tuning_AE_SetROI(IMPISPWeight *w))
NOT_YET(int IMP_ISP_Tuning_GetAE_IT_MAX(unsigned int *i))
NOT_YET(int IMP_ISP_Tuning_SetAe_IT_MAX(unsigned int i))
NOT_YET(int IMP_ISP_Tuning_GetAWBCt(unsigned int *ct))
NOT_YET(int IMP_ISP_Tuning_GetAwbHist(IMPISPAWBHist *h))
NOT_YET(int IMP_ISP_Tuning_GetAwbWeight(IMPISPWeight *w))
NOT_YET(int IMP_ISP_Tuning_SetAwbWeight(IMPISPWeight *w))
NOT_YET(int IMP_ISP_Tuning_GetAwbZone(IMPISPAWBZone *z))
NOT_YET(int IMP_ISP_Tuning_SetWB(IMPISPWB *wb))
NOT_YET(int IMP_ISP_Tuning_GetDPC_Strength(unsigned int *r))
NOT_YET(int IMP_ISP_Tuning_SetDPC_Strength(unsigned int r))
NOT_YET(int IMP_ISP_Tuning_GetDRC_Strength(unsigned int *r))
NOT_YET(int IMP_ISP_Tuning_SetDRC_Strength(unsigned int r))
NOT_YET(int32_t IMP_ISP_Tuning_SetDefog_Strength(uint8_t *r))
NOT_YET(int IMP_ISP_Tuning_GetGamma(IMPISPGamma *g))
NOT_YET(int IMP_ISP_Tuning_SetGamma(IMPISPGamma *g))
NOT_YET(int IMP_ISP_Tuning_GetMaxAgain(uint32_t *g))
NOT_YET(int IMP_ISP_Tuning_SetMaxAgain(uint32_t g))
NOT_YET(int IMP_ISP_Tuning_GetMaxDgain(uint32_t *g))
NOT_YET(int IMP_ISP_Tuning_SetMaxDgain(uint32_t g))
NOT_YET(int IMP_ISP_Tuning_SetAutoZoom(IMPISPAutoZoom *z))
NOT_YET(int IMP_ISP_Tuning_SetBacklightComp(uint32_t s))
NOT_YET(int IMP_ISP_Tuning_SetHiLightDepress(uint32_t s))
NOT_YET(int IMP_ISP_Tuning_SetISPBypass(IMPISPTuningOpsMode m))
NOT_YET(int IMP_ISP_Tuning_SetSinterStrength(uint32_t r))
NOT_YET(int IMP_ISP_Tuning_SetTemperStrength(uint32_t r))
