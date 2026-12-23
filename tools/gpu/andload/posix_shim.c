#include <io.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <windows.h>
#include <intrin.h>
#include "andl_dev.h"

void os_thread_init(void);
int *shim_errno(void);
#define SET_ERRNO(e) (*shim_errno() = (e))

static void **slot_of(void *o) { return (void **)(((uintptr_t)o + 7) & ~(uintptr_t)7); }
static void *lazy(void **obj, size_t sz, void (*init)(void *))
{
    void **slot = slot_of(obj);
    void *p = *(void *volatile *)slot;
    if ((uintptr_t)p > 0xffff) return p;
    void *n = calloc(1, sz);
    init(n);
    if (InterlockedCompareExchangePointer(slot, n, p) != p) free(n);
    return *slot;
}
static void cs_init(void *p) { InitializeCriticalSection((CRITICAL_SECTION *)p); }
static void cv_init(void *p) { InitializeConditionVariable((CONDITION_VARIABLE *)p); }
static void srw_init(void *p) { InitializeSRWLock((SRWLOCK *)p); }
extern void (*srvemu_trace)(const char *, ...);
static int64_t tl_now(void) { LARGE_INTEGER t; if (!srvemu_trace) return 0; QueryPerformanceCounter(&t); return t.QuadPart; }
static void tl_end(const char *what, int64_t t0, void *ra)
{
    LARGE_INTEGER t, f;
    if (!t0 || !srvemu_trace) return;
    QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f);
    double ms = (t.QuadPart - t0) * 1000.0 / f.QuadPart;
    if (ms > 0.15) srvemu_trace("slept %s %.2f from %llx", what, ms, (unsigned long long)(uintptr_t)ra);
}
#define TL(what, stmt) do { int64_t t0_ = tl_now(); stmt; tl_end(what, t0_, _ReturnAddress()); } while (0)
static CRITICAL_SECTION *mx(void *m) { return lazy((void **)m, sizeof(CRITICAL_SECTION), cs_init); }

static int p_mutex_init(void *m, const void *a) { (void)a; *slot_of(m) = NULL; mx(m); return 0; }
static int p_mutex_destroy(void *m) { CRITICAL_SECTION *c = *slot_of(m); if ((uintptr_t)c > 0xffff) { DeleteCriticalSection(c); free(c); *slot_of(m) = NULL; } return 0; }
static int p_mutex_lock(void *m) { TL("mutex", EnterCriticalSection(mx(m))); return 0; }
static int p_mutex_trylock(void *m) { return TryEnterCriticalSection(mx(m)) ? 0 : 16; }
static int p_mutex_unlock(void *m) { LeaveCriticalSection(mx(m)); return 0; }
static int p_mutexattr_init(void *a) { *(int *)a = 0; return 0; }
static int p_mutexattr_destroy(void *a) { (void)a; return 0; }
static int p_mutexattr_settype(void *a, int t) { *(int *)a = t; return 0; }

static CONDITION_VARIABLE *cv(void *c) { return lazy((void **)c, sizeof(CONDITION_VARIABLE), cv_init); }
static int p_cond_init(void *c, const void *a) { (void)a; *slot_of(c) = NULL; cv(c); return 0; }
static int p_cond_destroy(void *c) { void *p = *slot_of(c); if ((uintptr_t)p > 0xffff) free(p); *slot_of(c) = NULL; return 0; }
static int p_cond_signal(void *c) { WakeConditionVariable(cv(c)); return 0; }
static int p_cond_broadcast(void *c) { WakeAllConditionVariable(cv(c)); return 0; }
static int p_cond_wait(void *c, void *m) { TL("cond", SleepConditionVariableCS(cv(c), mx(m), INFINITE)); return 0; }
typedef struct { int64_t sec, nsec; } ts64;
static int64_t now_ms_realtime(void)
{
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    return (int64_t)((((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 10000ull) - 11644473600000ll;
}
static int p_cond_timedwait(void *c, void *m, const ts64 *abs)
{
    int64_t ms = abs->sec * 1000 + abs->nsec / 1000000 - now_ms_realtime();
    if (ms < 0) ms = 0;
    BOOL ok;
    TL("condt", ok = SleepConditionVariableCS(cv(c), mx(m), (DWORD)ms));
    return ok ? 0 : 110;
}

static SRWLOCK *rw(void *l) { return lazy((void **)l, sizeof(SRWLOCK), srw_init); }
static int p_rw_init(void *l, const void *a) { (void)a; *slot_of(l) = NULL; rw(l); return 0; }
static int p_rw_destroy(void *l) { void *p = *slot_of(l); if ((uintptr_t)p > 0xffff) free(p); *slot_of(l) = NULL; return 0; }
static int p_rw_rdlock(void *l) { AcquireSRWLockShared(rw(l)); ((int *)l)[6] = 0; return 0; }
static int p_rw_wrlock(void *l) { AcquireSRWLockExclusive(rw(l)); ((int *)l)[6] = 1; return 0; }
static int p_rw_unlock(void *l) { if (((int *)l)[6]) { ((int *)l)[6] = 0; ReleaseSRWLockExclusive(rw(l)); } else ReleaseSRWLockShared(rw(l)); return 0; }

static int p_key_create(uint32_t *k, void (*dtor)(void *)) { (void)dtor; DWORD i = TlsAlloc(); if (i == TLS_OUT_OF_INDEXES) return 11; *k = i; return 0; }
static int p_key_delete(uint32_t k) { TlsFree(k); return 0; }
static void *p_getspecific(uint32_t k) { return TlsGetValue(k); }
static int p_setspecific(uint32_t k, const void *v) { TlsSetValue(k, (void *)v); return 0; }
static int p_once(int *once, void (*fn)(void))
{
    if (*(volatile int *)once == 2) return 0;
    if (InterlockedCompareExchange((volatile LONG *)once, 1, 0) == 0) { fn(); InterlockedExchange((volatile LONG *)once, 2); }
    else while (*(volatile int *)once != 2) Sleep(0);
    return 0;
}

typedef struct { HANDLE h; DWORD id; void *(*fn)(void *); void *arg; void *ret; } pthr;
static DWORD WINAPI thr_main(void *p)
{
    pthr *t = p;
    os_thread_init();
    t->ret = t->fn(t->arg);
    return 0;
}
static int p_create(pthr **out, const void *attr, void *(*fn)(void *), void *arg)
{
    (void)attr;
    pthr *t = calloc(1, sizeof(*t));
    t->fn = fn; t->arg = arg;
    t->h = CreateThread(NULL, 1 << 20, thr_main, t, 0, &t->id);
    if (!t->h) { free(t); return 11; }
    *out = t;
    return 0;
}
static int p_join(pthr *t, void **ret) { WaitForSingleObject(t->h, INFINITE); if (ret) *ret = t->ret; CloseHandle(t->h); free(t); return 0; }
static int p_detach(pthr *t) { CloseHandle(t->h); return 0; }
static __declspec(thread) pthr t_self;
static pthr *p_self(void) { if (!t_self.id) t_self.id = GetCurrentThreadId(); return &t_self; }
static int p_sigmask(int how, const void *set, void *old) { (void)how; (void)set; (void)old; return 0; }

static int s_clock_gettime(int clk, ts64 *ts)
{
    if (clk == 0) {
        int64_t ms100 = 0;
        FILETIME ft;
        GetSystemTimePreciseAsFileTime(&ft);
        ms100 = (int64_t)(((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime) - 116444736000000000ll;
        ts->sec = ms100 / 10000000; ts->nsec = (ms100 % 10000000) * 100;
        return 0;
    }
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    ts->sec = c.QuadPart / f.QuadPart;
    ts->nsec = (int64_t)((c.QuadPart % f.QuadPart) * 1000000000ll / f.QuadPart);
    return 0;
}
static int s_gettimeofday(int64_t *tv, void *tz) { (void)tz; ts64 t; s_clock_gettime(0, &t); tv[0] = t.sec; tv[1] = t.nsec / 1000; return 0; }
static int64_t s_time(int64_t *t) { ts64 x; s_clock_gettime(0, &x); if (t) *t = x.sec; return x.sec; }
static int s_nanosleep(const ts64 *req, ts64 *rem) { (void)rem; TL("nano", Sleep((DWORD)(req->sec * 1000 + req->nsec / 1000000))); return 0; }
static int s_clock_nanosleep(int clk, int flags, const ts64 *req, ts64 *rem)
{
    if (flags & 1) {
        ts64 now;
        s_clock_gettime(clk, &now);
        int64_t ms = (req->sec - now.sec) * 1000 + (req->nsec - now.nsec) / 1000000;
        if (ms > 0) Sleep((DWORD)ms);
        return 0;
    }
    return s_nanosleep(req, rem);
}

static int s_getpid(void) { return (int)GetCurrentProcessId(); }
static int s_gettid(void) { return (int)GetCurrentThreadId(); }
static int s_getppid(void) { return 1; }
static int s_getuid(void) { return 0; }
static int64_t s_sysconf(int name)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    switch (name) {
    case 0x27: return 4096;
    case 0x60: case 0x61: return si.dwNumberOfProcessors;
    case 0x06: return 100;
    default: return -1;
    }
}
static int s_getpagesize(void) { return 4096; }
static int s_sched_setaffinity(int pid, size_t sz, const void *set) { (void)pid; (void)sz; (void)set; return 0; }
static int64_t s_syscall(int64_t n) { (void)n; SET_ERRNO(38); return -1; }
static int s_sysprop_get(const char *name, char *value) { (void)name; value[0] = 0; return 0; }
static unsigned long s_getauxval(unsigned long t) { (void)t; return 0; }
static int s_register_atfork(void *a, void *b, void *c, void *d) { (void)a; (void)b; (void)c; (void)d; return 0; }
static int s_cxa_thread_atexit_impl(void *f, void *o, void *d) { (void)f; (void)o; (void)d; return 0; }
static void s_abort_message(const char *m) { fprintf(stderr, "andload: abort message: %s\n", m); }
static void s_assert2(const char *file, int line, const char *fn, const char *msg)
{
    fprintf(stderr, "andload: assertion %s failed at %s:%d (%s)\n", msg, file, line, fn);
    abort();
}
static uint32_t s_arc4random(void) { return (uint32_t)rand() << 16 ^ (uint32_t)rand(); }
static void *s_aligned_alloc(size_t al, size_t sz) { (void)al; return malloc(sz); }
static int s_posix_memalign(void **p, size_t al, size_t sz) { (void)al; *p = malloc(sz); return *p ? 0 : 12; }
static void *s_memalign(size_t al, size_t sz) { (void)al; return malloc(sz); }
static char *s_strerror(int e) { static char b[32]; snprintf(b, sizeof(b), "error %d", e); return b; }
static char *g_environ_empty[1];
static char **g_environ = g_environ_empty;
static char *s_setlocale(int c, const char *l) { (void)c; (void)l; return "C"; }
static void *s_newlocale(int m, const char *l, void *b) { (void)m; (void)l; (void)b; return (void *)1; }
static void *s_uselocale(void *l) { (void)l; return (void *)1; }
static void s_freelocale(void *l) { (void)l; }

static void *s_dlopen(const char *n, int f) { (void)f; fprintf(stderr, "andload: dlopen(%s) refused\n", n ? n : "(null)"); return NULL; }
static char *s_dlerror(void) { return "not supported under andload"; }
static void *s_dlsym(void *h, const char *n) { (void)h; (void)n; return NULL; }
static int s_dlclose(void *h) { (void)h; return 0; }

#define MAP_ANON_ 0x20
static void *s_mmap(void *addr, size_t len, int prot, int flags, int fd, int64_t off)
{
    if (flags & MAP_ANON_) {
        void *p = VirtualAlloc(NULL, len, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        return p ? p : (void *)-1;
    }
    if (andl_dev.mmap) {
        void *p = andl_dev.mmap(addr, len, prot, flags, fd, off);
        if (p != (void *)-1) return p;
    }
    SET_ERRNO(19);
    return (void *)-1;
}
static int s_munmap(void *p, size_t len)
{
    if (andl_dev.munmap && andl_dev.munmap(p, len) == 0) return 0;
    VirtualFree(p, 0, MEM_RELEASE);
    return 0;
}

int shim_open_impl(const char *path, int flags, int mode)
{
    if (andl_dev.open) {
        int fd = andl_dev.open(path, flags, mode);
        if (fd >= 0 || fd != -2) return fd;
    }
    if (!strncmp(path, "/dev/", 5) || !strncmp(path, "/proc/", 6) || !strncmp(path, "/sys/", 5)) {
        fprintf(stderr, "andload: open(%s, 0x%x) -> ENOENT\n", path, flags);
        SET_ERRNO(2);
        return -1;
    }
    int wflags = _O_BINARY;
    if ((flags & 3) == 1) wflags |= _O_WRONLY; else if ((flags & 3) == 2) wflags |= _O_RDWR; else wflags |= _O_RDONLY;
    if (flags & 0100) wflags |= _O_CREAT;
    if (flags & 01000) wflags |= _O_TRUNC;
    if (flags & 02000) wflags |= _O_APPEND;
    int fd = _open(path, wflags, _S_IREAD | _S_IWRITE);
    if (fd < 0) SET_ERRNO(2);
    return fd;
}
int shim_ioctl_impl(int fd, unsigned long req, void *arg)
{
    if (andl_dev.ioctl && fd >= ANDL_DEV_FD0) return andl_dev.ioctl(fd, req, arg);
    SET_ERRNO(25);
    return -1;
}
static int s_close(int fd) { if (fd >= ANDL_DEV_FD0) return andl_dev.close ? andl_dev.close(fd) : 0; return _close(fd); }
static int64_t s_read(int fd, void *b, size_t n) { if (fd >= ANDL_DEV_FD0) { SET_ERRNO(22); return -1; } return _read(fd, b, (unsigned)n); }
static int64_t s_write(int fd, const void *b, size_t n)
{
    if (fd == 1 || fd == 2) { fwrite(b, 1, n, stderr); return (int64_t)n; }
    if (fd >= ANDL_DEV_FD0) { SET_ERRNO(22); return -1; }
    return _write(fd, b, (unsigned)n);
}
static int64_t s_read_chk(int fd, void *b, size_t n, size_t bn) { (void)bn; return s_read(fd, b, n); }
static int64_t s_write_chk(int fd, const void *b, size_t n, size_t bn) { (void)bn; return s_write(fd, b, n); }
static int64_t s_pread(int fd, void *b, size_t n, int64_t off) { _lseeki64(fd, off, 0); return s_read(fd, b, n); }
static int64_t s_lseek(int fd, int64_t off, int wh) { return _lseeki64(fd, off, wh); }
static int s_dup(int fd) { return fd < ANDL_DEV_FD0 ? _dup(fd) : andl_dev.dup ? andl_dev.dup(fd) : fd; }
static int s_isatty(int fd) { return _isatty(fd); }
static int s_access(const char *p, int m) { (void)m; if (!strncmp(p, "/dev/", 5) || !strncmp(p, "/sys/", 5) || !strncmp(p, "/proc/", 6)) { fprintf(stderr, "andload: access(%s) -> ENOENT\n", p); SET_ERRNO(2); return -1; } return _access(p, 0); }
static int s_mkdir(const char *p, int m) { (void)m; return CreateDirectoryA(p, NULL) ? 0 : -1; }
static int s_unlink(const char *p) { return _unlink(p); }
static int fill_stat(struct _stat64 *w, unsigned char *st) { memset(st, 0, 128); *(uint32_t *)(st + 16) = w->st_mode; *(int64_t *)(st + 48) = w->st_size; return 0; }
static int s_stat(const char *p, void *st) { struct _stat64 w; if (_stat64(p, &w)) { SET_ERRNO(2); return -1; } return fill_stat(&w, st); }
static int s_fstat(int fd, void *st)
{
    struct _stat64 w;
    if (fd >= ANDL_DEV_FD0 || _fstat64(fd, &w)) {
        memset(st, 0, 128);
        *(uint32_t *)((char *)st + 16) = 0020666;
        *(uint64_t *)((char *)st + 32) = (226ull << 8) | 128;
        return 0;
    }
    return fill_stat(&w, st);
}
static int64_t s_readlink(const char *p, char *b, size_t n)
{
    if (!strncmp(p, "/proc/self/fd/", 14) && atoi(p + 14) >= ANDL_DEV_FD0) {
        const char *t = "/dev/dri/renderD128";
        size_t l = strlen(t) < n ? strlen(t) : n;
        memcpy(b, t, l);
        return (int64_t)l;
    }
    SET_ERRNO(22);
    return -1;
}
static char *s_realpath(const char *p, char *r) { char *o = r ? r : malloc(MAX_PATH); return _fullpath(o, p, MAX_PATH); }
static int s_uname(char *u) { memset(u, 0, 65 * 6); strcpy(u, "Linux"); strcpy(u + 65, "andload"); strcpy(u + 130, "5.10"); strcpy(u + 260, "aarch64"); return 0; }

static int s_fail_enosys(void) { SET_ERRNO(38); return -1; }
static int s_zero(void) { return 0; }
static int s_sync_wait(int fd, int timeout)
{
    int r = andl_dev.sync_wait ? andl_dev.sync_wait(fd, timeout) : 0;
    if (r < 0) SET_ERRNO(62);
    return r;
}
static int s_sync_merge(const char *name, int a, int b) { if (andl_dev.sync_merge) return andl_dev.sync_merge(name, a, b); (void)name; (void)b; return a; }

typedef struct { int64_t quot, rem; } div64;
static div64 s_ldiv(int64_t a, int64_t b) { div64 r = { a / b, a % b }; return r; }

static size_t s_wcslen(const uint32_t *s) { size_t n = 0; while (s[n]) n++; return n; }
static const uint32_t *s_wmemchr(const uint32_t *s, uint32_t c, size_t n) { for (size_t i = 0; i < n; i++) if (s[i] == c) return s + i; return NULL; }
static int s_wmemcmp(const uint32_t *a, const uint32_t *b, size_t n) { for (size_t i = 0; i < n; i++) if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1; return 0; }
static int s_mbtowc(uint32_t *w, const char *s, size_t n) { if (!s) return 0; if (!n) return -1; if (w) *w = (unsigned char)*s; return *s ? 1 : 0; }
static size_t s_mb_cur_max(void) { return 1; }
static float s_strtof(const char *s, char **e) { return strtof(s, e); }
static int s_getc(FILE *f) { return getc(f); }
static int s_ungetc(int c, FILE *f) { return ungetc(c, f); }
static void s_noop(void) {}
static int s_gnu_strerror_r(int e, char *b, size_t n) { snprintf(b, n, "error %d", e); return 0; }

static int s_neg1(void) { return -1; }
static unsigned char g_gpud_context[4096];

andl_dev_ops andl_dev;

#define F(n, f) { #n, (void *)(f) }
static const struct { const char *name; void *fn; } g_posix[] = {
    F(pthread_mutex_init, p_mutex_init), F(pthread_mutex_destroy, p_mutex_destroy), F(pthread_mutex_lock, p_mutex_lock),
    F(pthread_mutex_trylock, p_mutex_trylock), F(pthread_mutex_unlock, p_mutex_unlock),
    F(pthread_mutexattr_init, p_mutexattr_init), F(pthread_mutexattr_destroy, p_mutexattr_destroy),
    F(pthread_mutexattr_settype, p_mutexattr_settype),
    F(pthread_cond_init, p_cond_init), F(pthread_cond_destroy, p_cond_destroy), F(pthread_cond_signal, p_cond_signal),
    F(pthread_cond_broadcast, p_cond_broadcast), F(pthread_cond_wait, p_cond_wait), F(pthread_cond_timedwait, p_cond_timedwait),
    F(pthread_rwlock_init, p_rw_init), F(pthread_rwlock_destroy, p_rw_destroy), F(pthread_rwlock_rdlock, p_rw_rdlock),
    F(pthread_rwlock_wrlock, p_rw_wrlock), F(pthread_rwlock_unlock, p_rw_unlock),
    F(pthread_key_create, p_key_create), F(pthread_key_delete, p_key_delete), F(pthread_getspecific, p_getspecific),
    F(pthread_setspecific, p_setspecific), F(pthread_once, p_once), F(pthread_create, p_create), F(pthread_join, p_join),
    F(pthread_detach, p_detach), F(pthread_self, p_self), F(pthread_sigmask, p_sigmask),
    F(clock_gettime, s_clock_gettime), F(gettimeofday, s_gettimeofday), F(time, s_time), F(nanosleep, s_nanosleep),
    F(clock_nanosleep, s_clock_nanosleep),
    F(getpid, s_getpid), F(gettid, s_gettid), F(getppid, s_getppid), F(getuid, s_getuid), F(sysconf, s_sysconf),
    F(getpagesize, s_getpagesize), F(sched_setaffinity, s_sched_setaffinity), F(syscall, s_syscall),
    F(__system_property_get, s_sysprop_get), F(getauxval, s_getauxval), F(__register_atfork, s_register_atfork),
    F(__cxa_thread_atexit_impl, s_cxa_thread_atexit_impl), F(android_set_abort_message, s_abort_message),
    F(__assert2, s_assert2), F(arc4random, s_arc4random), F(aligned_alloc, s_aligned_alloc),
    F(posix_memalign, s_posix_memalign), F(memalign, s_memalign), F(strerror, s_strerror),
    { "environ", &g_environ }, F(setlocale, s_setlocale), F(newlocale, s_newlocale), F(uselocale, s_uselocale),
    F(freelocale, s_freelocale),
    F(dlopen, s_dlopen), F(dlerror, s_dlerror), F(dlsym, s_dlsym), F(dlclose, s_dlclose),
    F(mmap, s_mmap), F(munmap, s_munmap), F(close, s_close), F(read, s_read), F(write, s_write),
    F(__read_chk, s_read_chk), F(__write_chk, s_write_chk), F(pread, s_pread), F(lseek, s_lseek), F(lseek64, s_lseek),
    F(dup, s_dup), F(isatty, s_isatty), F(access, s_access), F(mkdir, s_mkdir), F(unlink, s_unlink), F(stat, s_stat),
    F(lstat, s_stat), F(fstat, s_fstat), F(readlink, s_readlink), F(realpath, s_realpath), F(uname, s_uname),
    F(socket, s_fail_enosys), F(connect, s_fail_enosys), F(bind, s_fail_enosys), F(listen, s_fail_enosys),
    F(accept, s_fail_enosys), F(sendmsg, s_fail_enosys), F(recvmsg, s_fail_enosys), F(setsockopt, s_fail_enosys),
    F(getsockopt, s_fail_enosys), F(sigaction, s_zero), F(sigemptyset, s_zero), F(sigfillset, s_zero),
    F(sync_wait, s_sync_wait), F(sync_merge, s_sync_merge),
    F(ldiv, s_ldiv), F(lldiv, s_ldiv), F(imaxdiv, s_ldiv),
    F(wcslen, s_wcslen), F(wmemchr, s_wmemchr), F(wmemcmp, s_wmemcmp), F(mbtowc, s_mbtowc),
    F(__ctype_get_mb_cur_max, s_mb_cur_max), F(strtof, s_strtof), F(getc, s_getc), F(ungetc, s_ungetc),
    F(openlog, s_noop), F(syslog, s_noop), F(closelog, s_noop), F(__gnu_strerror_r, s_gnu_strerror_r),
    F(AHardwareBuffer_allocate, s_neg1), F(AHardwareBuffer_acquire, s_zero), F(AHardwareBuffer_release, s_zero),
    F(AHardwareBuffer_describe, s_zero), F(AHardwareBuffer_createFromHandle, s_neg1),
    F(AHardwareBuffer_getNativeHandle, s_zero), F(mtk_gralloc_get_module, s_neg1), F(eglGetProcAddress, s_zero),
    F(MTK_IsLowRamDevice, s_zero), F(MTK_Is512RamDevice, s_zero), F(MTK_IsVKAUXEnabled, s_zero),
    F(GpuAuxCreateContext, s_zero), F(GpuAuxDestoryContext, s_zero), F(GpuAuxCheckAuxPath, s_zero),
    F(GpuAuxDoConversionIfNeed, s_zero), F(GpuAuxGetCurrentAuxBuffer, s_zero), F(GpuAuxGetCurrentIdx, s_zero),
    F(GpuAuxPrepareBuffer, s_zero),
    F(gpudInitialize, s_zero), F(gpudIsEnabled, s_zero), F(gpudAuxShowConversionStatus, s_zero),
    F(gpudVkDumpAllocateMemory, s_zero), F(gpudVkHackCreateDevice, s_zero), F(gpudVkHackCreateInstance, s_zero),
    F(gpudVkHackGetPhysicalDeviceProperties, s_zero), F(gpudVkHackGetPhysicalDeviceProperties2, s_zero),
    F(gpudVkHackGetPhysicalDeviceQueueFamilyProperties, s_zero),
    F(gpudVkHackGetPhysicalDeviceQueueFamilyProperties2, s_zero),
    { "g_gpud_context", g_gpud_context },
};

void *posix_resolve(const char *name)
{
    for (size_t i = 0; i < sizeof(g_posix) / sizeof(g_posix[0]); i++)
        if (!strcmp(g_posix[i].name, name)) return g_posix[i].fn;
    return NULL;
}
