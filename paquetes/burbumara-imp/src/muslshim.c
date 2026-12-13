/*
 * libmuslshim: what the HiSilicon libraries take from their C library
 * (uClibc) and musl does not give them as they expect.
 *
 * - __ctype_b, __fgetc_unlocked, _stdlib_mb_cur_max: libsecurec.so needs
 *   them, and libmpi.so needs libsecurec.so: without them the MPI does not
 *   load at all. They are real, not stubs: its sscanf_s family uses them.
 * - mmap: uClibc's off_t is 32 bits and musl's is 64, so libmpi.so and
 *   libisp.so pass the offset where musl does not look for it and every map
 *   fails with EINVAL. This mmap reads the offset the way the caller passed
 *   it: 32 bits for a library linked against uClibc, 64 for anything else.
 *
 * prudynt links this library, so it comes before libc in the global lookup
 * order and the vendor libraries, loaded later with dlopen, bind to it.
 *
 * BurbuMara (c) Nebur692 - GPL-2.0
 */
#include <errno.h>
#include <link.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* not <sys/mman.h>: it declares mmap with musl's 64-bit off_t */
#include <sys/syscall.h>
#include <unistd.h>

#define MAP_FAILED ((void *)-1)

/* musl's own, not in its headers: a pointer to the glibc-layout ctype
   table (indexed -128..255). glibc numbers the classes with bit 0 in the
   high byte on little endian (space = 0x2000); uClibc's _ISbit is a plain
   1 << bit (space = 0x20, which is what the vendor's strstrip tests). So
   uClibc callers get a byte-swapped copy, or every isspace() is false. */
const unsigned short **__ctype_b_loc(void);

static unsigned short uclibc_ctype[384];
const unsigned short *__ctype_b = uclibc_ctype + 128;

__attribute__((constructor)) static void muslshim_init(void)
{
    const unsigned short *g = *__ctype_b_loc() - 128;
    for (int i = 0; i < 384; i++)
        uclibc_ctype[i] = (unsigned short)(g[i] << 8 | g[i] >> 8);
}

int __fgetc_unlocked(FILE *stream)
{
    return getc_unlocked(stream);
}

size_t _stdlib_mb_cur_max(void)
{
    return MB_CUR_MAX;
}

/* ---- mmap ----
   Only on 32-bit ARM: the stack layout below is its calling convention, and
   the test bench builds this library for the build machine. */
#if defined(__arm__)

struct caller {
    uintptr_t pc;
    int found, uclibc;
};

/* Is the object holding the caller's code linked against uClibc? Its
   DT_NEEDED names say so: libc.so.0 or ld-uClibc.so.0. */
static int needs_uclibc(struct dl_phdr_info *info, const ElfW(Phdr) *dyn)
{
    const ElfW(Dyn) *d = (const ElfW(Dyn) *)(info->dlpi_addr + dyn->p_vaddr);
    const char *strtab = NULL;
    for (const ElfW(Dyn) *e = d; e->d_tag != DT_NULL; e++)
        if (e->d_tag == DT_STRTAB)
            strtab = (const char *)(info->dlpi_addr + e->d_un.d_ptr);
    if (!strtab) return 0;
    for (const ElfW(Dyn) *e = d; e->d_tag != DT_NULL; e++) {
        if (e->d_tag != DT_NEEDED) continue;
        const char *n = strtab + e->d_un.d_val;
        if (!strcmp(n, "libc.so.0") || !strcmp(n, "ld-uClibc.so.0")) return 1;
    }
    return 0;
}

static int find_caller(struct dl_phdr_info *info, size_t size, void *data)
{
    struct caller *c = data;
    const ElfW(Phdr) *dyn = NULL;
    int inside = 0;
    (void)size;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *p = &info->dlpi_phdr[i];
        if (p->p_type == PT_DYNAMIC) dyn = p;
        if (p->p_type == PT_LOAD) {
            uintptr_t lo = info->dlpi_addr + p->p_vaddr;
            if (c->pc >= lo && c->pc < lo + p->p_memsz) inside = 1;
        }
    }
    if (!inside) return 0;
    c->found = 1;
    c->uclibc = dyn && needs_uclibc(info, dyn);
    return 1;
}

/*
 * ARM EABI: the first four arguments go in r0-r3 and the rest on the stack.
 * A uClibc caller leaves fd at [sp] and the 32-bit offset at [sp+4]; a musl
 * caller leaves fd at [sp] and the 64-bit offset, 8-byte aligned, at
 * [sp+8]. Declared with three 32-bit words after fd, this function sees
 * both layouts and only reads (never writes) the one the caller used.
 */
__attribute__((noinline))
void *mmap(void *addr, size_t len, int prot, int flags, int fd,
           uint32_t w1, uint32_t w2, uint32_t w3)
{
    struct caller c = { .pc = (uintptr_t)__builtin_return_address(0) };
    dl_iterate_phdr(find_caller, &c);
    uint64_t off = (c.found && c.uclibc) ? w1 : ((uint64_t)w3 << 32 | w2);
    if (off & 4095) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    long r = syscall(SYS_mmap2, addr, len, prot, flags, fd, (unsigned long)(off >> 12));
    return r == -1 ? MAP_FAILED : (void *)r;
}
#endif /* __arm__ */
