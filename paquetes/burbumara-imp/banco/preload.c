/*
 * Test bench: the MIPI receiver device. The sensor set-up opens
 * /dev/hi_mipi (or /dev/mipi) and configures it with ioctls; here it opens
 * /dev/null and every ioctl on it succeeds.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdarg.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int mipi_fd = -1;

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
    return real(fd, req, arg);
}
