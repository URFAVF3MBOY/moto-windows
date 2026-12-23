#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#undef IN
#undef OUT
#endif
#include "srvemu.h"
#include "elfload.h"

#define DRM_IOCTL_PVR_SRVKM_CMD 0xC0206440u
struct pkg { uint32_t bridge, func; uint64_t in, out; uint32_t insz, outsz; };

typedef struct { uint32_t cfg, idx; unsigned char out[44]; char name[64]; } ref_heap;
static struct {
    unsigned char connect[17], maxdevmem[20], heapcount[8];
    ref_heap heaps[32];
    int nheaps;
    unsigned char *infopage; uint32_t infolen;
    unsigned char *cli, *usc; uint32_t clilen, usclen;
    uint32_t syncblocksize, syncvaddr;
    int ok;
} R;

static void load_rgxsh(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "srvemu: no %s (transfer shaders)\n", path); return; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *d = malloc(n);
    if (fread(d, 1, n, f) != (size_t)n) { fclose(f); free(d); return; }
    fclose(f);
    uint32_t usc = ((uint32_t *)d)[2], cli = (uint32_t)n - usc;
    if ((long)usc + cli != n) fprintf(stderr, "srvemu: rgx.sh sizes %x + %x != %lx\n", cli, usc, n);
    R.clilen = (cli + 0xfff) & ~0xfffu; R.usclen = (usc + 0xfff) & ~0xfffu;
    R.cli = calloc(1, R.clilen); R.usc = calloc(1, R.usclen);
    memcpy(R.cli, d, cli);
    memcpy(R.usc, d + cli, usc);
    free(d);
}

static int load_ref(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "srvemu: no reference trace %s\n", path); return 0; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *d = malloc(n);
    if (fread(d, 1, n, f) != (size_t)n) { fclose(f); free(d); return 0; }
    fclose(f);
    uint64_t info_h = 0, info_pmr = 0, cli_h = 0, usc_h = 0, cli_ext = 0, usc_ext = 0, cli_pmr = 0, usc_pmr = 0;
    uint32_t cli_sz = 0, usc_sz = 0;
    uint64_t last_ext = 0;
    static char names[32][64];
    for (long o = 0; o + 24 <= n;) {
        uint32_t *h = (uint32_t *)(d + o);
        unsigned char *a = d + o + 24;
        if (h[0] == 0x31475242) {
            unsigned char *in = a, *out = a + h[3];
            uint32_t b = h[1], fn = h[2];
            if (b == 1 && fn == 0 && h[4] == 17) memcpy(R.connect, out, 17);
            if (b == 6 && fn == 34 && h[4] == 20) memcpy(R.maxdevmem, out, 20);
            if (b == 6 && fn == 30 && h[4] == 8) memcpy(R.heapcount, out, 8);
            if (b == 6 && fn == 32 && h[4] == 44 && R.nheaps < 32) {
                ref_heap *rh = &R.heaps[R.nheaps++];
                rh->cfg = *(uint32_t *)(in + 8); rh->idx = *(uint32_t *)(in + 12);
                memcpy(rh->out, out, 44);
            }
            if (b == 1 && fn == 15) info_h = *(uint64_t *)out;
            if (b == 6 && fn == 6 && info_h && *(uint64_t *)in == info_h && !info_pmr) info_pmr = *(uint64_t *)(out + 16);
            if (b == 2 && fn == 0) { R.syncblocksize = *(uint32_t *)(out + 20); R.syncvaddr = *(uint32_t *)(out + 24); }
            if (b == 138 && fn == 5) { cli_h = *(uint64_t *)out; usc_h = *(uint64_t *)(out + 8); }
            if (b == 6 && fn == 3) {
                uint64_t buf = *(uint64_t *)in, ext = *(uint64_t *)out;
                if (buf == cli_h && cli_h) cli_ext = ext;
                if (buf == usc_h && usc_h) usc_ext = ext;
                last_ext = ext;
            }
            if (b == 6 && fn == 6) {
                uint64_t ext = *(uint64_t *)in, pmr = *(uint64_t *)(out + 16);
                uint32_t sz = (uint32_t)*(uint64_t *)(out + 8);
                if (ext == cli_ext && cli_ext) { cli_pmr = pmr; cli_sz = sz; }
                if (ext == usc_ext && usc_ext) { usc_pmr = pmr; usc_sz = sz; }
            }
            o += 24 + h[3] + h[4];
        } else if (h[0] == 0x31504d4d) {
            uint64_t pmr = h[1];
            unsigned char **dst = NULL;
            uint32_t *dl = NULL;
            if (pmr == info_pmr && !R.infopage) { dst = &R.infopage; dl = &R.infolen; }

            if (dst) { *dst = malloc(h[3]); memcpy(*dst, a, h[3]); *dl = h[3]; }
            o += 24 + h[3];
        } else if (h[0] == 0x314d4e48) {
            if (h[2] < 32 && h[1] == 0) snprintf(names[h[2]], 64, "%s", (char *)a);
            o += 24 + h[3];
        } else break;
    }
    (void)last_ext;
    for (int i = 0; i < R.nheaps; i++)
        if (R.heaps[i].cfg == 0 && R.heaps[i].idx < 32) snprintf(R.heaps[i].name, sizeof(R.heaps[i].name), "%s", names[R.heaps[i].idx]);
    (void)cli_pmr; (void)usc_pmr; (void)cli_sz; (void)usc_sz;
    free(d);
    fprintf(stderr, "srvemu: reference: %d heaps, info page %u, CLI %u, USC %u bytes, sync block %u @%x\n",
            R.nheaps, R.infolen, R.clilen, R.usclen, R.syncblocksize, R.syncvaddr);
    R.ok = R.nheaps > 0 && R.infopage;
    return R.ok;
}

enum { O_FREE, O_PMR, O_RES, O_HEAP, O_CTX, O_SYNC, O_EVENT, O_MISC };
typedef struct {
    int type;
    uint64_t size;
    uint64_t va;
    unsigned char *cpu;
    void *bh;
    uint64_t pmr;
    int ctxtype;
    int refs;
    int dead;
    uint32_t fw, maxpages;
} obj;
#define MAXOBJ 32768
static int g_top = 4096;
static obj g_o[MAXOBJ];
static uint32_t g_next = 0x10;
static unsigned g_mmcalls[64];
static const srvemu_backend *B;

static void report_reservations(const char *why)
{
    struct { uint64_t size; int n, mapped, stale, never; } t[256];
    int nt = 0, total = 0;
    for (int i = 0; i < g_top; i++) {
        if (g_o[i].type != O_RES) continue;
        total++;
        int k = 0;
        while (k < nt && t[k].size != g_o[i].size) k++;
        if (k == nt) { if (nt == 256) continue; memset(&t[nt], 0, sizeof(t[0])); t[nt++].size = g_o[i].size; }
        t[k].n++;
        if (!g_o[i].pmr) t[k].never++;
        else if (g_o[g_o[i].pmr].type == O_PMR) t[k].mapped++;
        else t[k].stale++;
    }
    fprintf(stderr, "srvemu: %s: %d reservations, MM calls reserve %u unreserve %u map %u unmap %u, new PMR %u unref %u\n", why, total,
            g_mmcalls[38], g_mmcalls[39], g_mmcalls[40], g_mmcalls[41], g_mmcalls[8], g_mmcalls[10]);
    for (int line = 0; line < 12; line++) {
        int b = -1;
        for (int k = 0; k < nt; k++) if (t[k].n && (b < 0 || t[k].n > t[b].n)) b = k;
        if (b < 0) break;
        fprintf(stderr, "srvemu:   %d of %llx bytes: %d mapped, %d with a freed PMR, %d not mapped\n", t[b].n,
                (unsigned long long)t[b].size, t[b].mapped, t[b].stale, t[b].never);
        t[b].n = 0;
    }
}

static uint64_t new_obj(int type)
{
    for (;;) {
        for (int tries = 0; tries < g_top; tries++) {
            uint32_t h = g_next++;
            if (g_next >= (uint32_t)g_top) g_next = 0x10;
            if (g_o[h].type == O_FREE) { memset(&g_o[h], 0, sizeof(obj)); g_o[h].type = type; return h; }
        }
        if (g_top >= MAXOBJ) break;
        g_next = g_top; g_top *= 2;
        fprintf(stderr, "srvemu: %d handles now\n", g_top);
        report_reservations("table grown");
    }
    static int told;
    if (!told++) {
        int n[8] = { 0 }, dead = 0;
        for (int i = 0; i < g_top; i++) { n[g_o[i].type & 7]++; dead += g_o[i].type == O_PMR && g_o[i].dead; }
        fprintf(stderr, "srvemu: out of handles: pmr %d (dead, still mapped %d) res %d heap %d ctx %d sync %d event %d misc %d\n",
                n[1], dead, n[2], n[3], n[4], n[5], n[6], n[7]);
        fprintf(stderr, "srvemu: MM calls:");
        for (int i = 0; i < 64; i++) if (g_mmcalls[i]) fprintf(stderr, " %d:%u", i, g_mmcalls[i]);
        fprintf(stderr, "\n");
        report_reservations("full");
    }
    fprintf(stderr, "srvemu: out of handles\n");
    return 0;
}
static obj *get(uint64_t h, int type) { return h > 0 && h < MAXOBJ && g_o[h].type == type ? &g_o[h] : NULL; }

static uint64_t new_pmr(uint64_t size)
{
    uint64_t h = new_obj(O_PMR);
    obj *p = &g_o[h];
    p->size = (size + 0xfff) & ~0xfffull;
    p->cpu = B->alloc(p->size, &p->bh);
    if (!p->cpu) { fprintf(stderr, "srvemu: allocating %llu bytes failed\n", (unsigned long long)size); p->type = O_FREE; return 0; }
    p->refs = 1;
    return h;
}

#define IN(t, off) (*(t *)(in + (off)))
#define OUT(t, off) (*(t *)(out + (off)))
static int g_verbose;
static int g_kicklog;

static unsigned char *cpu_of_va(uint64_t va)
{
    for (int i = 0; i < g_top; i++)
        if (g_o[i].type == O_RES && g_o[i].pmr && va >= g_o[i].va && va < g_o[i].va + g_o[i].size) {
            obj *p = get(g_o[i].pmr, O_PMR);
            return p ? p->cpu + (va - g_o[i].va) : NULL;
        }
    return NULL;
}
static void clean_buffer_at(uint64_t va)
{
    static int n;
    for (int i = 0; i < g_top; i++)
        if (g_o[i].type == O_RES && g_o[i].pmr && va >= g_o[i].va && va < g_o[i].va + g_o[i].size) {
            obj *p = get(g_o[i].pmr, O_PMR);
            int r = p && p->cpu && B->cache_op ? B->cache_op(p->cpu, p->size, 1) : -1;
            if (g_verbose && (n++ < 5 || r)) fprintf(stderr, "srvemu: TDM queue buffer at %llx (%llu bytes) cleaned -> %d\n",
                                                     (unsigned long long)g_o[i].va, p ? (unsigned long long)p->size : 0ull, r);
            return;
        }
}

static void dump_mapped(const char *dir, int kick)
{
    char path[400];
    snprintf(path, sizeof(path), "%s/kick%d_in_buffers.txt", dir, kick);
    FILE *idx = fopen(path, "w");
    for (int i = 0; i < g_top; i++) {
        if (g_o[i].type != O_RES || !g_o[i].pmr) continue;
        obj *p = get(g_o[i].pmr, O_PMR);
        if (!p || !p->cpu) continue;
        uint64_t len = g_o[i].size < p->size ? g_o[i].size : p->size;
        if (idx) fprintf(idx, "va %010llx len %llx\n", (unsigned long long)g_o[i].va, (unsigned long long)len);
        if (len > (8u << 20)) continue;
        snprintf(path, sizeof(path), "%s/kick%d_in_%010llx.bin", dir, kick, (unsigned long long)g_o[i].va);
        FILE *f = fopen(path, "wb");
        if (f) { fwrite(p->cpu, 1, (size_t)len, f); fclose(f); }
    }
    if (idx) fclose(idx);
}
static void apply_updates(uint32_t n, const uint64_t *blk, const uint32_t *off, const uint32_t *val)
{
    for (uint32_t i = 0; i < n && blk && off && val; i++) {
        obj *s = get(blk[i], O_SYNC);
        if (s && g_o[s->pmr].cpu) *(uint32_t *)(g_o[s->pmr].cpu + off[i]) = val[i];
    }
}

enum { FD_FREE, FD_TIMELINE, FD_FENCE };
#define SYNC_FD0 (SRVEMU_FD + 1)
#define MAXSYNCFD 1024
static struct { int type, refs; uint64_t value, ticket; } g_sfd[MAXSYNCFD];
#ifdef _WIN32
static SRWLOCK g_fdlock = SRWLOCK_INIT;
#define FD_LOCK() AcquireSRWLockExclusive(&g_fdlock)
#define FD_UNLOCK() ReleaseSRWLockExclusive(&g_fdlock)
#else
#define FD_LOCK() ((void)0)
#define FD_UNLOCK() ((void)0)
#endif
static uint64_t g_lastxfer;
static int new_fd(int type)
{
    int fd = -1;
    FD_LOCK();
    for (int i = 0; i < MAXSYNCFD && fd < 0; i++)
        if (g_sfd[i].type == FD_FREE) {
            g_sfd[i].type = type; g_sfd[i].refs = 1; g_sfd[i].value = 0; g_sfd[i].ticket = 0;
            fd = SYNC_FD0 + i;
        }
    FD_UNLOCK();
    if (fd < 0) { static int told; if (!told++) fprintf(stderr, "srvemu: out of sync fds\n"); }
    return fd;
}
int srvemu_dup(int fd)
{
    int i = fd - SYNC_FD0;
    if (i >= 0 && i < MAXSYNCFD) { FD_LOCK(); if (g_sfd[i].type != FD_FREE) g_sfd[i].refs++; FD_UNLOCK(); }
    return fd;
}
#define IMPORT_FD0 (SYNC_FD0 + MAXSYNCFD + 8)
#define MAXIMPORT 64
static struct { int used; void *cpu; uint64_t size; void *bh; } g_imp[MAXIMPORT];
int srvemu_import_fd(uint32_t allocation, uint32_t paging_queue, volatile uint64_t *paging_fence, void *cpu, uint64_t size)
{
    if (!B || !B->foreign || !cpu || !size) return -1;
    for (int i = 0; i < MAXIMPORT; i++)
        if (!g_imp[i].used) {
            void *bh = B->foreign(allocation, paging_queue, paging_fence, cpu, size);
            if (!bh) return -1;
            g_imp[i].used = 1; g_imp[i].cpu = cpu; g_imp[i].size = size & ~0xfffull; g_imp[i].bh = bh;
            if (g_verbose) fprintf(stderr, "srvemu: import fd %d: allocation %x, %llu bytes at %p\n", IMPORT_FD0 + i,
                                   allocation, (unsigned long long)size, cpu);
            return IMPORT_FD0 + i;
        }
    return -1;
}

#ifdef _WIN32
#define MAXDEFER 64
#define MAXUPD 8
static struct { int used; uint64_t ticket; uint32_t n; uint64_t blk[MAXUPD]; uint32_t off[MAXUPD], val[MAXUPD]; } g_def[MAXDEFER];
static SRWLOCK g_deflock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_defcv = CONDITION_VARIABLE_INIT;
static CONDITION_VARIABLE g_drained = CONDITION_VARIABLE_INIT;
static int g_ndef;
static DWORD WINAPI defer_thread(void *arg)
{
    (void)arg;
    for (;;) {
        AcquireSRWLockExclusive(&g_deflock);
        while (!g_ndef) SleepConditionVariableSRW(&g_defcv, &g_deflock, INFINITE, 0);
        uint64_t next = 0;
        int wrote = 0;
        for (int i = 0; i < MAXDEFER; i++)
            if (g_def[i].used && B->done(g_def[i].ticket)) {
                wrote = 1;
                apply_updates(g_def[i].n, g_def[i].blk, g_def[i].off, g_def[i].val);
                g_def[i].used = 0;
                g_ndef--;
            } else if (g_def[i].used && (!next || g_def[i].ticket < next)) next = g_def[i].ticket;
        ReleaseSRWLockExclusive(&g_deflock);
        if (wrote) WakeAllConditionVariable(&g_drained);
        if (next) { if (B->wait_done) B->wait_done(next, 100); else Sleep(1); }
    }
    return 0;
}
static void defer_updates(uint64_t ticket, uint32_t n, const uint64_t *blk, const uint32_t *off, const uint32_t *val)
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    BOOL pending;
    if (InitOnceBeginInitialize(&once, 0, &pending, NULL) && pending) {
        HANDLE t = CreateThread(NULL, 0, defer_thread, NULL, 0, NULL);
        if (t) CloseHandle(t);
        InitOnceComplete(&once, 0, NULL);
    }
    if (!n || !blk || !off || !val) return;
    if (n > MAXUPD) { fprintf(stderr, "srvemu: %u sync updates on one transfer, only %u kept\n", n, MAXUPD); n = MAXUPD; }
    for (;;) {
        AcquireSRWLockExclusive(&g_deflock);
        for (int i = 0; i < MAXDEFER; i++)
            if (!g_def[i].used) {
                g_def[i].used = 1; g_def[i].ticket = ticket; g_def[i].n = n;
                memcpy(g_def[i].blk, blk, n * sizeof(*blk)); memcpy(g_def[i].off, off, n * 4); memcpy(g_def[i].val, val, n * 4);
                g_ndef++;
                ReleaseSRWLockExclusive(&g_deflock);
                WakeConditionVariable(&g_defcv);
                return;
            }
        SleepConditionVariableSRW(&g_drained, &g_deflock, 15, 0);
        ReleaseSRWLockExclusive(&g_deflock);
    }
}
static void drain_transfers(void)
{
    ULONGLONG t0 = GetTickCount64();
    AcquireSRWLockShared(&g_deflock);
    while (g_ndef && GetTickCount64() - t0 < 3000)
        SleepConditionVariableSRW(&g_drained, &g_deflock, 15, CONDITION_VARIABLE_LOCKMODE_SHARED);
    int left = g_ndef;
    ReleaseSRWLockShared(&g_deflock);
    if (!left) return;
    fprintf(stderr, "srvemu: transfers still running after 3 s\n");
}
#else
static void defer_updates(uint64_t t, uint32_t n, const uint64_t *b, const uint32_t *o, const uint32_t *v) { (void)t; apply_updates(n, b, o, v); }
static void drain_transfers(void) {}
#endif

static void pmr_free(uint64_t h)
{
    obj *p = get(h, O_PMR);
    if (!p) return;
    if (B->kick_async) drain_transfers();
    for (int i = 0; i < g_top; i++)
        if (g_o[i].type == O_SYNC && g_o[i].pmr == h) g_o[i].pmr = 0;
    if (B->free && p->bh) B->free(p->bh);
    p->type = O_FREE;
}
static int pmr_mapped(uint64_t h)
{
    for (int i = 0; i < g_top; i++) if (g_o[i].type == O_RES && g_o[i].pmr == h) return 1;
    return 0;
}
static void pmr_unref(uint64_t h)
{
    obj *p = get(h, O_PMR);
    if (!p || --p->refs > 0) return;
    if (pmr_mapped(h)) { p->dead = 1; return; }
    pmr_free(h);
}
static void res_unmapped(obj *r)
{
    uint64_t h = r->pmr;
    obj *p = get(h, O_PMR);
    r->pmr = 0;
    if (p && p->dead && !pmr_mapped(h)) pmr_free(h);
}

static void dispatch(uint32_t b, uint32_t fn, unsigned char *in, uint32_t insz, unsigned char *out, uint32_t outsz)
{
    memset(out, 0, outsz);
    if (b == 6 && fn < 64) g_mmcalls[fn]++;
    switch (b * 1000 + fn) {
    case 1000: memcpy(out, R.connect, outsz < 17 ? outsz : 17); return;
    case 1001: case 1003: case 1006: case 1010: case 1016: return;
    case 1002: OUT(uint64_t, 0) = new_obj(O_EVENT); return;
    case 1004: OUT(uint64_t, 0) = new_obj(O_EVENT); return;
    case 1005: case 1013: if (B->wait) B->wait(fn == 13 ? IN(uint64_t, 0) : 0); return;
    case 1015: {
        uint64_t h = new_pmr(R.infolen);
        if (h) {
            memcpy(g_o[h].cpu, R.infopage, R.infolen);
            ((uint32_t *)g_o[h].cpu)[1] = 0;
        }
        OUT(uint64_t, 0) = h;
        return;
    }
    case 6003: {
        obj *p = get(IN(uint64_t, 0), O_PMR);
        if (p) p->refs++;
        OUT(uint64_t, 0) = IN(uint64_t, 0);
        return;
    }
    case 6004: case 6007: case 6008: pmr_unref(IN(uint64_t, 0)); return;
    case 6006: {
        obj *p = get(IN(uint64_t, 0), O_PMR);
        OUT(uint64_t, 0) = 0x1000;
        OUT(uint64_t, 8) = p ? p->size : 0;
        OUT(uint64_t, 16) = IN(uint64_t, 0);
        if (p) p->refs++;
        else OUT(uint32_t, 24) = 3;
        return;
    }
    case 6009: case 6010: {
        uint64_t size = IN(uint64_t, 8);
        OUT(uint64_t, 0) = new_pmr(size);
        if (!OUT(uint64_t, 0)) OUT(uint32_t, 8) = 6;
        return;
    }
    case 11000: case 11003: {
        int i = IN(int32_t, 8) - IMPORT_FD0;
        if (i < 0 || i >= MAXIMPORT || !g_imp[i].used || !g_imp[i].bh) {
            fprintf(stderr, "srvemu: dma-buf import of unknown fd %d\n", IN(int32_t, 8));
            OUT(uint32_t, 24) = 3;
            return;
        }
        uint64_t h = new_obj(O_PMR);
        if (!h) { OUT(uint32_t, 24) = 6; return; }
        obj *p = &g_o[h];
        p->size = g_imp[i].size; p->cpu = g_imp[i].cpu; p->bh = g_imp[i].bh; p->refs = 1;
        g_imp[i].bh = NULL;
        OUT(uint64_t, 0) = 0x1000; OUT(uint64_t, 8) = p->size; OUT(uint64_t, 16) = h;
        return;
    }
    case 6015: OUT(uint64_t, 0) = new_obj(O_MISC); OUT(uint64_t, 8) = new_obj(O_MISC); OUT(uint32_t, 20) = 64; return;
    case 6016: case 6018: return;
    case 6030: memcpy(out, R.heapcount, 8); return;
    case 6032: {
        char *nameout = (char *)IN(uint64_t, 0);
        uint32_t cfg = IN(uint32_t, 8), idx = IN(uint32_t, 12), bufsz = IN(uint32_t, 16);
        for (int i = 0; i < R.nheaps; i++)
            if (R.heaps[i].cfg == cfg && R.heaps[i].idx == idx) {
                memcpy(out, R.heaps[i].out, 44);
                OUT(uint64_t, 24) = (uint64_t)nameout;
                if (nameout && bufsz) snprintf(nameout, bufsz, "%s", R.heaps[i].name);
                if (g_verbose > 1) fprintf(stderr, "srvemu: heap %u.%u \"%s\" base %llx\n", cfg, idx, R.heaps[i].name, (unsigned long long)OUT(uint64_t, 0));
                return;
            }
        OUT(uint32_t, 32) = 3;
        return;
    }
    case 6034: memcpy(out, R.maxdevmem, 20); return;
    case 6037:
        if (B->heap && B->heap(IN(uint64_t, 0), IN(uint64_t, 8))) { OUT(uint32_t, 8) = 6; return; }
        OUT(uint64_t, 0) = new_obj(O_HEAP);
        return;
    case 6043: case 6038: {
#if defined(_WIN32) && defined(_M_ARM64)
        if (fn == 38 && getenv("SRVEMU_STACKS")) {
            static int shown;
            if (shown++ < 6) {
                ULONG_PTR lo, hi; GetCurrentThreadStackLimits(&lo, &hi);
                uintptr_t sp = (uintptr_t)_AddressOfReturnAddress();
                fprintf(stderr, "srvemu: XRESERVE %u stack scan:", shown);
                int k = 0;
                for (uintptr_t *w = (uintptr_t *)sp; (uintptr_t)(w + 1) <= hi && k < 24; w++) {
                    uintptr_t off; const char *m = elf_where(*w, &off);
                    if (m) { fprintf(stderr, " %s+0x%llx", m, (unsigned long long)off); k++; }
                }
                fprintf(stderr, "\n");
            }
        }
#endif
        uint64_t va = IN(uint64_t, 0), len = IN(uint64_t, 8);
        uint64_t h = new_obj(O_RES);
        g_o[h].va = va; g_o[h].size = len;
        static int every = -1;
        if (every < 0) { const char *e = getenv("SRVEMU_RES"); every = e ? atoi(e) : 0; }
        if (every && g_mmcalls[38] % every == 0) report_reservations("now");
        if (B->reserve && B->reserve(va, len)) { g_o[h].type = O_FREE; OUT(uint32_t, 8) = 6; return; }
        OUT(uint64_t, 0) = h;
        return;
    }
    case 6045: {
        obj *p = get(IN(uint64_t, 8), O_PMR), *r = get(IN(uint64_t, 16), O_RES);
        if (!p || !r) { OUT(uint32_t, 0) = 3; return; }
        r->pmr = IN(uint64_t, 8);
        if (B->map && B->map(p->bh, r->va, 0, r->size < p->size ? r->size : p->size)) OUT(uint32_t, 0) = 6;
        return;
    }
    case 6040: {
        obj *p = get(IN(uint64_t, 0), O_PMR), *r = get(IN(uint64_t, 8), O_RES);
        if (p && r && !r->pmr && IN(uint32_t, 24) == 0) r->pmr = IN(uint64_t, 0);
        uint32_t pages = IN(uint32_t, 16), physoff = IN(uint32_t, 20), virtoff = IN(uint32_t, 24);
        if (!p || !r) { OUT(uint32_t, 0) = 3; return; }
        if (B->map && B->map(p->bh, r->va + (uint64_t)virtoff * 4096, (uint64_t)physoff * 4096, (uint64_t)pages * 4096))
            OUT(uint32_t, 0) = 6;
        return;
    }
    case 6044: case 6039: {
        obj *r = get(IN(uint64_t, 0), O_RES);
        if (r) { if (B->unreserve) B->unreserve(r->va, r->size); res_unmapped(r); r->type = O_FREE; }
        return;
    }
    case 6046: case 6041: {
        obj *r = get(IN(uint64_t, 0), O_RES);
        if (r && B->unmap) {
            if (fn == 46) B->unmap(r->va, r->size);
            else B->unmap(r->va + (uint64_t)IN(uint32_t, 12) * 4096, (uint64_t)IN(uint32_t, 8) * 4096);
        }
        if (r && fn == 46) res_unmapped(r);
        return;
    }
    case 2000: {
        uint32_t sz = R.syncblocksize ? R.syncblocksize : 4096;
        uint64_t pmr = new_pmr(sz), h = new_obj(O_SYNC);
        g_o[h].pmr = pmr;
        OUT(uint64_t, 0) = h; OUT(uint64_t, 8) = pmr;
        OUT(uint32_t, 20) = sz;
        OUT(uint32_t, 24) = B->fwaddr ? B->fwaddr(g_o[pmr].bh) : R.syncvaddr;
        return;
    }
    case 2001: { obj *s = get(IN(uint64_t, 0), O_SYNC); if (s) { uint64_t pmr = s->pmr; s->type = O_FREE; pmr_unref(pmr); } return; }
    case 2002: {
        obj *s = get(IN(uint64_t, 0), O_SYNC);
        if (s && g_o[s->pmr].cpu) ((uint32_t *)g_o[s->pmr].cpu)[IN(uint32_t, 8)] = IN(uint32_t, 12);
        return;
    }
    case 2007: case 2008: return;
    case 13000: case 13001: {
        static int logged;
        uint32_t n = fn == 0 ? IN(uint32_t, 44) : 1;
        for (uint32_t i = 0; i < n && i < 4096; i++) {
            uint32_t op = fn == 0 ? ((const uint32_t *)IN(uint64_t, 0))[i] : IN(uint32_t, 32);
            uint64_t off = fn == 0 ? ((const uint64_t *)IN(uint64_t, 16))[i] : IN(uint64_t, 8);
            uint64_t size = fn == 0 ? ((const uint64_t *)IN(uint64_t, 24))[i] : IN(uint64_t, 16);
            uint64_t hp = fn == 0 ? ((const uint64_t *)IN(uint64_t, 32))[i] : IN(uint64_t, 24);
            obj *p = get(hp, O_PMR);
            int r = -1;
            if (p && p->cpu && off < p->size) {
                if (size > p->size - off) size = p->size - off;
                r = B->cache_op ? B->cache_op(p->cpu + off, size, op & 3) : 0;
            }
            if (g_verbose && (logged < 60 || r != 0)) {
                logged++;
                fprintf(stderr, "srvemu: cache op %u on PMR %llu (%llu bytes) +%llx size %llx -> %d\n", op,
                        (unsigned long long)hp, p ? (unsigned long long)p->size : 0ull, (unsigned long long)off,
                        (unsigned long long)size, r);
            }
        }
        return;
    }
    case 13002: case 13003: return;
    case 19000: case 19001: case 19002: case 19003: case 19004: return;
    case 129000: {
        uint64_t h = new_obj(O_CTX);
        g_o[h].ctxtype = SRVEMU_CTX_COMPUTE;
        if (B->ctx_create) g_o[h].bh = B->ctx_create(SRVEMU_CTX_COMPUTE, (const void *)IN(uint64_t, 24), IN(uint32_t, 52));
        if (B->ctx_create && !g_o[h].bh) { g_o[h].type = O_FREE; OUT(uint32_t, 8) = 6; return; }
        OUT(uint64_t, 0) = h;
        return;
    }
    case 129001: { obj *c = get(IN(uint64_t, 0), O_CTX); if (c) { if (B->ctx_destroy) B->ctx_destroy(c->bh); c->type = O_FREE; } return; }
    case 129005: {
        obj *c = get(IN(uint64_t, 8), O_CTX);
        const uint32_t *updoff = (const uint32_t *)IN(uint64_t, 16), *updval = (const uint32_t *)IN(uint64_t, 24);
        const unsigned char *cmd = (const unsigned char *)IN(uint64_t, 40);
        const uint64_t *updblk = (const uint64_t *)IN(uint64_t, 56);
        uint32_t updcount = IN(uint32_t, 84), cmdsize = IN(uint32_t, 88);
        if (B->kick_async) drain_transfers();
        int r = c && B->kick ? B->kick(c->bh, SRVEMU_CTX_COMPUTE, cmd, cmdsize) : 0;
        if (g_verbose && g_kicklog++ < 300) fprintf(stderr, "srvemu: CDM kick, %u command bytes, %u updates -> %d\n", cmdsize, updcount, r);
        for (uint32_t i = 0; i < updcount; i++) {
            obj *s = get(updblk[i], O_SYNC);
            if (s && g_o[s->pmr].cpu) *(uint32_t *)(g_o[s->pmr].cpu + updoff[i]) = updval[i];
        }
        OUT(int32_t, 4) = -1;
        if (r) OUT(uint32_t, 0) = 6;
        return;
    }
    case 130008: {
        uint64_t h = new_obj(O_CTX);
        g_o[h].ctxtype = SRVEMU_CTX_RENDER;
        if (B->ctx_create) g_o[h].bh = B->ctx_create(SRVEMU_CTX_RENDER, (const void *)IN(uint64_t, 24), IN(uint32_t, 56));
        if (B->ctx_create && !g_o[h].bh) { g_o[h].type = O_FREE; OUT(uint32_t, 8) = 6; return; }
        OUT(uint64_t, 0) = h;
        return;
    }
    case 130015: {
        obj *r = get(IN(uint64_t, 0), O_RES);
        uint32_t grow = IN(uint32_t, 28), thr = IN(uint32_t, 32), init = IN(uint32_t, 36), max = IN(uint32_t, 40);
        uint64_t h = new_obj(O_MISC);
        g_o[h].maxpages = max;
        if (B->freelist) {
            unsigned char *cpu = r ? cpu_of_va(r->va) : NULL;
            if (!r || !cpu || B->freelist(r->va, cpu, r->size, max, init, grow, thr, &g_o[h].fw)) {
                fprintf(stderr, "srvemu: free list failed\n");
                g_o[h].type = O_FREE; OUT(uint32_t, 8) = 6; return;
            }
        }
        if (g_verbose) fprintf(stderr, "srvemu: free list %u/%u pages%s -> fw %08x\n", init, max, IN(uint64_t, 16) ? "" : " (global)", g_o[h].fw);
        OUT(uint64_t, 0) = h;
        return;
    }
    case 130016: {
        srvemu_hwrt hw = { 0 };
        obj *ml = get(IN(uint64_t, 24), O_RES), *sec = get(IN(uint64_t, 32), O_RES), *st = get(IN(uint64_t, 40), O_RES);
        const uint64_t *fls = (const uint64_t *)IN(uint64_t, 48);
        hw.tail_ptrs_va = IN(uint64_t, 0); hw.vheap_table_va = IN(uint64_t, 8); hw.ppp_ms_ctl = IN(uint64_t, 16);
        hw.mlists_va = ml ? ml->va : 0; hw.pm_secure_va = sec ? sec->va : 0; hw.pm_states_va = st ? st->va : 0;
        hw.pm_states_cpu = st ? cpu_of_va(st->va) : NULL;
        memcpy(hw.u, in + 56, 56);
        hw.max_rts = *(uint16_t *)(in + 112);
        obj *lo = fls ? get(fls[0], O_MISC) : NULL, *gl = fls ? get(fls[1], O_MISC) : NULL;
        if (lo) { hw.local_fw = lo->fw; hw.local_max = lo->maxpages; }
        if (gl) { hw.global_fw = gl->fw; hw.global_max = gl->maxpages; }
        uint32_t fw[2] = { 0, 0 };
        if (B->hwrt && (!hw.pm_states_cpu || B->hwrt(&hw, fw))) { fprintf(stderr, "srvemu: HWRT data failed\n"); OUT(uint32_t, 16) = 6; return; }
        for (int i = 0; i < 2; i++) { uint64_t h = new_obj(O_MISC); g_o[h].fw = fw[i]; OUT(uint64_t, 8 * i) = h; }
        if (g_verbose) fprintf(stderr, "srvemu: HWRT data -> fw %08x / %08x\n", fw[0], fw[1]);
        return;
    }
    case 130014: case 130002: OUT(uint64_t, 0) = new_obj(O_MISC); return;
    case 130001: case 130007: case 130003: {
        obj *o = get(IN(uint64_t, 0), O_MISC);
        if (!o) return;
        if (fn != 3 && o->fw && B->destroy) {
            if (B->kick_async) drain_transfers();
            B->destroy(fn == 1 ? SRVEMU_DESTROY_HWRT : SRVEMU_DESTROY_FREELIST, o->fw);
        }
        o->type = O_FREE;
        return;
    }
    case 130009: case 138001: {
        obj *c = get(IN(uint64_t, 0), O_CTX);
        if (c) {
            if (B->kick_async) drain_transfers();
            if (B->ctx_destroy && c->bh) B->ctx_destroy(c->bh);
            c->type = O_FREE;
        }
        return;
    }
    case 130012: {
        obj *c = get(IN(uint64_t, 32), O_CTX), *hw = get(IN(uint64_t, 8), O_MISC);
        const unsigned char *d3 = (const unsigned char *)IN(uint64_t, 104), *pr = (const unsigned char *)IN(uint64_t, 112),
                            *ta = (const unsigned char *)IN(uint64_t, 120);
        uint32_t kick3d = IN(uint32_t, 180), kickpr = IN(uint32_t, 184), kickta = IN(uint32_t, 188);
        uint32_t d3s = kick3d ? IN(uint32_t, 208) : 0, prs = kickpr ? IN(uint32_t, 212) : 0, tas = kickta ? IN(uint32_t, 268) : 0;
        static unsigned char job[4096];
        srvemu_render_job *rj = (srvemu_render_job *)job;
        int r = 0;
        if (sizeof(*rj) + tas + d3s + prs > sizeof(job)) { fprintf(stderr, "srvemu: render job too big\n"); OUT(uint32_t, 0) = 6; return; }
        rj->hwrt_fw = hw ? hw->fw : 0; rj->ta_size = tas; rj->d3_size = d3s; rj->pr_size = prs;
        memcpy(job + sizeof(*rj), ta, tas);
        memcpy(job + sizeof(*rj) + tas, d3, d3s);
        memcpy(job + sizeof(*rj) + tas + d3s, pr, prs);
        if (B->kick_async) drain_transfers();
        if (c && B->kick) r = B->kick(c->bh, SRVEMU_CTX_RENDER, job, (uint32_t)sizeof(*rj) + tas + d3s + prs);
        if (g_verbose && g_kicklog++ < 300) fprintf(stderr, "srvemu: TA/3D kick: TA %u, 3D %u, PR %u bytes -> %d\n", tas, d3s, prs, r);
        apply_updates(IN(uint32_t, 228), (const uint64_t *)IN(uint64_t, 160), (const uint32_t *)IN(uint64_t, 80), (const uint32_t *)IN(uint64_t, 88));
        apply_updates(IN(uint32_t, 216), (const uint64_t *)IN(uint64_t, 144), (const uint32_t *)IN(uint64_t, 48), (const uint32_t *)IN(uint64_t, 56));
        OUT(int32_t, 4) = -1; OUT(int32_t, 8) = -1;
        if (r) OUT(uint32_t, 0) = 6;
        return;
    }
    case 6028: return;
    case 6027: {
        static int n;
        if (g_verbose && n++ < 30) fprintf(stderr, "srvemu: SLC flush range %llx size %llx inval %u (ignored)\n",
                                           (unsigned long long)IN(uint64_t, 8), (unsigned long long)IN(uint64_t, 16), IN(uint32_t, 24));
        return;
    }
    case 138000: {
        uint64_t h = new_obj(O_CTX);
        g_o[h].ctxtype = SRVEMU_CTX_TRANSFER;
        const unsigned char *fw = (const unsigned char *)IN(uint64_t, 8);
        uint32_t fwsize = IN(uint32_t, 20);
        if (!fw || fwsize > 256) fwsize = 0;
        {
            static int n;
            if (n++ < 10) {
                fprintf(stderr, "srvemu: TDM context: flags %x, framework command %u bytes (ptr %p), CCB sizes %x, priority %u:",
                        IN(uint32_t, 16), IN(uint32_t, 20), (const void *)fw, IN(uint32_t, 24), IN(uint32_t, 28));
                for (uint32_t i = 0; i < fwsize && i < 64; i += 4) fprintf(stderr, " %08x", *(const uint32_t *)(fw + i));
                fprintf(stderr, "\n");
            }
        }
        if (B->ctx_create) g_o[h].bh = B->ctx_create(SRVEMU_CTX_TRANSFER, fwsize ? fw : NULL, fwsize);
        OUT(uint64_t, 0) = h;
        return;
    }
    case 138006: return;
    case 138003: {
        obj *c = get(IN(uint64_t, 0), O_CTX);
        uint64_t t;
        static long nn;
        clean_buffer_at(0x8000020200ull);
        int r = c && B->kick_async ? B->kick_async(c->bh, SRVEMU_CTX_TRANSFER, "", 0, &t) : 0;
        if (!r) g_lastxfer = t;
        if (++nn <= 50 || (nn % 100) == 0) fprintf(stderr, "srvemu: TDM write offset update %ld -> %d\n", nn, r);
        if (r) OUT(uint32_t, 0) = 6;
        return;
    }
    case 138004: {
        obj *c = get(IN(uint64_t, 8), O_CTX);
        const unsigned char *cmd = (const unsigned char *)IN(uint64_t, 40);
        uint32_t cmdsize = IN(uint32_t, 96);
        clean_buffer_at(0x8000020200ull);
        {
            static int nk;
            FILE *t = fopen("C:\\mwgpu\\cap\\tdm", "rb");
            if (t) { fclose(t); dump_mapped("C:\\mwgpu\\cap", nk); }
            nk++;
        }
        uint32_t nup = IN(uint32_t, 92);
        const uint64_t *ublk = (const uint64_t *)IN(uint64_t, 64);
        const uint32_t *uoff = (const uint32_t *)IN(uint64_t, 24), *uval = (const uint32_t *)IN(uint64_t, 32);
        uint64_t ticket = 0;
        int r;
        OUT(int32_t, 4) = -1;
        static int overlap = -1;
        if (overlap < 0) overlap = getenv("SRVEMU_TDMOVERLAP") != NULL;
        if (cmdsize && B->kick_async && !overlap) {
            drain_transfers();
            if (g_lastxfer && B->wait_done) B->wait_done(g_lastxfer, 2000);
        }
        if (c && B->kick_async) {
            r = B->kick_async(c->bh, SRVEMU_CTX_TRANSFER, cmd, cmdsize, &ticket);
            if (!r) g_lastxfer = ticket;
            if (!r) defer_updates(ticket, nup, ublk, uoff, uval);
            else apply_updates(nup, ublk, uoff, uval);
            if (!r && IN(int32_t, 76) >= 0) {
                int f = new_fd(FD_FENCE);
                if (f >= 0) { g_sfd[f - SYNC_FD0].ticket = ticket; OUT(int32_t, 4) = f; }
            }
        } else {
            r = c && B->kick ? B->kick(c->bh, SRVEMU_CTX_TRANSFER, cmd, cmdsize) : 0;
            apply_updates(nup, ublk, uoff, uval);
        }
        if (g_verbose && g_kicklog++ < 300) fprintf(stderr, "srvemu: TDM kick, %u command bytes -> %d\n", cmdsize, r);
        if (r) OUT(uint32_t, 0) = 6;
        return;
    }
    case 138005: {
        uint64_t a = new_pmr(R.clilen), u = new_pmr(R.usclen);
        if (a) memcpy(g_o[a].cpu, R.cli, R.clilen);
        if (u) memcpy(g_o[u].cpu, R.usc, R.usclen);
        OUT(uint64_t, 0) = a; OUT(uint64_t, 8) = u;
        return;
    }
    }
    fprintf(stderr, "srvemu: bridge %u.%u (in %u, out %u) not emulated, answering OK\n", b, fn, insz, outsz);
}

static int sync_ioctl(int fd, uint32_t req, void *arg)
{
    int i = fd - SYNC_FD0;
    if (i < 0 || i >= MAXSYNCFD || g_sfd[i].type == FD_FREE) return -1;
    switch (req & 0xffff) {
    case 0x5700: {
        unsigned char *a = arg;
        int f = new_fd(FD_FENCE);
        if (f < 0) return -1;
        g_sfd[f - SYNC_FD0].value = ++g_sfd[i].value;
        *(int32_t *)(a + 32) = f;
        *(uint64_t *)(a + 40) = g_sfd[f - SYNC_FD0].value;
        return 0;
    }
    case 0x5701: *(uint64_t *)arg = ++g_sfd[i].value; return 0;
    case 0x5704: case 0x5705: return 0;
    }
    fprintf(stderr, "srvemu: pvr_sync ioctl %08x not emulated\n", req);
    return 0;
}
static uint64_t fd_ticket(int fd)
{
    int i = fd - SYNC_FD0;
    return i >= 0 && i < MAXSYNCFD && g_sfd[i].type == FD_FENCE ? g_sfd[i].ticket : 0;
}
int srvemu_sync_wait(int fd, int timeout)
{
    uint64_t t = fd_ticket(fd);
    if (!t || !B->done) return 0;
    if (B->wait_done) {
        if (timeout >= 0) return B->wait_done(t, (uint32_t)timeout) ? 0 : -1;
        while (!B->wait_done(t, 1000)) ;
        return 0;
    }
    for (int ms = 0; !B->done(t); ms++) {
        if (timeout >= 0 && ms >= timeout) return -1;
        Sleep(1);
    }
    return 0;
}
int srvemu_sync_merge(const char *name, int a, int b)
{
    (void)name;
    uint64_t ta = fd_ticket(a), tb = fd_ticket(b);
    int f = new_fd(FD_FENCE);
    if (f >= 0) g_sfd[f - SYNC_FD0].ticket = ta > tb ? ta : tb;
    return f;
}

static int g_fd;
static void *g_mutex;

int srvemu_open(const char *path, int flags, int mode)
{
    (void)flags; (void)mode;
    if (!R.ok) return -2;
    if (!strcmp(path, "/dev/pvr_sync")) return new_fd(FD_TIMELINE);
    if (!strncmp(path, "/dev/dri/card", 13)) return -1;
    if (strncmp(path, "/dev/dri/renderD", 16)) return -2;
    if (strcmp(path, "/dev/dri/renderD128")) return -1;
    g_fd = SRVEMU_FD;
    return g_fd;
}

#define DRM_IOCTL_VERSION 0xC0406400u
static void copy_str(unsigned char *v, int lenoff, const char *s)
{
    uint64_t cap = *(uint64_t *)(v + lenoff);
    char *dst = *(char **)(v + lenoff + 8);
    size_t n = strlen(s);
    if (dst && cap) memcpy(dst, s, n < cap ? n : cap);
    *(uint64_t *)(v + lenoff) = n;
}

int srvemu_ioctl(int fd, unsigned long req, void *arg)
{
    if (fd == SRVEMU_FD && (uint32_t)req == DRM_IOCTL_VERSION && arg) {
        unsigned char *v = arg;
        ((int32_t *)v)[0] = 1; ((int32_t *)v)[1] = 15; ((int32_t *)v)[2] = 0;
        copy_str(v, 16, "pvr");
        copy_str(v, 32, "20240101");
        copy_str(v, 48, "PowerVR Rogue (srvemu)");
        return 0;
    }
    if (fd >= IMPORT_FD0 && fd < IMPORT_FD0 + MAXIMPORT) {
        static int n;
        if (g_verbose && n++ < 4) fprintf(stderr, "srvemu: ioctl %08lx on import fd %d\n", req, fd);
        return 0;
    }
    if (fd >= SYNC_FD0) return sync_ioctl(fd, (uint32_t)req, arg);
    if (fd != SRVEMU_FD || (uint32_t)req != DRM_IOCTL_PVR_SRVKM_CMD || !arg) return -1;
    struct pkg *p = arg;
    if (B->lock) B->lock();
    if (g_verbose > 1) fprintf(stderr, "srvemu: %u.%u in %u out %u\n", p->bridge, p->func, p->insz, p->outsz);
    dispatch(p->bridge, p->func, (unsigned char *)p->in, p->insz, (unsigned char *)p->out, p->outsz);
    if (B->unlock) B->unlock();
    return 0;
}

void *srvemu_mmap(void *addr, size_t len, int prot, int flags, int fd, int64_t off)
{
    (void)addr; (void)prot; (void)flags;
    if (fd != SRVEMU_FD) return (void *)-1;
    obj *p = get((uint64_t)off >> 12, O_PMR);
    if (g_verbose > 1) fprintf(stderr, "srvemu: mmap PMR %llx len %zx -> %p\n", (unsigned long long)off >> 12, len, p ? (void *)p->cpu : NULL);
    if (!p || len > p->size) { fprintf(stderr, "srvemu: mmap of unknown PMR %llx (len %zx)\n", (unsigned long long)off >> 12, len); return (void *)-1; }
    return p->cpu;
}

int srvemu_munmap(void *p, size_t len)
{
    (void)len;
    for (int i = 0; i < g_top; i++) if (g_o[i].type == O_PMR && g_o[i].cpu == p) return 0;
    return -1;
}

int srvemu_close(int fd)
{
    int i = fd - SYNC_FD0;
    if (i >= 0 && i < MAXSYNCFD) {
        FD_LOCK();
        if (g_sfd[i].type != FD_FREE && --g_sfd[i].refs <= 0) g_sfd[i].type = FD_FREE;
        FD_UNLOCK();
    }
    i = fd - IMPORT_FD0;
    if (i >= 0 && i < MAXIMPORT && g_imp[i].used) {
        if (g_imp[i].bh && B->free) B->free(g_imp[i].bh);
        memset(&g_imp[i], 0, sizeof(g_imp[i]));
    }
    return 0;
}

int srvemu_init(const char *ref, const srvemu_backend *backend)
{
    char sh[512];
    snprintf(sh, sizeof(sh), "%s", ref);
    char *slash = strrchr(sh, '/');
    if (!slash) slash = strrchr(sh, '\\');
    snprintf(slash ? slash + 1 : sh, sizeof(sh) - (slash ? (size_t)(slash + 1 - sh) : 0), "rgx.sh");
    load_rgxsh(sh);
    const char *v = getenv("SRVEMU_VERBOSE");
    g_verbose = v ? atoi(v) : 1;
    B = backend;
    (void)g_mutex;
    return load_ref(ref);
}
