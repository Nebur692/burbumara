/* Test bench: a sensor driver object (what libsns_f22.so exports). */
#include "hal/hisi/v4_isp.h"
#include "hal/hisi/v4_snr.h"

void *(*fnIsp_Malloc)(unsigned long);

static int reg(int pipe, v4_isp_alg *ae, v4_isp_alg *awb) { return 0; }
static int bus(int pipe, v4_snr_bus b) { return 0; }
static void nothing(int pipe) {}
static void mirror(int pipe, v4_isp_dir mode) {}
static int wreg(int pipe, int addr, int data) { return 0; }
static int rreg(int pipe, int addr) { return 0; }
static int init(int pipe, v4_snr_init *c) { return 0; }

v4_snr_obj stSnsSoiSensorObj = {
    .pfnRegisterCallback = reg,
    .pfnUnRegisterCallback = reg,
    .pfnSetBusInfo = bus,
    .pfnStandby = nothing,
    .pfnRestart = nothing,
    .pfnMirrorFlip = mirror,
    .pfnWriteReg = wreg,
    .pfnReadReg = rreg,
    .pfnSetInit = init,
};
