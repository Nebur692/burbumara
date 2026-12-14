/*
 * Test bench: the devices the HiSilicon set-up opens. The MIPI receiver
 * (/dev/hi_mipi or /dev/mipi) is configured with ioctls; here it opens
 * /dev/null and every ioctl on it succeeds. The inner audio codec
 * (/dev/acodec) the same, and each request is written to
 * $BANCO_OUT/acodec.log as "ACODEC <nr> <value>" for banco.sh to check.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int mipi_fd = -1, acodec_fd = -1;

int open(const char *path, int flags, ...)
{
    static int (*real)(const char *, int, ...);
    if (!real) real = dlsym(RTLD_NEXT, "open");
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    if (path && (!strcmp(path, "/dev/hi_mipi") || !strcmp(path, "/dev/mipi"))) {
        int fd = real("/dev/null", O_RDWR);
        mipi_fd = fd;
        return fd;
    }
    if (path && !strcmp(path, "/dev/acodec")) {
        int fd = real("/dev/null", O_RDWR);
        acodec_fd = fd;
        return fd;
    }
    return real(path, flags, mode);
}
int access(const char *path, int mode)
{
    static int (*real)(const char *, int);
    if (!real) real = dlsym(RTLD_NEXT, "access");
    if (path && !strcmp(path, "/dev/hi_mipi")) return 0;
    return real(path, mode);
}

int ioctl(int fd, int req, ...)
{
    static int (*real)(int, int, ...);
    if (!real) real = dlsym(RTLD_NEXT, "ioctl");
    va_list ap;
    va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    if (fd >= 0 && fd == mipi_fd) return 0;
    if (fd >= 0 && fd == acodec_fd) {
        const char *o = getenv("BANCO_OUT");
        char p[256];
        snprintf(p, sizeof p, "%s/acodec.log", o ? o : "/tmp");
        FILE *f = fopen(p, "a");
        if (f) {
            fprintf(f, "ACODEC %d %u\n", req & 0xff, arg ? *(unsigned *)arg : 0u);
            fclose(f);
        }
        return 0;
    }
    return real(fd, req, arg);
}
