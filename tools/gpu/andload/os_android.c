#include <dlfcn.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <signal.h>
#include <ucontext.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <fcntl.h>
#include <unistd.h>
#include "elfload.h"
#include "srvemu.h"
#include <stdarg.h>
#include <stdint.h>

void *os_reserve(size_t size)
{
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

void os_protect_exec(void *p, size_t size)
{
    uintptr_t a = (uintptr_t)p & ~0xfffull;
    mprotect((void *)a, size + ((uintptr_t)p - a), PROT_READ | PROT_EXEC);
    __builtin___clear_cache((char *)p, (char *)p + size);
}

static void missing(void) { fprintf(stderr, "andload: called a missing import\n"); abort(); }
void *os_missing_stub(const char *name) { (void)name; return (void *)missing; }

static void *apphint_create(void) { return (void *)1; }
static void apphint_free(void *s) { (void)s; }
static int apphint_get(void *s, const char *name, const void *def, void *out)
{
    (void)s; (void)name; (void)def; (void)out; return 0;
}

static void *g_libs[24];
static void open_libs(void)
{
    static const char *names[] = { "libc++.so", "liblog.so", "libm.so", "libdl.so", "libhardware.so", "libsync.so",
        "libnativewindow.so", "libEGL.so", "/vendor/lib64/libPVRMtkutils.so", "/vendor/lib64/libged.so",
        "/vendor/lib64/libgralloc_extra.so", "/vendor/lib64/libgpu_aux.so", "/vendor/lib64/libgpud.so", NULL };
    for (int i = 0; names[i]; i++) {
        g_libs[i] = dlopen(names[i], RTLD_NOW | RTLD_GLOBAL);
        if (!g_libs[i]) fprintf(stderr, "andload: dlopen %s: %s\n", names[i], dlerror());
    }
}

static int emu_open(const char *path, int flags, ...)
{
    va_list ap; va_start(ap, flags); int mode = va_arg(ap, int); va_end(ap);
    int fd = srvemu_open(path, flags, mode);
    if (getenv("SRVEMU_VERBOSE")) fprintf(stderr, "andload: open(%s) -> %d\n", path, fd);
    return fd == -2 ? open(path, flags, mode) : fd;
}
static int emu_open2(const char *path, int flags) { return emu_open(path, flags, 0); }
static int emu_ioctl(int fd, int req, ...)
{
    va_list ap; va_start(ap, req); void *arg = va_arg(ap, void *); va_end(ap);
    if (fd >= SRVEMU_FD && fd < SRVEMU_FD + 1100) return srvemu_ioctl(fd, (unsigned)req, arg);
    unsigned sz = ((unsigned)req >> 16) & 0x3fff;
    unsigned char before[64];
    if (arg && sz) memcpy(before, arg, sz < 64 ? sz : 64);
    int r = ioctl(fd, req, arg);
    if (getenv("SRVEMU_VERBOSE")) {
        char l[64], t[128] = "";
        snprintf(l, sizeof(l), "/proc/self/fd/%d", fd);
        ssize_t n = readlink(l, t, sizeof(t) - 1); if (n > 0) t[n] = 0;
        fprintf(stderr, "andload: ioctl(%d %s, %08x) -> %d  in:", fd, t, (unsigned)req, r);
        for (unsigned i = 0; arg && i < sz && i < 64; i++) fprintf(stderr, "%02x", before[i]);
        fprintf(stderr, "  out:");
        for (unsigned i = 0; arg && i < sz && i < 64; i++) fprintf(stderr, "%02x", ((unsigned char *)arg)[i]);
        fprintf(stderr, "\n");
    }
    return r;
}
static void *emu_mmap(void *a, size_t l, int p, int f, int fd, off_t o)
{
    if (fd == SRVEMU_FD) return srvemu_mmap(a, l, p, f, fd, o);
    return mmap(a, l, p, f, fd, o);
}
static int emu_munmap(void *p, size_t l) { return srvemu_munmap(p, l) == 0 ? 0 : munmap(p, l); }
static int emu_close(int fd) { return fd >= SRVEMU_FD && fd < SRVEMU_FD + 1100 ? srvemu_close(fd) : close(fd); }
static int emu_sync_wait(int fd, int t) { return fd >= SRVEMU_FD ? srvemu_sync_wait(fd, t) : 0; }
static int emu_fcntl(int fd, int cmd, ...)
{
    va_list ap; va_start(ap, cmd); long arg = va_arg(ap, long); va_end(ap);
    return fd >= SRVEMU_FD && fd < SRVEMU_FD + 1100 ? 0 : fcntl(fd, cmd, arg);
}
static int emu_fstat(int fd, struct stat *st)
{
    if (fd != SRVEMU_FD) return fstat(fd, st);
    memset(st, 0, sizeof(*st));
    st->st_mode = S_IFCHR | 0666;
    st->st_rdev = makedev(226, 128);
    return 0;
}
static ssize_t emu_readlink(const char *p, char *buf, size_t n)
{
    if (!strcmp(p, "/proc/self/fd/1000")) { const char *t = "/dev/dri/renderD128"; size_t l = strlen(t); if (l > n) l = n; memcpy(buf, t, l); return (ssize_t)l; }
    return readlink(p, buf, n);
}

void *host_resolve(const char *name)
{
    static int opened, emu;
    if (!opened) {
        opened = 1; open_libs();
        const char *r = getenv("ANDLOAD_EMU");
        if (r && srvemu_init(r, &srvemu_fake)) emu = 1;
    }
    if (getenv("SRVEMU_VERBOSE") && (!strcmp(name, "open") || !strcmp(name, "__open_2") || !strcmp(name, "ioctl"))) fprintf(stderr, "andload: resolve %s (emu %d)\n", name, emu);
    if (emu) {
        if (!strcmp(name, "open")) return (void *)emu_open;
        if (!strcmp(name, "__open_2")) return (void *)emu_open2;
        if (!strcmp(name, "ioctl")) return (void *)emu_ioctl;
        if (!strcmp(name, "mmap") || !strcmp(name, "mmap64")) return (void *)emu_mmap;
        if (!strcmp(name, "munmap")) return (void *)emu_munmap;
        if (!strcmp(name, "close")) return (void *)emu_close;
        if (!strcmp(name, "fstat")) return (void *)emu_fstat;
        if (!strcmp(name, "sync_wait")) return (void *)emu_sync_wait;
        if (!strcmp(name, "fcntl")) return (void *)emu_fcntl;
        if (!strcmp(name, "readlink")) return (void *)emu_readlink;
    }
    if (!strcmp(name, "PVRSRVCreateAppHintState")) return (void *)apphint_create;
    if (!strcmp(name, "PVRSRVFreeAppHintState")) return (void *)apphint_free;
    if (!strcmp(name, "PVRSRVGetAppHint")) return (void *)apphint_get;
    void *p = dlsym(RTLD_DEFAULT, name);
    for (int i = 0; !p && i < 24; i++) if (g_libs[i]) p = dlsym(g_libs[i], name);
    return p;
}
static void where(const char *what, uintptr_t a)
{
    uintptr_t off = 0;
    const char *m = elf_where(a, &off);
    if (m) fprintf(stderr, "  %s %p = %s+0x%lx\n", what, (void *)a, m, (unsigned long)off);
    else { Dl_info di; if (dladdr((void *)a, &di) && di.dli_fname) fprintf(stderr, "  %s %p = %s+0x%lx\n", what, (void *)a, di.dli_fname, (unsigned long)(a - (uintptr_t)di.dli_fbase)); else fprintf(stderr, "  %s %p\n", what, (void *)a); }
}
static void crash(int sig, siginfo_t *si, void *ctx)
{
    ucontext_t *uc = ctx;
    fprintf(stderr, "andload: signal %d, fault address %p\n", sig, si->si_addr);
    where("pc", (uintptr_t)uc->uc_mcontext.pc);
    where("lr", (uintptr_t)uc->uc_mcontext.regs[30]);
    fprintf(stderr, "  x0 %llx x1 %llx x2 %llx x19 %llx\n", (unsigned long long)uc->uc_mcontext.regs[0],
            (unsigned long long)uc->uc_mcontext.regs[1], (unsigned long long)uc->uc_mcontext.regs[2], (unsigned long long)uc->uc_mcontext.regs[19]);
    _exit(3);
}
void os_thread_init(void)
{
    static int done;
    if (done) return;
    done = 1;
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = crash;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
}

int64_t os_tls_alloc(size_t size, size_t align) { (void)size; (void)align; return -1; }
void *os_tlsdesc_resolver(void) { return NULL; }
