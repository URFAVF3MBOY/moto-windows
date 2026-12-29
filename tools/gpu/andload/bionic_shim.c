#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

typedef struct aap_va { char *stack; char *gr_top; char *vr_top; int gr_offs; int vr_offs; } aap_va;

static uint64_t va_int(aap_va *ap)
{
    uint64_t v;
    if (ap->gr_offs <= -8) { v = *(uint64_t *)(ap->gr_top + ap->gr_offs); ap->gr_offs += 8; return v; }
    v = *(uint64_t *)ap->stack;
    ap->stack += 8;
    return v;
}

static double va_dbl(aap_va *ap)
{
    double v;
    if (ap->vr_offs <= -16) { v = *(double *)(ap->vr_top + ap->vr_offs); ap->vr_offs += 16; return v; }
    v = *(double *)ap->stack;
    ap->stack += 8;
    return v;
}

static int fmt_va(char *out, size_t cap, const char *fmt, aap_va *ap)
{
    size_t n = 0;
#define PUT(ch) do { if (n + 1 < cap) out[n] = (ch); n++; } while (0)
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') { PUT(*p); continue; }
        char spec[32];
        int sl = 0;
        spec[sl++] = '%';
        p++;
        while (*p && strchr("-+ #0'", *p)) { if (sl < 20) spec[sl++] = *p; p++; }
        if (*p == '*') { sl += snprintf(spec + sl, sizeof(spec) - sl, "%d", (int)va_int(ap)); p++; }
        else while (*p >= '0' && *p <= '9') { if (sl < 24) spec[sl++] = *p; p++; }
        if (*p == '.') {
            spec[sl++] = '.';
            p++;
            if (*p == '*') { sl += snprintf(spec + sl, sizeof(spec) - sl, "%d", (int)va_int(ap)); p++; }
            else while (*p >= '0' && *p <= '9') { if (sl < 28) spec[sl++] = *p; p++; }
        }
        int lng = 0;
        for (;; p++) {
            if (*p == 'l' || *p == 'z' || *p == 'j' || *p == 't' || *p == 'q') lng = 1;
            else if (*p == 'L') lng = 2;
            else if (*p == 'h') lng = lng == -1 ? -2 : -1;
            else break;
        }
        char c = *p, tmp[512];
        if (!c) break;
        int k = 0;
        switch (c) {
        case '%': PUT('%'); continue;
        case 'd': case 'i': {
            int64_t v = (int64_t)va_int(ap);
            if (!lng) v = (int)v; else if (lng == -1) v = (short)v; else if (lng == -2) v = (signed char)v;
            spec[sl++] = 'l'; spec[sl++] = 'l'; spec[sl++] = c; spec[sl] = 0;
            k = snprintf(tmp, sizeof(tmp), spec, (long long)v);
            break;
        }
        case 'u': case 'o': case 'x': case 'X': {
            uint64_t v = va_int(ap);
            if (!lng) v = (unsigned)v; else if (lng == -1) v = (unsigned short)v; else if (lng == -2) v = (unsigned char)v;
            spec[sl++] = 'l'; spec[sl++] = 'l'; spec[sl++] = c; spec[sl] = 0;
            k = snprintf(tmp, sizeof(tmp), spec, (unsigned long long)v);
            break;
        }
        case 'c': spec[sl++] = 'c'; spec[sl] = 0; k = snprintf(tmp, sizeof(tmp), spec, (int)va_int(ap)); break;
        case 'p': k = snprintf(tmp, sizeof(tmp), "0x%llx", (unsigned long long)va_int(ap)); break;
        case 's': {
            const char *s = (const char *)va_int(ap);
            spec[sl++] = 's'; spec[sl] = 0;
            k = snprintf(tmp, sizeof(tmp), spec, s ? s : "(null)");
            if (k >= (int)sizeof(tmp)) {
                for (; *s; s++) PUT(*s);
                continue;
            }
            break;
        }
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
            double v;
            if (lng == 2) {
                long double ld;
                if (ap->vr_offs <= -16) { ld = 0; memcpy(&v, ap->vr_top + ap->vr_offs, 8); ap->vr_offs += 16; (void)ld; v = 0; }
                else { ap->stack = (char *)(((uintptr_t)ap->stack + 15) & ~15ull); ap->stack += 16; v = 0; }
            } else v = va_dbl(ap);
            spec[sl++] = c; spec[sl] = 0;
            k = snprintf(tmp, sizeof(tmp), spec, v);
            break;
        }
        case 'n': { int *ip = (int *)va_int(ap); if (ip) *ip = (int)n; continue; }
        default: PUT('%'); PUT(c); continue;
        }
        for (int i = 0; i < k && i < (int)sizeof(tmp) - 1; i++) PUT(tmp[i]);
    }
    if (cap) out[n < cap ? n : cap - 1] = 0;
    return (int)n;
#undef PUT
}

static FILE *g_stdin, *g_stdout, *g_stderr;
FILE *andl_log_file;

static FILE *outf(FILE *f) { return (f == g_stderr || f == g_stdout) && andl_log_file ? andl_log_file : f; }

int shim_vfprintf(FILE *f, const char *fmt, aap_va *ap)
{
    char buf[4096];
    int n = fmt_va(buf, sizeof(buf), fmt, ap);
    fputs(buf, outf(f));
    return n;
}
int shim_vprintf(const char *fmt, aap_va *ap) { return shim_vfprintf(g_stdout, fmt, ap); }
int shim_vsprintf(char *s, const char *fmt, aap_va *ap) { return fmt_va(s, (size_t)1 << 30, fmt, ap); }
int shim_vsnprintf(char *s, size_t n, const char *fmt, aap_va *ap) { return fmt_va(s, n, fmt, ap); }
static int shim_vsnprintf_chk(char *s, size_t n, int flag, size_t slen, const char *fmt, aap_va *ap)
{ (void)flag; (void)slen; return fmt_va(s, n, fmt, ap); }
static int shim_vsprintf_chk(char *s, int flag, size_t slen, const char *fmt, aap_va *ap)
{ (void)flag; return fmt_va(s, slen, fmt, ap); }
static int shim_vfprintf_va(FILE *f, const char *fmt, aap_va *ap) { return shim_vfprintf(f, fmt, ap); }

int shim_vlog(int prio, const char *tag, const char *fmt, aap_va *ap)
{
    char buf[2048];
    fmt_va(buf, sizeof(buf), fmt, ap);
    fprintf(andl_log_file ? andl_log_file : stderr, "[%d %s] %s\n", prio, tag ? tag : "", buf);
    return 0;
}
int shim_vmtklog(int level, const char *fmt, aap_va *ap)
{
    char buf[2048];
    fmt_va(buf, sizeof(buf), fmt, ap);
    fprintf(andl_log_file ? andl_log_file : stderr, "[mtk %d] %s\n", level, buf);
    return 0;
}

int shim_open_impl(const char *path, int flags, int mode);
int shim_ioctl_impl(int fd, unsigned long req, void *arg);
int shim_vopen(const char *path, int flags, aap_va *ap)
{
    int mode = (flags & 0100) ? (int)va_int(ap) : 0;
    return shim_open_impl(path, flags, mode);
}
int shim_vfcntl(int fd, int cmd, aap_va *ap) { (void)fd; (void)cmd; (void)ap; return 0; }
int shim_vioctl(int fd, unsigned long req, aap_va *ap) { return shim_ioctl_impl(fd, req, (void *)va_int(ap)); }

static __declspec(thread) int t_errno;
int *shim_errno(void) { return &t_errno; }
static void shim_stack_chk_fail(void) { fprintf(stderr, "andload: stack protector tripped in vendor code\n"); abort(); }
static void shim_cxa_finalize(void *d) { (void)d; }
static int shim_cxa_atexit(void (*f)(void *), void *a, void *d) { (void)f; (void)a; (void)d; return 0; }
static char *shim_strcpy_chk(char *d, const char *s, size_t n) { (void)n; return strcpy(d, s); }
static void *shim_memcpy_chk(void *d, const void *s, size_t n, size_t dn) { (void)dn; return memcpy(d, s, n); }
static void *shim_memset_chk(void *d, int c, size_t n, size_t dn) { (void)dn; return memset(d, c, n); }
static size_t shim_strlen_chk(const char *s, size_t n) { (void)n; return strlen(s); }
static char *shim_strncpy_chk(char *d, const char *s, size_t n, size_t dn) { (void)dn; return strncpy(d, s, n); }
static char *shim_strncpy_chk2(char *d, const char *s, size_t n, size_t dn, size_t sn) { (void)dn; (void)sn; return strncpy(d, s, n); }
static char *shim_strrchr_chk(const char *s, int c, size_t n) { (void)n; return strrchr(s, c); }

static int64_t shim_ftell(FILE *f) { return _ftelli64(f); }
static int shim_fseek(FILE *f, int64_t off, int wh) { return _fseeki64(f, off, wh); }
static int64_t shim_strtol(const char *s, char **e, int b) { return _strtoi64(s, e, b); }
static uint64_t shim_strtoul(const char *s, char **e, int b) { return _strtoui64(s, e, b); }
static int64_t shim_atol(const char *s) { return _atoi64(s); }
static int64_t shim_labs(int64_t v) { return v < 0 ? -v : v; }

uint64_t andl_get_fpcr(void);
void andl_set_fpcr(uint64_t);
static int shim_fegetround(void) { return (int)(andl_get_fpcr() & 0xc00000); }
static int shim_fesetround(int r) { andl_set_fpcr((andl_get_fpcr() & ~0xc00000ull) | ((unsigned)r & 0xc00000)); return 0; }
static int shim_feclearexcept(int e) { andl_set_fpcr(andl_get_fpcr()); (void)e; return 0; }
static int shim_fetestexcept(int e) { (void)e; return 0; }

static void shim_apphint_create(unsigned module, const char *app, void **state) { (void)module; (void)app; if (state) *state = (void *)1; }
static void shim_apphint_free(void *s) { (void)s; }
static int shim_apphint_get(void *s, const char *name, int type, const void *def, void *out)
{
    (void)s; (void)name;
    if (!def || !out) return 0;
    if (type == 1) strcpy((char *)out, (const char *)def);
    else if (type == 6) memcpy(out, def, 8);
    else memcpy(out, def, 4);
    return 1;
}

int andl_setjmp(void *buf);
void andl_longjmp(void *buf, int v);
int andl_printf(const char *, ...);
int andl_fprintf(FILE *, const char *, ...);
int andl_sprintf(char *, const char *, ...);
int andl_snprintf(char *, size_t, const char *, ...);
int andl_android_log_print(int, const char *, const char *, ...);
int andl_open(const char *, int, ...);
int andl_open_2(const char *, int, ...);
int andl_fcntl(int, int, ...);
int andl_ioctl(int, unsigned long, ...);
int andl_mtklog(int, const char *, ...);

static void *g_stderr_var, *g_stdout_var, *g_stdin_var;

#define F(n, f) { #n, (void *)(f) }
#if defined(_WIN32) && defined(_M_ARM64)
void srvemu_malloc_seen(size_t n);
#else
#define srvemu_malloc_seen(n) ((void)0)
#endif
static void *s_malloc(size_t n) { srvemu_malloc_seen(n); return malloc(n); }
static void *s_calloc(size_t c, size_t n) { srvemu_malloc_seen(c * n); return calloc(c, n); }
static const struct { const char *name; void *fn; } g_shim[] = {
    { "stderr", &g_stderr_var }, { "stdout", &g_stdout_var }, { "stdin", &g_stdin_var },
    F(fopen, fopen), F(fclose, fclose), F(fread, fread), F(fwrite, fwrite), F(fflush, fflush), F(fgets, fgets),
    F(fputc, fputc), F(fputs, fputs), F(feof, feof), F(ftell, shim_ftell), F(fseek, shim_fseek),
    F(ftello, shim_ftell), F(fseeko, shim_fseek), F(remove, remove),
    F(printf, andl_printf), F(fprintf, andl_fprintf), F(sprintf, andl_sprintf), F(snprintf, andl_snprintf),
    F(vprintf, shim_vprintf), F(vfprintf, shim_vfprintf_va), F(vsprintf, shim_vsprintf), F(vsnprintf, shim_vsnprintf),
    F(__vsnprintf_chk, shim_vsnprintf_chk), F(__vsprintf_chk, shim_vsprintf_chk),
    F(__android_log_print, andl_android_log_print), F(MTKLogPrintf, andl_mtklog),
    F(malloc, s_malloc), F(calloc, s_calloc), F(realloc, realloc), F(free, free),
    F(memcpy, memcpy), F(memmove, memmove), F(memset, memset), F(memcmp, memcmp), F(memchr, memchr),
    F(strlen, strlen), F(strnlen, strnlen), F(strcmp, strcmp), F(strncmp, strncmp), F(strcpy, strcpy),
    F(strncpy, strncpy), F(strcat, strcat), F(strchr, strchr), F(strrchr, strrchr), F(strstr, strstr),
    F(strcspn, strcspn), F(strdup, _strdup), F(strcasecmp, _stricmp), F(strtok_r, strtok_s),
    F(__strcpy_chk, shim_strcpy_chk), F(__memcpy_chk, shim_memcpy_chk), F(__memset_chk, shim_memset_chk),
    F(__strlen_chk, shim_strlen_chk), F(__strncpy_chk, shim_strncpy_chk), F(__strncpy_chk2, shim_strncpy_chk2),
    F(__strrchr_chk, shim_strrchr_chk),
    F(qsort, qsort), F(atoi, atoi), F(atof, atof), F(atol, shim_atol), F(strtol, shim_strtol),
    F(strtoul, shim_strtoul), F(strtoll, _strtoi64), F(strtoull, _strtoui64), F(strtod, strtod), F(labs, shim_labs),
    F(tolower, tolower), F(toupper, toupper), F(isalnum, isalnum), F(isalpha, isalpha), F(isspace, isspace),
    F(isupper, isupper), F(islower, islower), F(getenv, getenv),
    F(pow, pow), F(exp2, exp2), F(log, log), F(log2, log2), F(log10, log10), F(exp, exp), F(sin, sin), F(cos, cos),
    F(tan, tan), F(asin, asin), F(acos, acos), F(atan, atan), F(atan2, atan2), F(sinh, sinh), F(cosh, cosh),
    F(tanh, tanh), F(fmod, fmod), F(log2f, log2f),
    F(fegetround, shim_fegetround), F(fesetround, shim_fesetround), F(feclearexcept, shim_feclearexcept),
    F(fetestexcept, shim_fetestexcept),
    F(abort, abort), F(exit, exit), F(_exit, _exit), F(setjmp, andl_setjmp), F(longjmp, andl_longjmp),
    F(__errno, shim_errno), F(__stack_chk_fail, shim_stack_chk_fail), F(__cxa_finalize, shim_cxa_finalize),
    F(__cxa_atexit, shim_cxa_atexit),
    F(open, andl_open), F(__open_2, andl_open_2), F(fcntl, andl_fcntl), F(ioctl, andl_ioctl),
    F(PVRSRVCreateAppHintState, shim_apphint_create), F(PVRSRVFreeAppHintState, shim_apphint_free),
    F(PVRSRVGetAppHint, shim_apphint_get),
};

void *posix_resolve(const char *name);
void *bionic_resolve(const char *name)
{
    if (!g_stderr_var) {
        g_stdin = stdin; g_stdout = stdout; g_stderr = stderr;
        g_stdin_var = g_stdin; g_stdout_var = g_stdout; g_stderr_var = g_stderr;
    }
    for (size_t i = 0; i < sizeof(g_shim) / sizeof(g_shim[0]); i++)
        if (!strcmp(g_shim[i].name, name)) return g_shim[i].fn;
    return posix_resolve(name);
}
