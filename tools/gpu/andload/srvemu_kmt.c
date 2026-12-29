#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "srvemu.h"
#include "..\..\..\drivers\MwGpuKmd\MwUapi.h"

typedef NTSTATUS (APIENTRY *PFN_KMT)(void *);
static HMODULE g_w32u, g_gdi;
static PFN_KMT kmt(const char *name)
{
    char n[96];
    FARPROC f = NULL;
    if (!g_w32u) g_w32u = LoadLibraryW(L"win32u.dll");
    if (!g_gdi) g_gdi = LoadLibraryW(L"gdi32.dll");
    if (g_w32u) { _snprintf_s(n, sizeof(n), _TRUNCATE, "NtGdiDdDDI%s", name); f = GetProcAddress(g_w32u, n); }
    if (!f && g_gdi) { _snprintf_s(n, sizeof(n), _TRUNCATE, "D3DKMT%s", name); f = GetProcAddress(g_gdi, n); }
    if (!f) fprintf(stderr, "srvemu(kmt): no entry point %s\n", name);
    return (PFN_KMT)f;
}
#define KMT(name, arg) (kmt(#name) ? kmt(#name)(arg) : (NTSTATUS)0xC0000139)

static D3DKMT_HANDLE g_adapter, g_device;
static D3DKMT_CREATEPAGINGQUEUE g_pq;
static D3DKMT_HANDLE g_fences[2];
static volatile UINT64 *g_fencecpus[2];
static UINT64 g_fencevals[2];
static int g_ready;

static int setup(void)
{
    if (g_ready) return g_ready > 0;
    g_ready = -1;
    D3DKMT_ADAPTERINFO info[16];
    D3DKMT_ENUMADAPTERS2 e = { 16, info };
    if (KMT(EnumAdapters2, &e) < 0) return 0;
    for (UINT i = 0; i < e.NumAdapters && !g_adapter; i++) {
        D3DKMT_ADAPTERREGISTRYINFO reg = { 0 };
        D3DKMT_QUERYADAPTERINFO q = { info[i].hAdapter, KMTQAITYPE_ADAPTERREGISTRYINFO, &reg, sizeof(reg) };
        KMT(QueryAdapterInfo, &q);
        D3DKMT_UMDFILENAMEINFO umd = { KMTUMDVERSION_DX11 };
        D3DKMT_QUERYADAPTERINFO qu = { info[i].hAdapter, KMTQAITYPE_UMDRIVERNAME, &umd, sizeof(umd) };
        KMT(QueryAdapterInfo, &qu);
        if (wcsstr(reg.AdapterString, L"PowerVR") || wcsstr(umd.UmdFileName, L"MwGpu")) g_adapter = info[i].hAdapter;
    }
    if (!g_adapter) { fprintf(stderr, "srvemu(kmt): no PowerVR adapter\n"); return 0; }
    D3DKMT_CREATEDEVICE dev = { 0 };
    dev.hAdapter = g_adapter;
    if (KMT(CreateDevice, &dev) < 0) { fprintf(stderr, "srvemu(kmt): CreateDevice failed\n"); return 0; }
    g_device = dev.hDevice;
    g_pq.hDevice = g_device;
    g_pq.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
    if (KMT(CreatePagingQueue, &g_pq) < 0) { fprintf(stderr, "srvemu(kmt): CreatePagingQueue failed\n"); return 0; }
    for (int i = 0; i < 2; i++) {
        D3DKMT_CREATESYNCHRONIZATIONOBJECT2 c = { 0 };
        c.hDevice = g_device;
        c.Info.Type = D3DDDI_MONITORED_FENCE;
        NTSTATUS s = kmt("CreateSynchronizationObject") ? kmt("CreateSynchronizationObject")(&c) : (NTSTATUS)0xC0000139;
        if (s < 0) s = kmt("CreateSynchronizationObject2") ? kmt("CreateSynchronizationObject2")(&c) : s;
        if (s < 0) { fprintf(stderr, "srvemu(kmt): monitored fence: %08lx\n", (unsigned long)s); return 0; }
        g_fences[i] = c.hSyncObject;
        g_fencecpus[i] = (volatile UINT64 *)c.Info.MonitoredFence.FenceValueCPUVirtualAddress;
    }
    g_ready = 1;
    fprintf(stderr, "srvemu(kmt): MwGpuKmd device ready\n");
    return 1;
}

static int wait_object(D3DKMT_HANDLE h, volatile UINT64 *cur, UINT64 v, DWORD ms)
{
    LARGE_INTEGER f, t0, t;
    if (*cur >= v) return 1;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    do {
        for (int k = 0; k < 32; k++) YieldProcessor();
        if (*cur >= v) return 1;
        QueryPerformanceCounter(&t);
    } while ((t.QuadPart - t0.QuadPart) * 10000 < f.QuadPart);
    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (ev) {
        D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = { 0 };
        w.hDevice = g_device;
        w.ObjectCount = 1;
        w.ObjectHandleArray = &h;
        w.FenceValueArray = &v;
        w.hAsyncEvent = ev;
        NTSTATUS s = KMT(WaitForSynchronizationObjectFromCpu, &w);
        static int told;
        if (s < 0 && !told++) fprintf(stderr, "srvemu(kmt): fence event: %08lx, polling instead\n", (unsigned long)s);
    }
    int r;
    while (!(r = *cur >= v)) {
        QueryPerformanceCounter(&t);
        if ((UINT64)(t.QuadPart - t0.QuadPart) * 1000 / f.QuadPart >= ms) break;
        if (ev) WaitForSingleObject(ev, 15); else Sleep(1);
    }
    if (ev) CloseHandle(ev);
    return r;
}
static int wait_fence(int i, UINT64 v, DWORD ms) { return wait_object(g_fences[i], g_fencecpus[i], v, ms); }

static int wait_paging(UINT64 v)
{
    volatile UINT64 *cur = (volatile UINT64 *)g_pq.FenceValueCPUVirtualAddress;
    if (wait_object(g_pq.hSyncObject, cur, v, 5000)) return 1;
    fprintf(stderr, "srvemu(kmt): paging fence %llu never reached %llu\n", (unsigned long long)*cur, (unsigned long long)v);
    return 0;
}

typedef struct {
    D3DKMT_HANDLE h; uint64_t size; void *cpu; uint64_t pa;
    D3DKMT_HANDLE pq; volatile UINT64 *pqfence;
} kalloc;
#define K_TRACK 512
static kalloc *g_track[K_TRACK];
static int escape(void *data, unsigned size);
static int k_cache_op(void *cpu, uint64_t size, uint32_t op);
static uint64_t k_pa(const void *va)
{
    MW_ESC_VAINFO e = { 0 };
    e.Hdr.Magic = MW_ESCAPE_MAGIC; e.Hdr.Op = MW_ESC_VA_INFO; e.Va = (unsigned long long)(uintptr_t)va;
    return escape(&e, sizeof(e)) ? ~0ull : e.Pa;
}
static int k_pacheck(void)
{
    static int on = -1;
    if (on < 0) on = getenv("SRVEMU_PACHECK") != NULL;
    return on;
}
static void k_check(const char *why)
{
    static int logged;
    if (!k_pacheck()) return;
    for (int i = 0; i < K_TRACK; i++) {
        kalloc *k = g_track[i];
        if (!k) continue;
        uint64_t pa = k_pa(k->cpu);
        if (pa != k->pa && logged++ < 40)
            fprintf(stderr, "srvemu(kmt): %s: allocation %x (%llu bytes) at %p: physical %llx -> %llx\n", why, k->h,
                    (unsigned long long)k->size, k->cpu, (unsigned long long)k->pa, (unsigned long long)pa);
        k->pa = pa;
    }
}

static void *k_alloc(uint64_t size, void **bh)
{
    if (!setup()) return NULL;
    MW_TEST_ALLOCATION priv = { MW_TEST_ALLOCATION_MAGIC, (unsigned)size };
    D3DDDI_ALLOCATIONINFO2 ai = { 0 };
    D3DKMT_CREATEALLOCATION ca = { 0 };
    ai.pPrivateDriverData = &priv;
    ai.PrivateDriverDataSize = sizeof(priv);
    ca.hDevice = g_device;
    ca.NumAllocations = 1;
    ca.pAllocationInfo2 = &ai;
    NTSTATUS s = KMT(CreateAllocation, &ca);
    if (s < 0) { fprintf(stderr, "srvemu(kmt): CreateAllocation %llu: %08lx\n", (unsigned long long)size, (unsigned long)s); return NULL; }
    D3DKMT_LOCK2 lk = { 0 };
    lk.hDevice = g_device;
    lk.hAllocation = ai.hAllocation;
    if ((s = KMT(Lock2, &lk)) < 0) { fprintf(stderr, "srvemu(kmt): Lock2: %08lx\n", (unsigned long)s); return NULL; }
    UINT prio = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
    D3DDDI_MAKERESIDENT res = { 0 };
    res.hPagingQueue = g_pq.hPagingQueue;
    res.NumAllocations = 1;
    res.AllocationList = &ai.hAllocation;
    res.PriorityList = &prio;
    if ((s = KMT(MakeResident, &res)) < 0) { fprintf(stderr, "srvemu(kmt): MakeResident: %08lx\n", (unsigned long)s); return NULL; }
    if (res.PagingFenceValue) wait_paging(res.PagingFenceValue);
    kalloc *k = calloc(1, sizeof(*k));
    k->h = ai.hAllocation; k->size = size; k->cpu = lk.pData;
    memset(k->cpu, 0, (size_t)size);
    k_cache_op(k->cpu, size, 3);
    k->pa = k_pacheck() ? k_pa(k->cpu) : 0;
    { static int n; if (n++ < 6) fprintf(stderr, "srvemu(kmt): allocation %x (%llu bytes) at %p\n", k->h,
                                         (unsigned long long)size, k->cpu); }
    for (int i = 0; i < K_TRACK; i++) if (!g_track[i]) { g_track[i] = k; break; }
    *bh = k;
    return k->cpu;
}

#define K_FOREIGN 256
static kalloc *g_foreign[K_FOREIGN];
static SRWLOCK g_foreignlock = SRWLOCK_INIT;
static void *k_foreign(uint32_t allocation, uint32_t paging_queue, volatile uint64_t *paging_fence, void *cpu, uint64_t size)
{
    kalloc *k = calloc(1, sizeof(*k));
    if (!k) return NULL;
    k->h = allocation; k->size = size; k->cpu = cpu; k->pq = paging_queue; k->pqfence = (volatile UINT64 *)paging_fence;
    AcquireSRWLockExclusive(&g_foreignlock);
    for (int i = 0; i < K_FOREIGN; i++) if (!g_foreign[i]) { g_foreign[i] = k; break; }
    ReleaseSRWLockExclusive(&g_foreignlock);
    return k;
}

static void foreign_back(void)
{
    static int off = -1, stat;
    if (off < 0) { stat = getenv("SRVEMU_BACKSTAT") != NULL; off = getenv("SRVEMU_NOBACK") != NULL; }
    if (off) return;
    static D3DKMT_HANDLE list[K_FOREIGN];
    static UINT prio[K_FOREIGN];
    unsigned char done[K_FOREIGN] = { 0 };
    LARGE_INTEGER t0, t1, f;
    UINT all = 0;
    if (stat) QueryPerformanceCounter(&t0);
    AcquireSRWLockShared(&g_foreignlock);
    for (int i = 0; i < K_FOREIGN; i++) {
        if (!g_foreign[i] || done[i]) continue;
        const D3DKMT_HANDLE pq = g_foreign[i]->pq;
        volatile UINT64 *fence = g_foreign[i]->pqfence;
        UINT n = 0;
        for (int k = i; k < K_FOREIGN; k++)
            if (g_foreign[k] && g_foreign[k]->pq == pq) { list[n] = g_foreign[k]->h; prio[n++] = D3DDDI_ALLOCATIONPRIORITY_NORMAL; done[k] = 1; }
        all += n;
        for (UINT at = 0, step = n; at < n; at += step) {
            D3DDDI_MAKERESIDENT res = { 0 };
            res.hPagingQueue = pq;
            res.NumAllocations = step;
            res.AllocationList = &list[at];
            res.PriorityList = &prio[at];
            NTSTATUS s = KMT(MakeResident, &res);
            if (s < 0 && step > 1) { step = 1; at = (UINT)-1; continue; }
            int ms = 0;
            if (s >= 0 && res.PagingFenceValue && fence)
                for (; ms < 1000 && *fence < res.PagingFenceValue; ms++) Sleep(1);
            static int told;
            if ((s < 0 || ms) && told++ < 20)
                fprintf(stderr, "srvemu(kmt): %u shared allocations back: %08lx after %d ms\n", step, (unsigned long)s, ms);
        }
    }
    ReleaseSRWLockShared(&g_foreignlock);
    if (stat && all) {
        static LONGLONG sum; static int cnt;
        QueryPerformanceCounter(&t1); QueryPerformanceFrequency(&f);
        sum += t1.QuadPart - t0.QuadPart;
        if (++cnt % 100 == 0) { fprintf(stderr, "srvemu(kmt): back: %u allocations, %.1f us a job\n", all, sum * 1e4 / f.QuadPart); sum = 0; }
    }
}

static void k_free(void *bh)
{
    kalloc *k = bh;
    if (k->pq) {
        AcquireSRWLockExclusive(&g_foreignlock);
        for (int i = 0; i < K_FOREIGN; i++) if (g_foreign[i] == k) g_foreign[i] = NULL;
        ReleaseSRWLockExclusive(&g_foreignlock);
        free(k);
        return;
    }
    for (int i = 0; i < K_TRACK; i++) if (g_track[i] == k) g_track[i] = NULL;
    D3DKMT_UNLOCK2 ul = { 0 };
    ul.hDevice = g_device; ul.hAllocation = k->h;
    KMT(Unlock2, &ul);
    D3DKMT_DESTROYALLOCATION2 da = { 0 };
    da.hDevice = g_device; da.phAllocationList = &k->h; da.AllocationCount = 1;
    NTSTATUS s = KMT(DestroyAllocation2, &da);
    if (s < 0) fprintf(stderr, "srvemu(kmt): DestroyAllocation2: %08lx\n", (unsigned long)s);
    free(k);
}

static int k_heap(uint64_t base, uint64_t len)
{
    if (!setup()) return 1;
    D3DDDI_RESERVEGPUVIRTUALADDRESS rv = { 0 };
    rv.hPagingQueue = g_pq.hPagingQueue;
    rv.BaseAddress = base & ~0xffffull;
    rv.Size = ((base + len + 0xffff) & ~0xffffull) - rv.BaseAddress;
    rv.ReservationType = D3DDDIGPUVIRTUALADDRESS_RESERVE_NO_ACCESS;
    NTSTATUS s = KMT(ReserveGpuVirtualAddress, &rv);
    if (s < 0) { rv.hPagingQueue = g_adapter; s = KMT(ReserveGpuVirtualAddress, &rv); }
    if (s < 0) fprintf(stderr, "srvemu(kmt): reserve heap %010llx+%llx: %08lx (left to the mappings)\n",
                       (unsigned long long)base, (unsigned long long)len, (unsigned long)s);
    return 0;
}

static int k_map(void *bh, uint64_t va, uint64_t off, uint64_t len)
{
    kalloc *k = bh;
    D3DDDI_MAPGPUVIRTUALADDRESS map = { 0 };
    map.hPagingQueue = k->pq ? k->pq : g_pq.hPagingQueue;
    map.BaseAddress = va;
    map.hAllocation = k->h;
    map.OffsetInPages = off / 4096;
    map.SizeInPages = (len + 4095) / 4096;
    map.Protection.Write = 1;
    NTSTATUS s = KMT(MapGpuVirtualAddress, &map);
    if (s < 0 || map.VirtualAddress != va) {
        fprintf(stderr, "srvemu(kmt): map %010llx (+%llx, %llx bytes): %08lx, got %llx\n", (unsigned long long)va,
                (unsigned long long)off, (unsigned long long)len, (unsigned long)s, (unsigned long long)map.VirtualAddress);
        return 1;
    }
    if (map.PagingFenceValue) {
        if (k->pq) { for (int ms = 0; ms < 2000 && k->pqfence && *k->pqfence < map.PagingFenceValue; ms++) Sleep(1); }
        else wait_paging(map.PagingFenceValue);
    }
    return 0;
}

static void note_ctx(D3DKMT_HANDLE h, int type, const void *st, uint32_t stsize);
static void *k_ctx(int type, const void *st, uint32_t stsize)
{
    if (!setup()) return NULL;
    static MW_CONTEXT_DESC desc;
    if (stsize > MW_CTX_MAX_STATIC) { fprintf(stderr, "srvemu(kmt): static state %u bytes too big\n", stsize); return NULL; }
    memset(&desc, 0, sizeof(desc));
    desc.Magic = MW_CONTEXT_MAGIC;
    desc.Type = type == SRVEMU_CTX_COMPUTE ? MW_CTX_COMPUTE : type == SRVEMU_CTX_TRANSFER ? MW_CTX_TRANSFER : MW_CTX_RENDER;
    desc.StaticSize = stsize;
    if (st && stsize) memcpy(desc.Static, st, stsize);
    D3DKMT_CREATECONTEXTVIRTUAL ctx = { 0 };
    ctx.hDevice = g_device;
    ctx.NodeOrdinal = desc.Type == MW_CTX_TRANSFER ? 1 : 0;
    ctx.EngineAffinity = 1;
    ctx.ClientHint = D3DKMT_CLIENTHINT_DX11;
    ctx.pPrivateDriverData = &desc;
    ctx.PrivateDriverDataSize = sizeof(desc);
    NTSTATUS s = KMT(CreateContextVirtual, &ctx);
    if (s < 0 && ctx.NodeOrdinal) { ctx.NodeOrdinal = 0; s = KMT(CreateContextVirtual, &ctx); }
    if (s < 0) { fprintf(stderr, "srvemu(kmt): CreateContextVirtual type %d: %08lx\n", type, (unsigned long)s); return NULL; }
    fprintf(stderr, "srvemu(kmt): context type %d (static state %u bytes)\n", type, stsize);
    note_ctx(ctx.hContext, type, st, stsize);
    return (void *)(uintptr_t)ctx.hContext;
}

static struct { D3DKMT_HANDLE xfer, stream; int used; uint32_t stsize; unsigned char st[MW_CTX_MAX_STATIC]; } g_xctx[16];
static D3DKMT_HANDLE g_rctx[16];
#define NSTREAM 4096u
static D3DKMT_HANDLE g_instream[2][NSTREAM];
static int escape(void *data, unsigned size);
static int chain_on(void)
{
    static int on = -1;
    if (on < 0) {
        MW_ESC_TESTSW t = { 0 };
        t.Hdr.Magic = MW_ESCAPE_MAGIC; t.Hdr.Op = MW_ESC_TEST;
        on = !escape(&t, sizeof(t)) && (t.Flags & MW_TEST_CHAIN);
        if (on) fprintf(stderr, "srvemu(kmt): transfers go in the render context's stream\n");
    }
    return on;
}
static void note_ctx(D3DKMT_HANDLE h, int type, const void *st, uint32_t stsize)
{
    int i = 0;
    if (type == SRVEMU_CTX_RENDER) {
        while (i < 16 && g_rctx[i]) i++;
        if (i < 16) g_rctx[i] = h;
    } else if (type == SRVEMU_CTX_TRANSFER) {
        while (i < 16 && g_xctx[i].xfer) i++;
        if (i == 16) return;
        memset(&g_xctx[i], 0, sizeof(g_xctx[i]));
        g_xctx[i].xfer = h; g_xctx[i].stsize = stsize;
        if (st && stsize) memcpy(g_xctx[i].st, st, stsize);
    }
}
static int xctx_of(D3DKMT_HANDLE h) { for (int i = 0; i < 16; i++) if (h && g_xctx[i].xfer == h) return i; return -1; }
static D3DKMT_HANDLE stream_of(D3DKMT_HANDLE h)
{
    int i = xctx_of(h);
    if (i < 0) return h;
    if (!g_xctx[i].used) {
        g_xctx[i].used = 1;
        for (int k = 15; k >= 0 && !g_xctx[i].stream && chain_on(); k--) {
            int taken = !g_rctx[k];
            for (int j = 0; j < 16; j++) taken |= g_xctx[j].stream == g_rctx[k];
            if (!taken) g_xctx[i].stream = g_rctx[k];
        }
    }
    return g_xctx[i].stream ? g_xctx[i].stream : h;
}

static SRWLOCK g_kicklock = SRWLOCK_INIT;
static int k_kick_locked(void *ctx, int type, const void *cmd, uint32_t size);
static void k_check_fences(const char *why)
{
    static uint64_t was[2]; static int logged;
    if (!k_pacheck()) return;
    for (int i = 0; i < 2; i++) {
        if (!g_fencecpus[i]) continue;
        uint64_t pa = k_pa((const void *)g_fencecpus[i]);
        if (pa != was[i] && logged++ < 10)
            fprintf(stderr, "srvemu(kmt): %s: fence %d CPU %p: physical %llx -> %llx\n", why, i, (void *)g_fencecpus[i],
                    (unsigned long long)was[i], (unsigned long long)pa);
        was[i] = pa;
    }
}
static int k_kick(void *ctx, int type, const void *cmd, uint32_t size)
{
    k_check("before kick"); k_check_fences("before kick");
    AcquireSRWLockExclusive(&g_kicklock);
    int r = k_kick_locked(ctx, type, cmd, size);
    ReleaseSRWLockExclusive(&g_kicklock);
    return r;
}

static int k_submit(void *ctx, int fence, const void *cmd, uint32_t size, UINT64 *v);
static int k_kick_async(void *ctx, int type, const void *cmd, uint32_t size, uint64_t *ticket)
{
    const int fi = type == SRVEMU_CTX_TRANSFER;
    k_check("before async kick"); k_check_fences("before async kick");
    AcquireSRWLockExclusive(&g_kicklock);
    UINT64 v = 0;
    int r = k_submit(ctx, fi, cmd, size, &v);
    ReleaseSRWLockExclusive(&g_kicklock);
    *ticket = fi ? v : v | SRVEMU_TICKET_RENDER;
    return r;
}
#define T_FENCE(t) ((t) & SRVEMU_TICKET_RENDER ? 0 : 1)
#define T_VALUE(t) ((t) & ~SRVEMU_TICKET_RENDER)
static int k_wait(uint64_t ticket, uint32_t ms) { return wait_fence(T_FENCE(ticket), T_VALUE(ticket), ms); }
static int k_done(uint64_t ticket) { return *g_fencecpus[T_FENCE(ticket)] >= T_VALUE(ticket); }
static int gpu_wait(D3DKMT_HANDLE hctx, int fence, UINT64 v)
{
    if (!v || *g_fencecpus[fence] >= v) return 0;
    hctx = stream_of(hctx);
    if (chain_on() && g_fencevals[fence] - v < NSTREAM && g_instream[fence][v % NSTREAM] == hctx) return 0;
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU w = { 0 };
    w.hContext = hctx;
    w.ObjectCount = 1;
    w.ObjectHandleArray = &g_fences[fence];
    w.MonitoredFenceValueArray = &v;
    NTSTATUS s = KMT(WaitForSynchronizationObjectFromGpu, &w);
    if (s >= 0) return 0;
    static int told;
    if (!told++) fprintf(stderr, "srvemu(kmt): GPU wait: %08lx, waiting on the CPU instead\n", (unsigned long)s);
    return wait_fence(fence, v, 10000) ? 0 : 1;
}
static int k_gpu_wait(void *ctx, uint64_t ticket) { return gpu_wait((D3DKMT_HANDLE)(uintptr_t)ctx, T_FENCE(ticket), T_VALUE(ticket)); }
static void k_wait_any(uint64_t a, uint64_t b, uint32_t ms)
{
    if (!a || !b) { k_wait(a ? a : b, ms); return; }
    if (k_done(a) || k_done(b)) return;
    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!ev) { Sleep(1); return; }
    D3DKMT_HANDLE h[2] = { g_fences[T_FENCE(a)], g_fences[T_FENCE(b)] };
    UINT64 v[2] = { T_VALUE(a), T_VALUE(b) };
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = { 0 };
    w.hDevice = g_device;
    w.ObjectCount = 2;
    w.ObjectHandleArray = h;
    w.FenceValueArray = v;
    w.hAsyncEvent = ev;
    w.Flags.WaitAny = 1;
    if (KMT(WaitForSynchronizationObjectFromCpu, &w) >= 0) WaitForSingleObject(ev, ms); else Sleep(1);
    CloseHandle(ev);
}

static int k_kick_locked(void *ctx, int type, const void *cmd, uint32_t size)
{
    (void)type;
    UINT64 v;
    int fi = type == SRVEMU_CTX_TRANSFER;
    if (k_submit(ctx, fi, cmd, size, &v)) return 1;
    ULONGLONG t0 = GetTickCount64();
    wait_fence(fi, v, 10000);
    int ms = (int)(GetTickCount64() - t0);
    UINT64 f = *g_fencecpus[fi];
    if (f == ~0ull) {
        fprintf(stderr, "srvemu(kmt): GPU reset while waiting for kick %llu (%d ms, %u command bytes): device lost\n",
                (unsigned long long)v, ms, size);
        return 1;
    }
    if (ms > 50 || f < v)
        fprintf(stderr, "srvemu(kmt): kick %llu %s after %d ms (fence %llu)\n", (unsigned long long)v,
                f >= v ? "done" : "NOT DONE", ms, (unsigned long long)f);
    return f >= v ? 0 : 1;
}

static int k_submit(void *ctx, int fence, const void *cmd, uint32_t size, UINT64 *pv)
{
    static MW_SUBMIT job;
    D3DKMT_HANDLE hctx = (D3DKMT_HANDLE)(uintptr_t)ctx;
    if (size > MW_JOB_MAX_CMD) { fprintf(stderr, "srvemu(kmt): command %u bytes too big\n", size); return 1; }
    memset(&job, 0, sizeof(job));
    job.Magic = MW_JOB_MAGIC;
    job.CmdSize = size;
    memcpy(job.Cmd, cmd, size);
    if (fence && stream_of(hctx) != hctx) {
        const int x = xctx_of(hctx);
        MW_XFER_JOB *xj = (MW_XFER_JOB *)job.Cmd;
        if (size > sizeof(xj->Cmd)) { fprintf(stderr, "srvemu(kmt): transfer command %u bytes too big\n", size); return 1; }
        job.Magic = MW_JOB_XFER_MAGIC;
        job.CmdSize = sizeof(*xj);
        memset(xj, 0, sizeof(*xj));
        xj->CmdSize = size; xj->StaticSize = g_xctx[x].stsize;
        memcpy(xj->Static, g_xctx[x].st, g_xctx[x].stsize);
        memcpy(xj->Cmd, cmd, size);
        hctx = g_xctx[x].stream;
    }
    static int nodsb = -1;
    if (nodsb < 0) nodsb = getenv("SRVEMU_NODSB") != NULL;
    if (!nodsb) __dsb(_ARM64_BARRIER_SY);
    foreign_back();
    D3DKMT_SUBMITCOMMAND sub = { 0 };
    sub.Commands = 0x8000000000ull;
    sub.CommandLength = 64;
    sub.BroadcastContextCount = 1;
    sub.BroadcastContext[0] = hctx;
    sub.pPrivateDriverData = &job;
    sub.PrivateDriverDataSize = sizeof(job);
    static D3DKMT_HANDLE lastctx[2];
    if (lastctx[fence] != hctx && gpu_wait(hctx, fence, g_fencevals[fence])) return 1;
    lastctx[fence] = hctx;
    NTSTATUS s = KMT(SubmitCommand, &sub);
    if (s < 0) { fprintf(stderr, "srvemu(kmt): SubmitCommand: %08lx\n", (unsigned long)s); return 1; }
    UINT64 v = ++g_fencevals[fence];
    g_instream[fence][v % NSTREAM] = hctx;
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 sig = { 0 };
    sig.ObjectCount = 1;
    sig.ObjectHandleArray = &g_fences[fence];
    sig.BroadcastContextCount = 1;
    sig.BroadcastContextArray = &hctx;
    sig.MonitoredFenceValueArray = &v;
    if ((s = KMT(SignalSynchronizationObjectFromGpu2, &sig)) < 0) { fprintf(stderr, "srvemu(kmt): signal: %08lx\n", (unsigned long)s); return 1; }
    *pv = v;
    return 0;
}

static void k_ctx_destroy(void *ctx)
{
    D3DKMT_DESTROYCONTEXT d = { 0 };
    d.hContext = (D3DKMT_HANDLE)(uintptr_t)ctx;
    for (int i = 0; i < 16; i++) {
        if (g_xctx[i].xfer == d.hContext) memset(&g_xctx[i], 0, sizeof(g_xctx[i]));
        if (g_xctx[i].stream == d.hContext) g_xctx[i].stream = 0;
        if (g_rctx[i] == d.hContext) g_rctx[i] = 0;
    }
    if (d.hContext) KMT(DestroyContext, &d);
}

static INIT_ONCE g_lockonce = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_lockcs;
static BOOL CALLBACK lock_init(PINIT_ONCE o, void *p, void **c) { (void)o; (void)p; (void)c; InitializeCriticalSection(&g_lockcs); return TRUE; }
static int escape(void *data, unsigned size)
{
    D3DKMT_ESCAPE e = { 0 };
    e.hAdapter = g_adapter;
    e.hDevice = g_device;
    e.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    e.pPrivateDriverData = data;
    e.PrivateDriverDataSize = size;
    NTSTATUS s = KMT(Escape, &e);
    MW_ESCAPE_HDR *h = data;
    if (s < 0 || h->Status < 0) { fprintf(stderr, "srvemu(kmt): escape %u: %08lx / %08lx\n", h->Op, (unsigned long)s, (unsigned long)h->Status); return 1; }
    return 0;
}

static int k_freelist(uint64_t va, void *cpu, uint64_t bufsize, uint32_t max, uint32_t init, uint32_t grow, uint32_t thr, uint32_t *fw)
{
    MW_ESC_FREELIST f = { 0 };
    f.Hdr.Magic = MW_ESCAPE_MAGIC;
    f.Hdr.Op = MW_ESC_CREATE_FREELIST;
    f.StateVa = va; f.StateCpu = (unsigned long long)(uintptr_t)cpu; f.BufSize = bufsize;
    f.MaxPages = max; f.InitPages = init; f.GrowPages = grow; f.GrowThreshold = thr;
    if (escape(&f, sizeof(f))) return 1;
    *fw = f.FwAddr;
    return 0;
}

static int k_hwrt(const srvemu_hwrt *h, uint32_t fw[2])
{
    MW_ESC_HWRT e = { 0 };
    e.Hdr.Magic = MW_ESCAPE_MAGIC;
    e.Hdr.Op = MW_ESC_CREATE_HWRT;
    e.TailPtrsVa = h->tail_ptrs_va; e.VHeapTableVa = h->vheap_table_va; e.PPPMultiSampleCtl = h->ppp_ms_ctl;
    e.MListsVa = h->mlists_va; e.PMStatesVa = h->pm_states_va; e.PMSecureStatesVa = h->pm_secure_va;
    e.PMStatesCpu = (unsigned long long)(uintptr_t)h->pm_states_cpu;
    e.LocalFwAddr = h->local_fw; e.LocalMaxPages = h->local_max; e.GlobalFwAddr = h->global_fw; e.GlobalMaxPages = h->global_max;
    e.ISPMergeLowerX = h->u[0]; e.ISPMergeLowerY = h->u[1]; e.ISPMergeScaleX = h->u[2]; e.ISPMergeScaleY = h->u[3];
    e.ISPMergeUpperX = h->u[4]; e.ISPMergeUpperY = h->u[5]; e.PPPScreen = h->u[6]; e.RgnStride = h->u[7];
    e.TEAA = h->u[8]; e.TEMTILE1 = h->u[9]; e.TEMTILE2 = h->u[10]; e.TEScreen = h->u[11];
    e.TPCSize = h->u[12]; e.TPCStride = h->u[13]; e.MaxRTs = h->max_rts;
    if (escape(&e, sizeof(e))) return 1;
    fw[0] = e.FwAddr[0]; fw[1] = e.FwAddr[1];
    return 0;
}

static void k_destroy(int what, uint32_t fwaddr)
{
    MW_ESC_DESTROY e = { 0 };
    e.Hdr.Magic = MW_ESCAPE_MAGIC;
    e.Hdr.Op = what == SRVEMU_DESTROY_HWRT ? MW_ESC_DESTROY_HWRT : MW_ESC_DESTROY_FREELIST;
    e.FwAddr = fwaddr;
    D3DKMT_ESCAPE x = { 0 };
    x.hAdapter = g_adapter;
    x.hDevice = g_device;
    x.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    x.pPrivateDriverData = &e;
    x.PrivateDriverDataSize = sizeof(e);
    NTSTATUS s = KMT(Escape, &x);
    if (s < 0 || (e.Hdr.Status < 0 && (unsigned long)e.Hdr.Status != 0xC0000225ul))
        fprintf(stderr, "srvemu(kmt): destroy %d %08x: %08lx / %08lx\n", what, fwaddr, (unsigned long)s, (unsigned long)e.Hdr.Status);
}

static int k_cache_op(void *cpu, uint64_t size, uint32_t op)
{
    MW_ESC_CACHE e = { 0 };
    if (op == 0 || size == 0) return 0;
    e.Hdr.Magic = MW_ESCAPE_MAGIC;
    e.Hdr.Op = MW_ESC_CACHE_OP;
    e.Va = (unsigned long long)(uintptr_t)cpu; e.Size = size; e.Op = op;
    return escape(&e, sizeof(e));
}

static void k_lock(void) { InitOnceExecuteOnce(&g_lockonce, lock_init, NULL, NULL); EnterCriticalSection(&g_lockcs); }
static void k_unlock(void) { LeaveCriticalSection(&g_lockcs); }
static int k_trylock(void) { InitOnceExecuteOnce(&g_lockonce, lock_init, NULL, NULL); return TryEnterCriticalSection(&g_lockcs) != 0; }

static D3DKMT_HANDLE g_shared[16], g_sharedctx;
static int k_open_shared(void *nt)
{
    int i = 0;
    while (i < 16 && g_shared[i]) i++;
    if (i == 16 || !setup()) return 0;
    if (!g_sharedctx) {
        D3DKMT_CREATECONTEXTVIRTUAL c = { 0 };
        c.hDevice = g_device; c.EngineAffinity = 1; c.ClientHint = D3DKMT_CLIENTHINT_DX11;
        if (KMT(CreateContextVirtual, &c) < 0) return 0;
        g_sharedctx = c.hContext;
    }
    D3DKMT_OPENSYNCOBJECTFROMNTHANDLE2 o = { 0 };
    o.hNtHandle = nt; o.hDevice = g_device;
    NTSTATUS s = KMT(OpenSyncObjectFromNtHandle2, &o);
    if (s < 0) { fprintf(stderr, "srvemu(kmt): shared fence: %08lx\n", (unsigned long)s); return 0; }
    g_shared[i] = o.hSyncObject;
    return i + 1;
}
static int k_signal_shared(int id, uint64_t value, uint64_t a, uint64_t b)
{
    if (id < 1 || id > 16 || !g_shared[id - 1]) return -1;
    void *c = (void *)(uintptr_t)g_sharedctx;
    UINT64 v = value;
    if (!(a && k_gpu_wait(c, a)) && !(b && k_gpu_wait(c, b))) {
        D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 g = { 0 };
        g.ObjectCount = 1; g.ObjectHandleArray = &g_shared[id - 1];
        g.BroadcastContextCount = 1; g.BroadcastContextArray = &g_sharedctx;
        g.MonitoredFenceValueArray = &v;
        if (KMT(SignalSynchronizationObjectFromGpu2, &g) >= 0) return 0;
    }
    if (a) k_wait(a, 5000);
    if (b) k_wait(b, 5000);
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU s = { 0 };
    s.hDevice = g_device; s.ObjectCount = 1; s.ObjectHandleArray = &g_shared[id - 1]; s.FenceValueArray = &v;
    return KMT(SignalSynchronizationObjectFromCpu, &s) < 0 ? -1 : 0;
}

DWORD WINAPI srvemu_ticks(void *arg)
{
    D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME o = { 0 };
    (void)arg;
    wcscpy_s(o.DeviceName, 32, L"\\\\.\\DISPLAY1");
    if (KMT(OpenAdapterFromGdiDisplayName, &o) < 0) { srvemu_trace("no ticks"); return 0; }
    D3DKMT_WAITFORVERTICALBLANKEVENT w = { o.hAdapter, 0, o.VidPnSourceId };
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    while (KMT(WaitForVerticalBlankEvent, &w) >= 0) srvemu_trace("tick");
    return 0;
}

const srvemu_backend srvemu_kmt = { k_alloc, NULL, NULL, NULL, k_map, NULL, k_ctx, k_ctx_destroy, k_kick, NULL, k_heap,
                                     k_freelist, k_hwrt, k_lock, k_unlock, k_kick_async, k_done, k_destroy, k_free, k_cache_op,
                                     k_foreign, k_wait, k_trylock, k_gpu_wait, k_wait_any, k_open_shared, k_signal_shared };
