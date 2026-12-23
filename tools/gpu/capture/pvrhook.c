/*
 * pvrhook.so: LD_PRELOAD library for Android that records what Imagination's user-mode driver sends to the
 * PowerVR kernel driver (pvrsrvkm, DDK 1.15) through DRM_IOCTL_PVR_SRVKM_CMD, so a real GPU job can be decoded and
 * replayed under Windows.
 *
 * - every bridge call: id, function, sizes -> log.txt
 * - GPU VA -> CPU mapping, built from DevmemIntReserveRange (VA), DevmemIntMapPMR (PMR -> reservation) and mmap on
 *   the render node (offset = PMR handle << 12, services/server/env/linux/pmr_os.c)
 * - RGXCreateComputeContext: the input and its framework / static context state blobs
 * - RGXTDMCreateTransferContext / RGXTDMSubmitTransfer2 (bridge 138): the same for the transfer data master
 * - RGXCreateRenderContext / RGXKickTA3D2 (bridge 130): framework, static state, TA / 3D / PR commands; the
 *   free list, ZS buffer and HWRT data set calls only raw (the phone's module has newer versions of them)
 * - RGXKickCDM2: the input, the firmware command (pui8DMCmd, RGXFWIF_CMD_COMPUTE) and every mapped GPU buffer
 *   (kickN_in_*), and the same buffers again at exit (kickN_end_*, when the program calls pvrhook_dump_end) to see what the GPU wrote
 *
 * PVRHOOK_PATCH="<gpu va hex>=<bytes hex>[,...]": written into the (CPU-mapped) GPU memory right before each compute
 * kick, then cleaned from the CPU caches: runs changed shader code on the real GPU (ISA decoding).
 * PVRHOOK_TRACE=1: all bridge calls with their in/out bytes in bridge.bin. PVRHOOK_NODUMP=1: no buffer dumps per kick. pvrhook_set_patch / pvrhook_peek32: batch mode for vkfill (VKFILL_BATCH),
 * each kick gets its own patch and the previous one is undone first.
 * Output: $PVRHOOK_DIR (default /data/local/tmp/mw/cap). Structures from the DDK 1.15 generated bridge headers
 * (generated/volcanic/<name>_bridge/common_<name>_bridge.h); all __packed.
 * SPDX-License-Identifier: MIT
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/uio.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#define DRM_IOCTL_PVR_SRVKM_CMD 0xC0206440u

struct drm_pvr_srvkm_cmd {
    uint32_t bridge_id, bridge_func_id;
    uint64_t in_data_ptr, out_data_ptr;
    uint32_t in_data_size, out_data_size;
};

#define BRIDGE_MM     6u
#define BRIDGE_RGXCMP 129u
#define MM_DEVMEMINTMAPPMR       19u
#define MM_DEVMEMINTRESERVERANGE 21u
#define MM_DEVMEMINTRESERVERANGE2 43u
#define MM_DEVMEMINTMAPPMR2       45u
#define MM_RESERVEPAGES           38u
#define MM_MAPPAGES               40u
#define MM_HEAPCFGHEAPDETAILS     32u   
#define BRIDGE_TQ2    138u
#define TQ2_CREATETRANSFERCONTEXT 0u
#define TQ2_SUBMITTRANSFER2       4u
#define BRIDGE_TA3D   130u
#define TA3D_CREATERENDERCONTEXT 8u
#define TA3D_KICKTA3D2           12u
#define CMP_CREATECOMPUTECONTEXT 0u
#define CMP_KICKCDM2             5u

#pragma pack(push, 1)
struct in_reserve  { uint64_t addr, len; uint64_t heap; };
struct out_reserve { uint64_t hres; int32_t err; };
struct in_mappmr   { uint64_t heap, hpmr, hres; uint64_t flags; };
struct in_mappmr2  { uint64_t heap, hpmr, hres; };
struct in_mappages { uint64_t hpmr, hres, count; uint32_t page, flags; uint32_t pad; };
struct in_heapdet  { uint64_t name; uint32_t cfg, idx, namesz; };
struct out_heapdet { uint64_t base, len, reserved; uint64_t name; int32_t err; uint32_t log2page, log2align; };
struct in_createcmp {
    uint64_t robustness; uint64_t privdata; uint64_t fwcmd, staticstate;
    uint32_t flags, fwcmdsize, maxdeadline, ccbsize, priority, staticsize;
};
struct in_kickcdm2 {
    uint64_t deadline; uint64_t hctx;
    uint64_t updoff, updval, syncflags, dmcmd, fencename, updblock, syncpmrs;
    int32_t checkfence, updtimeline;
    uint32_t cacheop, updcount, cmdsize, extjob, workgroups, workitems, pdump, syncpmrcount;
};
struct in_tdmcreate { uint64_t privdata, fwcmd; uint32_t flags, fwcmdsize, ccbsize, priority; };
struct in_tdmsubmit2 {
    uint64_t deadline, hctx, syncflags, updoff, updval, fwcmd, fencename, syncpmrs, updblock;
    int32_t checkfence, timeline;
    uint32_t char1, char2, cacheop, updcount, cmdsize, extjob, pdump, syncpmrcount;
};
struct in_createrender {
    uint64_t robustness, privdata, fwcmd, staticstate;
    uint32_t flags, fwcmdsize, max3d, maxta, ccbsize, priority, staticsize;
};
#define KTA_SIZE    272
#define KTA_3DCMD   104
#define KTA_PRCMD   112
#define KTA_TACMD   120
#define KTA_KICK3D  180
#define KTA_KICKPR  184
#define KTA_KICKTA  188
#define KTA_3DSIZE  208
#define KTA_PRSIZE  212
#define KTA_TASIZE  268
#pragma pack(pop)

#define MAXR 4096
static struct { uint64_t hres, va, len; } g_res[MAXR];
static struct { uint64_t hpmr, va, len; } g_map[MAXR];
static struct { uint64_t hpmr; void *cpu; size_t len; } g_mm[MAXR];
static int g_nres, g_nmap, g_nmm, g_kicks, g_ctxs, g_fd = -1;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_dir[256];
static FILE *g_log;

static int (*real_ioctl)(int, int, ...);
static int syscall_munmap(void *a, size_t n) { return (int)syscall(SYS_munmap, a, n); }
static void *(*real_mmap)(void *, size_t, int, int, int, off_t);

static void init(void)
{
    if (g_log) return;
    const char *d = getenv("PVRHOOK_DIR");
    snprintf(g_dir, sizeof(g_dir), "%s", d ? d : "/data/local/tmp/mw/cap");
    mkdir(g_dir, 0777);
    char p[300];
    snprintf(p, sizeof(p), "%s/log.txt", g_dir);
    g_log = fopen(p, "w");
    if (g_log) setvbuf(g_log, NULL, _IOLBF, 0);
}

static void logf_(const char *fmt, ...)
{
    va_list ap;
    init();
    if (!g_log) return;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
}

static void dump(const char *name, const void *p, size_t n)
{
    char path[400];
    snprintf(path, sizeof(path), "%s/%s", g_dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(p, 1, n, f);
    fclose(f);
}

static int is_render_node(int fd)
{
    char l[64], t[128];
    snprintf(l, sizeof(l), "/proc/self/fd/%d", fd);
    ssize_t n = readlink(l, t, sizeof(t) - 1);
    if (n <= 0) return 0;
    t[n] = 0;
    return strstr(t, "/dev/dri/") != NULL;
}

static void dump_buffers(int kick, const char *tag)
{
    char name[96];
    long total = 0;
    snprintf(name, sizeof(name), "kick%d_%s_buffers.txt", kick, tag);
    char path[400];
    snprintf(path, sizeof(path), "%s/%s", g_dir, name);
    FILE *idx = fopen(path, "w");
    for (int i = 0; i < g_nmap; i++) {
        uint64_t va = g_map[i].va;
        void *cpu = NULL;
        size_t len = 0;
        int own = 0;
        for (int j = 0; j < g_nmm; j++)
            if (g_mm[j].hpmr == g_map[i].hpmr) {
                cpu = g_mm[j].cpu;
                len = g_map[i].len && g_map[i].len < g_mm[j].len ? g_map[i].len : g_mm[j].len;
                break;
            }
        if (!cpu && g_fd >= 0 && real_mmap) {
            len = g_map[i].len;
            void *p = real_mmap(NULL, len, PROT_READ, MAP_SHARED, g_fd, (off_t)(g_map[i].hpmr << 12));
            if (p != MAP_FAILED) { cpu = p; own = 1; }
        }
        if (idx) fprintf(idx, "va %010llx len %llx pmr %llx cpu %p%s\n", (unsigned long long)va,
                         (unsigned long long)(cpu ? len : g_map[i].len), (unsigned long long)g_map[i].hpmr, cpu,
                         cpu ? (own ? " own" : "") : " unmappable");
        if (cpu && len <= (8u << 20) && total + (long)len <= (128l << 20)) {
            snprintf(name, sizeof(name), "kick%d_%s_%010llx.bin", kick, tag, (unsigned long long)va);
            dump(name, cpu, len);
            total += len;
        }
        if (own) syscall_munmap(cpu, len);
    }
    if (idx) fclose(idx);
}

void pvrhook_dump_end(void)
{
    pthread_mutex_lock(&g_lock);
    if (g_kicks) dump_buffers(g_kicks - 1, "end");
    pthread_mutex_unlock(&g_lock);
}

static void lograw(const void *p, unsigned n)
{
    const unsigned char *b = p;
    logf_("  in:");
    for (unsigned i = 0; i < n && i < 512; i++) logf_("%s%02x", (i & 7) ? "" : " ", b[i]);
    logf_("\n");
}

static unsigned char *cpu_of(uint64_t va, size_t n)
{
    for (int i = 0; i < g_nmap; i++) {
        if (va < g_map[i].va || va + n > g_map[i].va + g_map[i].len) continue;
        for (int j = 0; j < g_nmm; j++)
            if (g_mm[j].hpmr == g_map[i].hpmr && va - g_map[i].va + n <= g_mm[j].len)
                return (unsigned char *)g_mm[j].cpu + (va - g_map[i].va);
    }
    return NULL;
}

static void clean(void *p, size_t n)
{
    for (uintptr_t a = (uintptr_t)p & ~63ull; a < (uintptr_t)p + n; a += 64)
        __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

static struct { unsigned char *dst; size_t n; unsigned char old[64]; } g_undo[32];
static int g_nundo;
static char g_patch[4096];
static int g_patch_set;

static void apply_patches(void)
{
    const char *e = g_patch_set ? g_patch : getenv("PVRHOOK_PATCH");
    char buf[4096];
    while (g_nundo > 0) {
        g_nundo--;
        memcpy(g_undo[g_nundo].dst, g_undo[g_nundo].old, g_undo[g_nundo].n);
        clean(g_undo[g_nundo].dst, g_undo[g_nundo].n);
    }
    if (!e || !*e) return;
    snprintf(buf, sizeof(buf), "%s", e);
    for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
        char *eq = strchr(tok, '=');
        if (!eq) continue;
        *eq = 0;
        uint64_t va = strtoull(tok, NULL, 16);
        const char *hex = eq + 1;
        size_t n = strlen(hex) / 2;
        unsigned char *dst = cpu_of(va, n);
        if (!dst) { logf_("  patch %010llx: no CPU mapping\n", (unsigned long long)va); continue; }
        if (g_nundo < 32 && n <= 64) {
            g_undo[g_nundo].dst = dst; g_undo[g_nundo].n = n;
            memcpy(g_undo[g_nundo].old, dst, n);
            g_nundo++;
        }
        for (size_t k = 0; k < n; k++) {
            unsigned v;
            sscanf(hex + 2 * k, "%2x", &v);
            dst[k] = (unsigned char)v;
        }
        clean(dst, n);
        logf_("  patched %zu bytes at %010llx\n", n, (unsigned long long)va);
    }
}

void pvrhook_set_patch(const char *p)
{
    pthread_mutex_lock(&g_lock);
    snprintf(g_patch, sizeof(g_patch), "%s", p ? p : "");
    g_patch_set = 1;
    pthread_mutex_unlock(&g_lock);
}

int pvrhook_peek32(uint64_t va, uint32_t *val, int clear)
{
    int ok = -1;
    pthread_mutex_lock(&g_lock);
    unsigned char *p = cpu_of(va, 4);
    if (p) { clean(p, 4); *val = *(volatile uint32_t *)p; if (clear) { *(volatile uint32_t *)p = 0; clean(p, 4); } ok = 0; }
    else if (g_fd >= 0 && real_mmap)
        for (int i = 0; i < g_nmap; i++) {
            if (va < g_map[i].va || va + 4 > g_map[i].va + g_map[i].len) continue;
            size_t len = g_map[i].len;
            int prot = clear ? PROT_READ | PROT_WRITE : PROT_READ;
            void *m = real_mmap(NULL, len, prot, MAP_SHARED, g_fd, (off_t)(g_map[i].hpmr << 12));
            if (m == MAP_FAILED && clear) { prot = PROT_READ; m = real_mmap(NULL, len, prot, MAP_SHARED, g_fd, (off_t)(g_map[i].hpmr << 12)); }
            if (m == MAP_FAILED) break;
            volatile uint32_t *w = (volatile uint32_t *)((char *)m + (va - g_map[i].va));
            *val = *w;
            if (clear && (prot & PROT_WRITE)) *w = 0;
            ok = (prot & PROT_WRITE) || !clear ? 0 : 1;
            syscall_munmap(m, len);
            break;
        }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

static FILE *g_trace;
static void trace_call(const struct drm_pvr_srvkm_cmd *c, int r)
{
    if (!g_trace) {
        const char *e = getenv("PVRHOOK_TRACE");
        if (!e || !*e) return;
        char path[400];
        snprintf(path, sizeof(path), "%s/bridge.bin", g_dir);
        g_trace = fopen(path, "wb");
        if (!g_trace) return;
    }
    uint32_t h[6] = { 0x31475242, c->bridge_id, c->bridge_func_id, c->in_data_size, c->out_data_size, (uint32_t)r };
    fwrite(h, 4, 6, g_trace);
    if (c->in_data_size) fwrite((void *)(uintptr_t)c->in_data_ptr, 1, c->in_data_size, g_trace);
    if (c->out_data_size) fwrite((void *)(uintptr_t)c->out_data_ptr, 1, c->out_data_size, g_trace);
    fflush(g_trace);
}

int ioctl(int fd, int req, ...)
{
    va_list ap;
    va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    if (!real_ioctl) real_ioctl = (int (*)(int, int, ...))dlsym(RTLD_NEXT, "ioctl");
    if ((unsigned)req != DRM_IOCTL_PVR_SRVKM_CMD || !arg) return real_ioctl(fd, req, arg);

    struct drm_pvr_srvkm_cmd c = *(struct drm_pvr_srvkm_cmd *)arg;
    void *in = (void *)(uintptr_t)c.in_data_ptr, *out = (void *)(uintptr_t)c.out_data_ptr;
    pthread_mutex_lock(&g_lock);
    init();
    logf_("bridge %u.%u in %u out %u\n", c.bridge_id, c.bridge_func_id, c.in_data_size, c.out_data_size);
    if (g_fd < 0) g_fd = fd;
    if (!real_mmap) real_mmap = (void *(*)(void *, size_t, int, int, int, off_t))dlsym(RTLD_NEXT, "mmap");
    if (in && c.bridge_id == BRIDGE_MM && (c.bridge_func_id == 9 || c.bridge_func_id == 10 ||
        c.bridge_func_id == 38 || c.bridge_func_id == 40))
        lograw(in, c.in_data_size);
    if (in && c.bridge_id == 19) lograw(in, c.in_data_size);
    if (in && c.bridge_id == BRIDGE_TA3D) lograw(in, c.in_data_size);

    if (c.bridge_id == BRIDGE_RGXCMP && c.bridge_func_id == CMP_CREATECOMPUTECONTEXT && in) {
        struct in_createcmp *k = in;
        char n[64];
        int i = g_ctxs++;
        snprintf(n, sizeof(n), "ctx%d_in.bin", i);
        dump(n, in, c.in_data_size);
        if (k->fwcmd && k->fwcmdsize) { snprintf(n, sizeof(n), "ctx%d_framework.bin", i); dump(n, (void *)(uintptr_t)k->fwcmd, k->fwcmdsize); }
        if (k->staticstate && k->staticsize) { snprintf(n, sizeof(n), "ctx%d_static.bin", i); dump(n, (void *)(uintptr_t)k->staticstate, k->staticsize); }
        logf_("  create compute context %d: flags %x fwcmd %u static %u ccb %x prio %u\n", i, k->flags, k->fwcmdsize,
              k->staticsize, k->ccbsize, k->priority);
    }
    if (c.bridge_id == BRIDGE_TQ2 && c.bridge_func_id == TQ2_CREATETRANSFERCONTEXT && in) {
        struct in_tdmcreate *k = in;
        char n[64];
        int i = g_ctxs++;
        snprintf(n, sizeof(n), "ctx%d_in.bin", i);
        dump(n, in, c.in_data_size);
        if (k->fwcmd && k->fwcmdsize) { snprintf(n, sizeof(n), "ctx%d_framework.bin", i); dump(n, (void *)(uintptr_t)k->fwcmd, k->fwcmdsize); }
        logf_("  create transfer context %d: flags %x fwcmd %u ccb %x prio %u\n", i, k->flags, k->fwcmdsize, k->ccbsize,
              k->priority);
    }
    if (c.bridge_id == BRIDGE_TQ2 && c.bridge_func_id == TQ2_SUBMITTRANSFER2 && in) {
        struct in_tdmsubmit2 *k = in;
        char n[64];
        int i = g_kicks++;
        snprintf(n, sizeof(n), "kick%d_in.bin", i);
        dump(n, in, c.in_data_size);
        if (k->fwcmd && k->cmdsize) { snprintf(n, sizeof(n), "kick%d_dmcmd.bin", i); dump(n, (void *)(uintptr_t)k->fwcmd, k->cmdsize); }
        snprintf(n, sizeof(n), "kick%d_type.txt", i);
        dump(n, "TDM\n", 4);
        logf_("  KICK TDM %d: cmd %u bytes, updates %u, char %x %x, ctx %llx\n", i, k->cmdsize, k->updcount, k->char1,
              k->char2, (unsigned long long)k->hctx);
        if (!getenv("PVRHOOK_NODUMP")) dump_buffers(i, "in");
    }
    if (c.bridge_id == BRIDGE_TA3D && c.bridge_func_id == TA3D_CREATERENDERCONTEXT && in) {
        struct in_createrender *k = in;
        char n[64];
        int i = g_ctxs++;
        snprintf(n, sizeof(n), "ctx%d_in.bin", i);
        dump(n, in, c.in_data_size);
        if (k->fwcmd && k->fwcmdsize) { snprintf(n, sizeof(n), "ctx%d_framework.bin", i); dump(n, (void *)(uintptr_t)k->fwcmd, k->fwcmdsize); }
        if (k->staticstate && k->staticsize) { snprintf(n, sizeof(n), "ctx%d_static.bin", i); dump(n, (void *)(uintptr_t)k->staticstate, k->staticsize); }
        logf_("  create render context %d: flags %x fwcmd %u static %u ccb %x prio %u\n", i, k->flags, k->fwcmdsize,
              k->staticsize, k->ccbsize, k->priority);
    }
    if (c.bridge_id == BRIDGE_TA3D && c.bridge_func_id == TA3D_KICKTA3D2 && in && c.in_data_size >= KTA_SIZE) {
        const unsigned char *k = in;
        uint64_t ta = *(const uint64_t *)(k + KTA_TACMD), d3 = *(const uint64_t *)(k + KTA_3DCMD), pr = *(const uint64_t *)(k + KTA_PRCMD);
        uint32_t tas = *(const uint32_t *)(k + KTA_TASIZE), d3s = *(const uint32_t *)(k + KTA_3DSIZE), prs = *(const uint32_t *)(k + KTA_PRSIZE);
        char n[64];
        int i = g_kicks++;
        snprintf(n, sizeof(n), "kick%d_in.bin", i);
        dump(n, in, c.in_data_size);
        if (ta && tas) { snprintf(n, sizeof(n), "kick%d_tacmd.bin", i); dump(n, (void *)(uintptr_t)ta, tas); }
        if (d3 && d3s) { snprintf(n, sizeof(n), "kick%d_3dcmd.bin", i); dump(n, (void *)(uintptr_t)d3, d3s); }
        if (pr && prs) { snprintf(n, sizeof(n), "kick%d_prcmd.bin", i); dump(n, (void *)(uintptr_t)pr, prs); }
        snprintf(n, sizeof(n), "kick%d_type.txt", i);
        dump(n, "TA3D\n", 5);
        logf_("  KICK TA3D %d: TA %u bytes (kick %u), 3D %u bytes (kick %u), PR %u bytes (kick %u)\n", i, tas,
              *(const uint32_t *)(k + KTA_KICKTA), d3s, *(const uint32_t *)(k + KTA_KICK3D), prs,
              *(const uint32_t *)(k + KTA_KICKPR));
        if (!getenv("PVRHOOK_NODUMP")) dump_buffers(i, "in");
    }
    if (c.bridge_id == BRIDGE_RGXCMP && c.bridge_func_id == CMP_KICKCDM2 && in) {
        struct in_kickcdm2 *k = in;
        char n[64];
        int i = g_kicks++;
        snprintf(n, sizeof(n), "kick%d_in.bin", i);
        dump(n, in, c.in_data_size);
        apply_patches();
        if (k->dmcmd && k->cmdsize) { snprintf(n, sizeof(n), "kick%d_dmcmd.bin", i); dump(n, (void *)(uintptr_t)k->dmcmd, k->cmdsize); }
        logf_("  KICK CDM %d: cmd %u bytes, updates %u, workgroups %u, workitems %u, ctx %llx\n", i, k->cmdsize,
              k->updcount, k->workgroups, k->workitems, (unsigned long long)k->hctx);
        if (!getenv("PVRHOOK_NODUMP")) dump_buffers(i, "in");
    }
    pthread_mutex_unlock(&g_lock);

    int r = real_ioctl(fd, req, arg);

    pthread_mutex_lock(&g_lock);
    if (r == 0 && c.bridge_id == BRIDGE_MM && (c.bridge_func_id == MM_DEVMEMINTRESERVERANGE ||
        c.bridge_func_id == MM_DEVMEMINTRESERVERANGE2 || c.bridge_func_id == MM_RESERVEPAGES) && in && out &&
        g_nres < MAXR) {
        struct in_reserve *ri = in;
        struct out_reserve *ro = out;
        g_res[g_nres].hres = ro->hres; g_res[g_nres].va = ri->addr; g_res[g_nres].len = ri->len; g_nres++;
        logf_("  reserve va %010llx len %llx -> res %llx\n", (unsigned long long)ri->addr, (unsigned long long)ri->len,
              (unsigned long long)ro->hres);
    }
    if (r == 0 && c.bridge_id == BRIDGE_MM && (c.bridge_func_id == MM_DEVMEMINTMAPPMR ||
        c.bridge_func_id == MM_DEVMEMINTMAPPMR2) && in && g_nmap < MAXR) {
        struct in_mappmr2 *m = in;
        for (int i = g_nres - 1; i >= 0; i--) {
            if (g_res[i].hres == m->hres) {
                g_map[g_nmap].hpmr = m->hpmr; g_map[g_nmap].va = g_res[i].va; g_map[g_nmap].len = g_res[i].len; g_nmap++;
                logf_("  map pmr %llx at va %010llx\n", (unsigned long long)m->hpmr, (unsigned long long)g_res[i].va);
                break;
            }
        }
    }
    if (r == 0 && c.bridge_id == BRIDGE_MM && c.bridge_func_id == MM_MAPPAGES && in && g_nmap < MAXR) {
        struct in_mappages *m = in;
        for (int i = g_nres - 1; i >= 0; i--) {
            if (g_res[i].hres == m->hres) {
                g_map[g_nmap].hpmr = m->hpmr; g_map[g_nmap].va = g_res[i].va + ((uint64_t)m->page << 12);
                g_map[g_nmap].len = m->count << 12; g_nmap++;
                logf_("  map pmr %llx pages %llu at va %010llx\n", (unsigned long long)m->hpmr,
                      (unsigned long long)m->count, (unsigned long long)(g_res[i].va + ((uint64_t)m->page << 12)));
                break;
            }
        }
    }
    if (r == 0 && c.bridge_id == BRIDGE_MM && c.bridge_func_id == MM_HEAPCFGHEAPDETAILS && in && out) {
        struct in_heapdet *hi = in;
        struct out_heapdet *ho = out;
        if (g_trace && hi->name) {
            const char *nm = (const char *)(uintptr_t)hi->name;
            uint32_t h[6] = { 0x314d4e48, hi->cfg, hi->idx, (uint32_t)strlen(nm) + 1, 0, 0 };
            fwrite(h, 4, 6, g_trace);
            fwrite(nm, 1, h[3], g_trace);
        }
        logf_("  heap %u.%u \"%s\" base %010llx len %llx reserved %llx page 2^%u\n", hi->cfg, hi->idx,
              hi->name ? (const char *)(uintptr_t)hi->name : "", (unsigned long long)ho->base,
              (unsigned long long)ho->len, (unsigned long long)ho->reserved, ho->log2page);
    }
    trace_call(&c, r);
    pthread_mutex_unlock(&g_lock);
    return r;
}

static sigjmp_buf g_copyjmp;
static void copy_fault(int sig) { (void)sig; siglongjmp(g_copyjmp, 1); }
static int guarded_copy(void *dst, const void *src, size_t n)
{
    struct sigaction sa, obus, osegv;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = copy_fault;
    sigaction(SIGBUS, &sa, &obus);
    sigaction(SIGSEGV, &sa, &osegv);
    int bad = 0;
    if (sigsetjmp(g_copyjmp, 1) == 0) {
        const volatile unsigned char *s = src;
        unsigned char *d = dst;
        for (size_t i = 0; i < n; i++) d[i] = s[i];
    } else bad = 1;
    sigaction(SIGBUS, &obus, NULL);
    sigaction(SIGSEGV, &osegv, NULL);
    return bad;
}

static void note_mmap(void *p, size_t len, int fd, off_t off)
{
    if (p == MAP_FAILED || fd < 0 || !is_render_node(fd)) return;
    pthread_mutex_lock(&g_lock);
    init();
    if (g_nmm < MAXR) {
        g_mm[g_nmm].hpmr = (uint64_t)off >> 12; g_mm[g_nmm].cpu = p; g_mm[g_nmm].len = len; g_nmm++;
    }
    logf_("  mmap pmr %llx len %zx -> %p\n", (unsigned long long)((uint64_t)off >> 12), len, p);
    if (g_trace) {
        uint32_t n = len > 0x100000 ? 0x100000 : (uint32_t)len;
        static unsigned char copy[0x100000];
        for (uint32_t k = 0; k < n; k += 4096) {
            if (guarded_copy(copy + k, (char *)p + k, 4096)) memset(copy + k, 0xee, 4096);
        }
        uint32_t h[6] = { 0x31504d4d, (uint32_t)((uint64_t)off >> 12), (uint32_t)len, n, 0, 0 };
        fwrite(h, 4, 6, g_trace);
        fwrite(copy, 1, n, g_trace);
        fflush(g_trace);
    }
    pthread_mutex_unlock(&g_lock);
}

void *mmap(void *a, size_t len, int prot, int flags, int fd, off_t off)
{
    if (!real_mmap) real_mmap = (void *(*)(void *, size_t, int, int, int, off_t))dlsym(RTLD_NEXT, "mmap");
    void *p = real_mmap(a, len, prot, flags, fd, off);
    note_mmap(p, len, fd, off);
    return p;
}

int munmap(void *a, size_t len)
{
    static int (*real_munmap)(void *, size_t);
    if (!real_munmap) real_munmap = (int (*)(void *, size_t))dlsym(RTLD_NEXT, "munmap");
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_nmm; i++) {
        if (g_mm[i].cpu == a) { g_mm[i] = g_mm[--g_nmm]; break; }
    }
    pthread_mutex_unlock(&g_lock);
    return real_munmap(a, len);
}

void *mmap64(void *a, size_t len, int prot, int flags, int fd, off_t off)
{
    return mmap(a, len, prot, flags, fd, off);
}
