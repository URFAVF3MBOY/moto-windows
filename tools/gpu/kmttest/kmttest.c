/* SPDX-License-Identifier: MIT */
#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "..\..\..\drivers\MwGpuKmd\MwUapi.h"

typedef NTSTATUS (APIENTRY *PFN_KMT)(void *);
static HMODULE g_W32u, g_Gdi;
static PFN_KMT Kmt(const char *name)
{
    char n[96];
    FARPROC f = NULL;
    if (g_W32u) { _snprintf_s(n, sizeof(n), _TRUNCATE, "NtGdiDdDDI%s", name); f = GetProcAddress(g_W32u, n); }
    if (!f && g_Gdi) { _snprintf_s(n, sizeof(n), _TRUNCATE, "D3DKMT%s", name); f = GetProcAddress(g_Gdi, n); }
    if (!f) printf("no entry point for %s\n", name);
    return (PFN_KMT)f;
}
static NTSTATUS Kmt2(const char *w32uName, const char *gdiName, void *arg)
{
    char n[96];
    FARPROC f = NULL;
    if (g_W32u) { _snprintf_s(n, sizeof(n), _TRUNCATE, "NtGdiDdDDI%s", w32uName); f = GetProcAddress(g_W32u, n); }
    if (!f && g_Gdi) { _snprintf_s(n, sizeof(n), _TRUNCATE, "D3DKMT%s", gdiName); f = GetProcAddress(g_Gdi, n); }
    if (!f) { printf("no entry point for %s\n", w32uName); return (NTSTATUS)0xC0000139; }
    return ((PFN_KMT)f)(arg);
}
#define KMT(name, arg) (Kmt(#name) ? Kmt(#name)(arg) : (NTSTATUS)0xC0000139)

#define CHECK(what, call) do { NTSTATUS s_ = (call); printf("%-28s %08lx\n", what, (unsigned long)s_); \
                               if (s_ < 0) return 1; } while (0)

static D3DKMT_HANDLE FindAdapter(void)
{
    D3DKMT_ADAPTERINFO info[16];
    D3DKMT_ENUMADAPTERS2 e = { 16, info };
    UINT i;
    if (KMT(EnumAdapters2, &e) < 0) return 0;
    for (i = 0; i < e.NumAdapters; i++) {
        D3DKMT_ADAPTERREGISTRYINFO reg = { 0 };
        D3DKMT_QUERYADAPTERINFO q = { info[i].hAdapter, KMTQAITYPE_ADAPTERREGISTRYINFO, &reg, sizeof(reg) };
        KMT(QueryAdapterInfo, &q);
        printf("adapter %u: luid %08lx:%08lx \"%ls\"\n", i, info[i].AdapterLuid.HighPart, info[i].AdapterLuid.LowPart,
               reg.AdapterString);
        D3DKMT_UMDFILENAMEINFO umd = { KMTUMDVERSION_DX11 };
        D3DKMT_QUERYADAPTERINFO qu = { info[i].hAdapter, KMTQAITYPE_UMDRIVERNAME, &umd, sizeof(umd) };
        KMT(QueryAdapterInfo, &qu);
        printf("  UMD \"%ls\"\n", umd.UmdFileName);
        if (wcsstr(reg.AdapterString, L"PowerVR") || wcsstr(umd.UmdFileName, L"MwGpu")) return info[i].hAdapter;
    }
    return 0;
}

static int WaitFence(const D3DKMT_CREATEPAGINGQUEUE *pq, UINT64 value)
{
    volatile UINT64 *cur = (volatile UINT64 *)pq->FenceValueCPUVirtualAddress;
    int ms;
    for (ms = 0; ms < 5000 && *cur < value; ms += 10) Sleep(10);
    printf("paging fence %llu, wanted %llu, after %d ms\n", (unsigned long long)*cur, (unsigned long long)value, ms);
    return *cur >= value;
}

typedef struct { unsigned Magic, Version, Count, CmdSize, StaticSize, CheckLen; unsigned long long CheckVa; unsigned Type, Pad; } RP_HDR;
typedef struct { unsigned Magic, Version, Count, JobCount, CheckLen, Pad; unsigned long long CheckVa; } RP_HDR3;
typedef struct { unsigned long long Va; unsigned Len, Flags; } RP_REGION;
typedef struct { unsigned long long StateVa, BufSize; unsigned Max, Init, Grow, Thr; } RP_FL;
typedef struct {
    unsigned long long TailPtrs, VHeap, MsCtl, MLists, PMStates, PMSecure;
    unsigned u[15], Pad;
} RP_HWRT;
#define RP_MAX 64
#define PAD8(n) (((n) + 7u) & ~7u)

static struct { unsigned long long Va; unsigned Len; D3DKMT_HANDLE Alloc; unsigned Sum; } g_Reg[RP_MAX];
static unsigned g_NReg;
static D3DKMT_HANDLE g_Ctx[4];

static unsigned char *CpuOf(D3DKMT_HANDLE hDevice, unsigned long long va)
{
    unsigned i;
    for (i = 0; i < g_NReg; i++) {
        if (va >= g_Reg[i].Va && va < g_Reg[i].Va + g_Reg[i].Len) {
            D3DKMT_LOCK2 lk = { 0 };
            lk.hDevice = hDevice;
            lk.hAllocation = g_Reg[i].Alloc;
            if (KMT(Lock2, &lk) < 0) return NULL;
            return (unsigned char *)lk.pData + (va - g_Reg[i].Va);
        }
    }
    printf("no buffer at %llx\n", va);
    return NULL;
}

static void ShowChanges(D3DKMT_HANDLE hDevice, const char *when)
{
    unsigned i, k;
    for (i = 0; i < g_NReg; i++) {
        D3DKMT_LOCK2 lk = { 0 };
        D3DKMT_UNLOCK2 ul = { 0 };
        const unsigned *w;
        unsigned sum = 0, nz = 0;
        lk.hDevice = hDevice;
        lk.hAllocation = g_Reg[i].Alloc;
        if (KMT(Lock2, &lk) < 0) continue;
        w = (const unsigned *)lk.pData;
        for (k = 0; k < g_Reg[i].Len / 4; k++) { sum = sum * 31u + w[k]; nz += w[k] != 0; }
        if (when && sum != g_Reg[i].Sum)
            printf("  %s: %010llx (%x bytes) changed, %u nonzero words, first %08x %08x %08x %08x\n", when, g_Reg[i].Va,
                   g_Reg[i].Len, nz, w[0], w[1], w[2], w[3]);
        g_Reg[i].Sum = sum;
        ul.hDevice = hDevice;
        ul.hAllocation = g_Reg[i].Alloc;
        KMT(Unlock2, &ul);
    }
}

static int MwEscape(D3DKMT_HANDLE hAdapter, D3DKMT_HANDLE hDevice, void *data, unsigned size)
{
    D3DKMT_ESCAPE e = { 0 };
    NTSTATUS s;
    e.hAdapter = hAdapter;
    e.hDevice = hDevice;
    e.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    e.pPrivateDriverData = data;
    e.PrivateDriverDataSize = size;
    s = KMT(Escape, &e);
    printf("escape %u: %08lx, driver %08x\n", ((MW_ESCAPE_HDR *)data)->Op, (unsigned long)s, ((MW_ESCAPE_HDR *)data)->Status);
    return s >= 0 && ((MW_ESCAPE_HDR *)data)->Status >= 0;
}

static int MapRegions(D3DKMT_HANDLE hAdapter, D3DKMT_HANDLE hDevice, const D3DKMT_CREATEPAGINGQUEUE *pq,
                      unsigned char *p, unsigned count)
{
    unsigned long long rlo[RP_MAX], rhi[RP_MAX];
    unsigned nres = 0, i, j, k;
    UINT prio[RP_MAX];
    D3DKMT_HANDLE alloc[RP_MAX];
    UINT64 fenceWanted = 0;
    unsigned char *q = p;

    if (count > RP_MAX) return 0;
    for (i = 0; i < count; i++) {
        RP_REGION *r = (RP_REGION *)q;
        unsigned long long lo = r->Va & ~0xFFFFull, hi = (r->Va + r->Len + 0xFFFF) & ~0xFFFFull;
        q += sizeof(*r) + ((r->Flags & 3) ? 0 : r->Len);
        for (j = 0; j < nres; j++)
            if (lo <= rhi[j] && hi >= rlo[j]) { if (lo < rlo[j]) rlo[j] = lo; if (hi > rhi[j]) rhi[j] = hi; break; }
        if (j == nres) { rlo[nres] = lo; rhi[nres] = hi; nres++; }
    }
    for (j = 0; j < nres; j++)
        for (k = j + 1; k < nres; k++)
            if (rlo[k] <= rhi[j] && rhi[k] >= rlo[j]) {
                if (rlo[k] < rlo[j]) rlo[j] = rlo[k];
                if (rhi[k] > rhi[j]) rhi[j] = rhi[k];
                rlo[k] = rlo[--nres]; rhi[k] = rhi[nres]; k = j;
            }
    for (j = 0; j < nres; j++) {
        D3DDDI_RESERVEGPUVIRTUALADDRESS rv = { 0 };
        NTSTATUS s;
        rv.hPagingQueue = pq->hPagingQueue;
        rv.BaseAddress = rlo[j];
        rv.Size = rhi[j] - rlo[j];
        rv.ReservationType = D3DDDIGPUVIRTUALADDRESS_RESERVE_NO_ACCESS;
        s = KMT(ReserveGpuVirtualAddress, &rv);
        if (s < 0) { rv.hPagingQueue = hAdapter; s = KMT(ReserveGpuVirtualAddress, &rv); }
        if (s < 0) { printf("reserve %010llx-%010llx: %08lx\n", rlo[j], rhi[j], (unsigned long)s); return 0; }
    }
    for (i = 0; i < count; i++) {
        RP_REGION *r = (RP_REGION *)p;
        MW_TEST_ALLOCATION priv = { MW_TEST_ALLOCATION_MAGIC, r->Len };
        D3DDDI_ALLOCATIONINFO2 ai = { 0 };
        D3DKMT_CREATEALLOCATION ca = { 0 };
        D3DDDI_MAPGPUVIRTUALADDRESS map = { 0 };
        D3DKMT_LOCK2 lk = { 0 };
        D3DKMT_UNLOCK2 ul = { 0 };
        NTSTATUS s;
        p += sizeof(*r);
        ai.pPrivateDriverData = &priv;
        ai.PrivateDriverDataSize = sizeof(priv);
        ca.hDevice = hDevice;
        ca.NumAllocations = 1;
        ca.pAllocationInfo2 = &ai;
        if ((s = KMT(CreateAllocation, &ca)) < 0) { printf("region %u: CreateAllocation %08lx\n", i, s); return 0; }
        alloc[i] = ai.hAllocation;
        prio[i] = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
        g_Reg[i].Va = r->Va; g_Reg[i].Len = r->Len; g_Reg[i].Alloc = ai.hAllocation;
        map.hPagingQueue = pq->hPagingQueue;
        map.BaseAddress = r->Va;
        map.hAllocation = ai.hAllocation;
        map.SizeInPages = r->Len / 4096;
        map.Protection.Write = 1;
        if ((s = KMT(MapGpuVirtualAddress, &map)) < 0 || map.VirtualAddress != r->Va) {
            printf("region %u: MapGpuVirtualAddress %llx: %08lx (got %llx)\n", i, r->Va, s, map.VirtualAddress); return 0;
        }
        if (map.PagingFenceValue > fenceWanted) fenceWanted = map.PagingFenceValue;
        lk.hDevice = hDevice;
        lk.hAllocation = ai.hAllocation;
        if ((s = KMT(Lock2, &lk)) < 0) { printf("region %u: Lock2 %08lx\n", i, s); return 0; }
        if (r->Flags & 1) memset(lk.pData, 0, r->Len);
        else if (r->Flags & 2) memset(lk.pData, (r->Flags >> 8) & 0xFF, r->Len);
        else { memcpy(lk.pData, p, r->Len); p += r->Len; }
        ul.hDevice = hDevice;
        ul.hAllocation = ai.hAllocation;
        KMT(Unlock2, &ul);
    }
    g_NReg = count;
    {
        D3DDDI_MAKERESIDENT res = { 0 };
        NTSTATUS s;
        res.hPagingQueue = pq->hPagingQueue;
        res.NumAllocations = count;
        res.AllocationList = alloc;
        res.PriorityList = prio;
        if ((s = KMT(MakeResident, &res)) < 0) { printf("MakeResident %08lx\n", s); return 0; }
        if (res.PagingFenceValue > fenceWanted) fenceWanted = res.PagingFenceValue;
        if (!WaitFence(pq, fenceWanted)) return 0;
    }
    printf("job: all %u regions mapped and resident\n", count);
    return 1;
}

static int Submit(D3DKMT_HANDLE hDevice, unsigned type, const void *stat, unsigned statSize, const void *cmd, unsigned cmdSize)
{
    static MW_CONTEXT_DESC desc;
    static MW_SUBMIT job;
    static D3DKMT_HANDLE so;
    static volatile UINT64 *fence;
    static UINT64 value;
    D3DKMT_SUBMITCOMMAND sub = { 0 };
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 sig = { 0 };
    int ms;

    if (cmdSize > MW_JOB_MAX_CMD || statSize > MW_CTX_MAX_STATIC) return 0;
    if (!g_Ctx[type]) {
        D3DKMT_CREATECONTEXTVIRTUAL ctx = { 0 };
        memset(&desc, 0, sizeof(desc));
        desc.Magic = MW_CONTEXT_MAGIC;
        desc.Type = type;
        desc.StaticSize = statSize;
        memcpy(desc.Static, stat, statSize);
        ctx.hDevice = hDevice;
        ctx.NodeOrdinal = 0;
        ctx.EngineAffinity = 1;
        ctx.ClientHint = D3DKMT_CLIENTHINT_DX11;
        ctx.pPrivateDriverData = &desc;
        ctx.PrivateDriverDataSize = sizeof(desc);
        CHECK("D3DKMTCreateContextVirtual", KMT(CreateContextVirtual, &ctx));
        g_Ctx[type] = ctx.hContext;
    }
    if (!so) {
        D3DKMT_CREATESYNCHRONIZATIONOBJECT2 c = { 0 };
        c.hDevice = hDevice;
        c.Info.Type = D3DDDI_MONITORED_FENCE;
        CHECK("D3DKMTCreateSyncObject2", Kmt2("CreateSynchronizationObject", "CreateSynchronizationObject2", &c));
        so = c.hSyncObject;
        fence = (volatile UINT64 *)c.Info.MonitoredFence.FenceValueCPUVirtualAddress;
    }
    memset(&job, 0, sizeof(job));
    job.Magic = MW_JOB_MAGIC;
    job.CmdSize = cmdSize;
    memcpy(job.Cmd, cmd, cmdSize);
    sub.Commands = g_Reg[0].Va;
    sub.CommandLength = 64;
    sub.BroadcastContextCount = 1;
    sub.BroadcastContext[0] = g_Ctx[type];
    sub.pPrivateDriverData = &job;
    sub.PrivateDriverDataSize = sizeof(job);
    CHECK("D3DKMTSubmitCommand", KMT(SubmitCommand, &sub));
    value++;
    sig.ObjectCount = 1;
    sig.ObjectHandleArray = &so;
    sig.BroadcastContextCount = 1;
    sig.BroadcastContextArray = &g_Ctx[type];
    sig.MonitoredFenceValueArray = &value;
    CHECK("D3DKMTSignalFromGpu2", KMT(SignalSynchronizationObjectFromGpu2, &sig));
    for (ms = 0; ms < 5000 && *fence < value; ms += 10) Sleep(10);
    printf("job: fence %llu (wanted %llu) after %d ms\n", (unsigned long long)*fence, (unsigned long long)value, ms);
    return *fence >= value;
}

static int RunRender(D3DKMT_HANDLE hAdapter, D3DKMT_HANDLE hDevice, unsigned char *b)
{
    unsigned statSize = ((unsigned *)b)[0], ta = ((unsigned *)b)[1], d3 = ((unsigned *)b)[2], pr = ((unsigned *)b)[3];
    unsigned char *stat = b + 16, *cmds = stat + PAD8(statSize), *pc = cmds;
    static unsigned char job[MW_JOB_MAX_CMD];
    MW_RENDER_JOB *rj = (MW_RENDER_JOB *)job;
    RP_FL *fl;
    RP_HWRT *hw;
    MW_ESC_FREELIST ef[2];
    MW_ESC_HWRT eh;
    unsigned i;

    if (sizeof(*rj) + ta + d3 + pr > sizeof(job)) { printf("render job too big\n"); return 0; }
    memcpy(job + sizeof(*rj), pc, ta); pc += PAD8(ta);
    memcpy(job + sizeof(*rj) + ta, pc, d3); pc += PAD8(d3);
    memcpy(job + sizeof(*rj) + ta + d3, pc, pr); pc += PAD8(pr);
    fl = (RP_FL *)pc;
    hw = (RP_HWRT *)(fl + 2);
    for (i = 0; i < 2; i++) {
        unsigned j = i == 0 ? 1 : 0;
        memset(&ef[j], 0, sizeof(ef[j]));
        ef[j].Hdr.Magic = MW_ESCAPE_MAGIC;
        ef[j].Hdr.Op = MW_ESC_CREATE_FREELIST;
        ef[j].StateVa = fl[j].StateVa;
        ef[j].StateCpu = (unsigned long long)(ULONG_PTR)CpuOf(hDevice, fl[j].StateVa);
        ef[j].BufSize = fl[j].BufSize;
        ef[j].MaxPages = fl[j].Max; ef[j].InitPages = fl[j].Init; ef[j].GrowPages = fl[j].Grow; ef[j].GrowThreshold = fl[j].Thr;
        if (!ef[j].StateCpu || !MwEscape(hAdapter, hDevice, &ef[j], sizeof(ef[j]))) return 0;
        printf("free list %s: state %llx, %u/%u pages -> fw %08x\n", j ? "global" : "local", fl[j].StateVa, fl[j].Init,
               fl[j].Max, ef[j].FwAddr);
    }
    memset(&eh, 0, sizeof(eh));
    eh.Hdr.Magic = MW_ESCAPE_MAGIC;
    eh.Hdr.Op = MW_ESC_CREATE_HWRT;
    eh.TailPtrsVa = hw->TailPtrs; eh.VHeapTableVa = hw->VHeap; eh.PPPMultiSampleCtl = hw->MsCtl;
    eh.MListsVa = hw->MLists; eh.PMStatesVa = hw->PMStates; eh.PMSecureStatesVa = hw->PMSecure;
    eh.PMStatesCpu = (unsigned long long)(ULONG_PTR)CpuOf(hDevice, hw->PMStates);
    eh.LocalFwAddr = ef[0].FwAddr; eh.LocalMaxPages = ef[0].MaxPages;
    eh.GlobalFwAddr = ef[1].FwAddr; eh.GlobalMaxPages = ef[1].MaxPages;
    eh.ISPMergeLowerX = hw->u[0]; eh.ISPMergeLowerY = hw->u[1]; eh.ISPMergeScaleX = hw->u[2]; eh.ISPMergeScaleY = hw->u[3];
    eh.ISPMergeUpperX = hw->u[4]; eh.ISPMergeUpperY = hw->u[5]; eh.PPPScreen = hw->u[6]; eh.RgnStride = hw->u[7];
    eh.TEAA = hw->u[8]; eh.TEMTILE1 = hw->u[9]; eh.TEMTILE2 = hw->u[10]; eh.TEScreen = hw->u[11];
    eh.TPCSize = hw->u[12]; eh.TPCStride = hw->u[13]; eh.MaxRTs = hw->u[14];
    if (!eh.PMStatesCpu || !MwEscape(hAdapter, hDevice, &eh, sizeof(eh))) return 0;
    printf("HWRT data %08x / %08x\n", eh.FwAddr[0], eh.FwAddr[1]);
    rj->HwrtFwAddr = eh.FwAddr[0];
    rj->TaSize = ta; rj->D3Size = d3; rj->PrSize = pr;
    return Submit(hDevice, MW_CTX_RENDER, stat, statSize, job, (unsigned)sizeof(*rj) + ta + d3 + pr);
}

static int RunJob(D3DKMT_HANDLE hAdapter, D3DKMT_HANDLE hDevice, const D3DKMT_CREATEPAGINGQUEUE *pq, const char *path)
{
    FILE *f = NULL;
    long len;
    unsigned char *img, *expect, *p;
    unsigned checkLen, count, i, bad = 0;
    unsigned long long checkVa;

    if (fopen_s(&f, path, "rb") || !f) { printf("can't open %s\n", path); return 1; }
    fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
    img = (unsigned char *)malloc(len);
    if (!img || fread(img, 1, len, f) != (size_t)len) { printf("can't read %s\n", path); return 1; }
    fclose(f);
    if (((unsigned *)img)[0] != 0x424A574Du) { printf("not a job pack\n"); return 1; }

    if (((unsigned *)img)[1] == 3) {
        RP_HDR3 *h = (RP_HDR3 *)img;
        unsigned char *jobs, *q;
        checkLen = h->CheckLen; checkVa = h->CheckVa; count = h->Count;
        expect = img + sizeof(*h);
        jobs = expect + PAD8(checkLen);
        for (q = jobs, i = 0; i < h->JobCount; i++) q += 8 + PAD8(((unsigned *)q)[1]);
        printf("job pack v3: %u jobs, %u regions, output at %llx (%u bytes checked)\n", h->JobCount, count, checkVa, checkLen);
        if (!MapRegions(hAdapter, hDevice, pq, q, count)) return 1;
        ShowChanges(hDevice, NULL);
        for (q = jobs, i = 0; i < h->JobCount; i++) {
            unsigned type = ((unsigned *)q)[0], size = ((unsigned *)q)[1];
            unsigned char *b = q + 8;
            int ok = 0;
            printf("job %u: type %u\n", i, type);
            if (type == 0) {
                unsigned long long va = *(unsigned long long *)b;
                unsigned n = ((unsigned *)b)[2];
                unsigned char *dst = CpuOf(hDevice, va);
                if (dst) { memcpy(dst, b + 16, n); ok = 1; printf("upload %u bytes at %llx\n", n, va); }
                ShowChanges(hDevice, NULL);
                q += 8 + PAD8(size);
                if (!ok) return 1;
                continue;
            }
            if (type == 1) ok = Submit(hDevice, MW_CTX_COMPUTE, b + 8, ((unsigned *)b)[0], b + 8 + PAD8(((unsigned *)b)[0]), ((unsigned *)b)[1]);
            else if (type == 2) ok = Submit(hDevice, MW_CTX_TRANSFER, NULL, 0, b + 8, ((unsigned *)b)[1]);
            else if (type == 3) ok = RunRender(hAdapter, hDevice, b);
            ShowChanges(hDevice, "after job");
            if (!ok) { printf("job %u failed\n", i); return 1; }
            q += 8 + PAD8(size);
        }
    } else {
        RP_HDR *h = (RP_HDR *)img;
        unsigned char *cmd, *stat;
        if (h->CmdSize > MW_JOB_MAX_CMD || h->StaticSize > MW_CTX_MAX_STATIC) { printf("not a job pack\n"); return 1; }
        checkLen = h->CheckLen; checkVa = h->CheckVa; count = h->Count;
        expect = img + (h->Version == 1 ? 32 : sizeof(*h));
        cmd = expect + PAD8(checkLen);
        stat = cmd + PAD8(h->CmdSize);
        p = stat + PAD8(h->StaticSize);
        printf("job: type %u, %u regions, command %u bytes, static state %u bytes, output at %llx (%u bytes checked)\n",
               h->Version == 1 ? 1 : h->Type, count, h->CmdSize, h->StaticSize, checkVa, checkLen);
        if (!MapRegions(hAdapter, hDevice, pq, p, count)) return 1;
        if (!Submit(hDevice, h->Version == 1 || h->Type == 1 ? MW_CTX_COMPUTE : MW_CTX_TRANSFER, stat, h->StaticSize,
                    cmd, h->CmdSize)) return 1;
    }

    for (i = 0; i < g_NReg; i++) {
        if (checkVa >= g_Reg[i].Va && checkVa < g_Reg[i].Va + g_Reg[i].Len) {
            D3DKMT_LOCK2 lk = { 0 };
            D3DKMT_UNLOCK2 ul = { 0 };
            const unsigned *o, *e = (const unsigned *)expect;
            unsigned k, n = checkLen / 4, shown = 0;
            lk.hDevice = hDevice;
            lk.hAllocation = g_Reg[i].Alloc;
            CHECK("D3DKMTLock2 output", KMT(Lock2, &lk));
            o = (const unsigned *)((unsigned char *)lk.pData + (checkVa - g_Reg[i].Va));
            for (k = 0; k < n; k++) {
                if (o[k] != e[k]) { if (shown++ < 4) printf("  word %u: %08x, expected %08x\n", k, o[k], e[k]); bad++; }
            }
            printf("job: output %08x %08x %08x %08x, expected %08x %08x %08x %08x; %u of %u words differ: %s\n", o[0],
                   o[1], o[2], o[3], e[0], e[1], e[2], e[3], bad, n, bad ? "MISMATCH" : "MATCH");
            if (n >= 64 * 64) {
                unsigned y, x;
                for (y = 0; y < 64; y += 8) {
                    char line[33];
                    for (x = 0; x < 64; x += 2) line[x / 2] = o[y * 64 + x] == e[(64 * 64) / 2 + 32] ? '#' : (o[y * 64 + x] == e[0] ? '.' : '?');
                    line[32] = 0;
                    printf("  %s\n", line);
                }
            }
            ul.hDevice = hDevice;
            ul.hAllocation = g_Reg[i].Alloc;
            KMT(Unlock2, &ul);
            return bad ? 2 : 0;
        }
    }
    printf("no output region\n");
    return 1;
}

static int Info(D3DKMT_HANDLE hAdapter)
{
    D3DKMT_QUERYADAPTERINFO q = { 0 };
    q.hAdapter = hAdapter;
    for (UINT n = 0; n < 4; n++)
    {
        D3DKMT_NODEMETADATA nm = { 0 };
        nm.NodeOrdinalAndAdapterIndex = n;
        q.Type = KMTQAITYPE_NODEMETADATA; q.pPrivateDriverData = &nm; q.PrivateDriverDataSize = sizeof(nm);
        if (KMT(QueryAdapterInfo, &q) < 0) break;
        printf("node %u: engine type %d, \"%ls\"\n", n, nm.NodeData.EngineType, nm.NodeData.FriendlyName);
    }
    D3DKMT_ADAPTER_PERFDATACAPS caps = { 0 };
    q.Type = KMTQAITYPE_ADAPTERPERFDATA_CAPS; q.pPrivateDriverData = &caps; q.PrivateDriverDataSize = sizeof(caps);
    NTSTATUS s = KMT(QueryAdapterInfo, &q);
    printf("perf caps (%08lx): temperature max %lu, warning %lu (tenths of a degree C)\n", (unsigned long)s,
           caps.TemperatureMax, caps.TemperatureWarning);
    for (int i = 0; i < 3; i++)
    {
        D3DKMT_ADAPTER_PERFDATA pd = { 0 };
        q.Type = KMTQAITYPE_ADAPTERPERFDATA; q.pPrivateDriverData = &pd; q.PrivateDriverDataSize = sizeof(pd);
        s = KMT(QueryAdapterInfo, &q);
        printf("perf data (%08lx): temperature %lu.%lu C\n", (unsigned long)s, pd.Temperature / 10, pd.Temperature % 10);
        Sleep(1000);
    }
    return 0;
}

int main(int argc, char **argv)
{
    D3DKMT_HANDLE hAdapter;
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("kmttest\n");
    g_W32u = LoadLibraryW(L"win32u.dll");
    if (!g_W32u) printf("win32u.dll: error %lu\n", GetLastError());
    g_Gdi = LoadLibraryW(L"gdi32.dll");
    if (!g_Gdi) printf("gdi32.dll: error %lu\n", GetLastError());
    hAdapter = FindAdapter();
    D3DKMT_CREATEDEVICE dev = { 0 };
    D3DKMT_CREATEPAGINGQUEUE pq = { 0 };
    MW_TEST_ALLOCATION priv = { MW_TEST_ALLOCATION_MAGIC, 64 * 1024 };
    D3DDDI_ALLOCATIONINFO2 ai = { 0 };
    D3DKMT_CREATEALLOCATION ca = { 0 };
    D3DDDI_MAPGPUVIRTUALADDRESS map = { 0 };
    D3DDDI_MAKERESIDENT res = { 0 };
    UINT priority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
    NTSTATUS s;

    if (!hAdapter) { printf("no PowerVR adapter\n"); return 1; }
    if (argc >= 2 && strcmp(argv[1], "info") == 0) return Info(hAdapter);
    dev.hAdapter = hAdapter;
    CHECK("D3DKMTCreateDevice", KMT(CreateDevice, &dev));
    pq.hDevice = dev.hDevice;
    pq.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
    CHECK("D3DKMTCreatePagingQueue", KMT(CreatePagingQueue, &pq));
    if (argc >= 3 && strcmp(argv[1], "job") == 0) return RunJob(hAdapter, dev.hDevice, &pq, argv[2]);

    ai.pPrivateDriverData = &priv;
    ai.PrivateDriverDataSize = sizeof(priv);
    ca.hDevice = dev.hDevice;
    ca.NumAllocations = 1;
    ca.pAllocationInfo2 = &ai;
    CHECK("D3DKMTCreateAllocation2", KMT(CreateAllocation, &ca));
    printf("allocation %08x\n", ai.hAllocation);

    map.hPagingQueue = pq.hPagingQueue;
    map.hAllocation = ai.hAllocation;
    map.SizeInPages = priv.SizeBytes / 4096;
    map.Protection.Write = 1;
    s = KMT(MapGpuVirtualAddress, &map);
    printf("%-28s %08lx  GPU VA %llx, fence %llu\n", "D3DKMTMapGpuVirtualAddress", (unsigned long)s,
           (unsigned long long)map.VirtualAddress, (unsigned long long)map.PagingFenceValue);
    if (s < 0) return 1;

    res.hPagingQueue = pq.hPagingQueue;
    res.NumAllocations = 1;
    res.AllocationList = &ai.hAllocation;
    res.PriorityList = &priority;
    s = KMT(MakeResident, &res);
    printf("%-28s %08lx  fence %llu\n", "D3DKMTMakeResident", (unsigned long)s, (unsigned long long)res.PagingFenceValue);
    if (s < 0) return 1;

    WaitFence(&pq, map.PagingFenceValue > res.PagingFenceValue ? map.PagingFenceValue : res.PagingFenceValue);
    printf("mapped: 64 KiB buffer at GPU VA %llx\n", (unsigned long long)map.VirtualAddress);

    if (argc >= 2 && strcmp(argv[1], "memtype") == 0) {
        D3DKMT_LOCK2 lock = { 0 };
        MEMORY_BASIC_INFORMATION mi = { 0 };
        LARGE_INTEGER f, t0, t1;
        volatile UINT64 *p[2], sum = 0;
        lock.hDevice = dev.hDevice;
        lock.hAllocation = ai.hAllocation;
        CHECK("D3DKMTLock2", KMT(Lock2, &lock));
        p[0] = (volatile UINT64 *)lock.pData;
        p[1] = (volatile UINT64 *)VirtualAlloc(NULL, 65536, MEM_COMMIT, PAGE_READWRITE);
        VirtualQuery(lock.pData, &mi, sizeof(mi));
        printf("protection %lx (400 = write combine), type %lx\n", mi.Protect, mi.Type);
        QueryPerformanceFrequency(&f);
        for (int k = 0; k < 2; k++) {
            memset((void *)p[k], 1, 65536);
            QueryPerformanceCounter(&t0);
            for (int n = 0; n < 100; n++) for (int i = 0; i < 8192; i++) sum += p[k][i];
            QueryPerformanceCounter(&t1);
            printf("%s: %.0f MB/s read\n", k ? "normal memory" : "allocation", 6.5536 * f.QuadPart / (double)(t1.QuadPart - t0.QuadPart));
        }
        return sum == 0;
    }

    {
        D3DKMT_CREATECONTEXTVIRTUAL ctx = { 0 };
        D3DKMT_CREATESYNCHRONIZATIONOBJECT2 so = { 0 };
        D3DKMT_SUBMITCOMMAND sub = { 0 };
        D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 sig = { 0 };
        volatile UINT64 *fence;
        UINT64 value;
        int ms, k;

        ctx.hDevice = dev.hDevice;
        ctx.NodeOrdinal = 0;
        ctx.EngineAffinity = 1;
        ctx.ClientHint = D3DKMT_CLIENTHINT_DX11;
        CHECK("D3DKMTCreateContextVirtual", KMT(CreateContextVirtual, &ctx));
        so.hDevice = dev.hDevice;
        so.Info.Type = D3DDDI_MONITORED_FENCE;
        so.Info.MonitoredFence.InitialFenceValue = 0;
        CHECK("D3DKMTCreateSyncObject2", Kmt2("CreateSynchronizationObject", "CreateSynchronizationObject2", &so));
        fence = (volatile UINT64 *)so.Info.MonitoredFence.FenceValueCPUVirtualAddress;

        if (argc >= 4 && strcmp(argv[1], "tick") == 0) {
            DWORD period = (DWORD)atoi(argv[2]), len = (DWORD)atoi(argv[3]) * 1000, t0 = GetTickCount();
            unsigned n = 0;
            while (GetTickCount() - t0 < len) {
                sub.Commands = map.VirtualAddress;
                sub.CommandLength = 64;
                sub.BroadcastContextCount = 1;
                sub.BroadcastContext[0] = ctx.hContext;
                s = KMT(SubmitCommand, &sub);
                if (s < 0) { printf("tick %u: %08lx (GPU reset?)\n", n, (unsigned long)s); return 1; }
                n++;
                Sleep(period);
            }
            printf("%u empty jobs\n", n);
            return 0;
        }
        for (k = 1; k <= 3; k++) {
            sub.Commands = map.VirtualAddress;
            sub.CommandLength = 64;
            sub.BroadcastContextCount = 1;
            sub.BroadcastContext[0] = ctx.hContext;
            CHECK("D3DKMTSubmitCommand", KMT(SubmitCommand, &sub));
            sig.ObjectCount = 1;
            sig.ObjectHandleArray = &so.hSyncObject;
            sig.BroadcastContextCount = 1;
            sig.BroadcastContextArray = &ctx.hContext;
            value = (UINT64)k;
            sig.MonitoredFenceValueArray = &value;
            CHECK("D3DKMTSignalFromGpu2", KMT(SignalSynchronizationObjectFromGpu2, &sig));
            for (ms = 0; ms < 5000 && *fence < (UINT64)k; ms += 10) Sleep(10);
            printf("submission %d: fence %llu (wanted %d) after %d ms\n", k, (unsigned long long)*fence, k, ms);
        }
    }
    printf("done\n");
    return 0;
}
