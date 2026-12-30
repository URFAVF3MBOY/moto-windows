// SPDX-License-Identifier: MIT
#include "CosKmd.h"
#include "MwLog.h"
#include "CosKmdAdapter.h"
#include "CosKmdAllocation.h"
#include "CosKmdContext.h"
#include "MwPresent.h"
#include "MwGpuHw.h"
#include "MwUapi.h"

static void MwScanSetAddress(ULONG pa);

enum { MW_DWM_BUFFERS = 3, MW_BUFFERS = 8 };

struct MwDisplay
{
    static bool             s_enabled;
    static bool             s_active;
    static CosKmAdapter    *s_adapter;
    static DXGK_DISPLAY_INFORMATION s_post;
    static PUCHAR           s_fb;
    static D3DKMDT_VIDPN_PRESENT_PATH_ROTATION s_rotation;
    static UINT             s_srcWidth, s_srcHeight;
    static bool             s_visible, s_committed;
    static bool             s_vsyncOn;
    static volatile LONG    s_rate;
    static volatile LONG64  s_pending;
    static volatile LONG64  s_shown;
    static volatile LONG64  s_flipAddr;
    static volatile LONG    s_unreported;
    static volatile ULONG   s_flipSegment;
    static CosKmdAllocation *volatile s_pendingAlloc;
    static KEVENT           s_wake;
    static PETHREAD         s_thread;
    static volatile LONG    s_stop;
    static KTIMER           s_timer;
    static KDPC             s_timerDpc;
    static KDPC             s_flipDpc;
    static FAST_MUTEX       s_copyLock;
    static volatile LONG64  s_flipQpc, s_tickQpc;
    static volatile LONG    s_frames;
    static DXGKARGCB_NOTIFY_INTERRUPT_DATA s_vsyncData;
    static DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 s_vsyncPlane;
    static volatile ULONG   s_planeFlags;
    static volatile LONG    s_planeFlips;

    static PUCHAR           s_fbs[MW_BUFFERS];
    static ULONG            s_fbPa[MW_BUFFERS];
    static volatile LONG    s_front;
    static volatile LONG    s_ready;
    static volatile LONG    s_next;
    static volatile LONG    s_reportSwap;
    static LONG64           s_nextFlip;
    static LONG64           s_nextPa, s_nextValue, s_nextSince;
    static volatile LONG    s_early;
    static volatile LONG    s_second;
    static LONG             s_secondBuffer;
    static LONG64           s_secondFlip, s_secondPa, s_secondValue;
    static bool Promote();
    static LONG             s_users[MW_BUFFERS];
    static ULONG            s_used[MW_BUFFERS], s_useSeq;
    static KSPIN_LOCK       s_useLock;
    static bool ShowDirect(CosKmdAllocation *alloc, LONG64 flip);
    static KEVENT           s_scanWake, s_swapped;
    static PETHREAD         s_scanThread;
    static volatile LONG    s_scanOn;
    static KDPC             s_scanDpc;
    static void ScanThread(PVOID);
    static void ScanInit();
    static void SwapNow();
    static bool TwoBuffers() { return s_scanOn && s_fbs[1]; }

    static UINT Width() { return s_post.Width; }
    static UINT Height() { return s_post.Height; }

    static NTSTATUS Start(CosKmAdapter *a, ULONG *sources, ULONG *children);
    static void Stop();
    static void CopyThread(PVOID);
    static void TimerDpc(PKDPC, PVOID, PVOID, PVOID);
    static void FlipDpc(PKDPC, PVOID, PVOID, PVOID);
    static BOOLEAN NotifyVsync(PVOID);
    static void Show(LONG64 addr, CosKmdAllocation *alloc);
    static PUCHAR MapAllocation(CosKmdAllocation *al, HANDLE context, ULONG64 va, PMDL *mdl, UINT *pitch, UINT *w, UINT *h);
    static void RunPresent(const MW_PRESENT_OP *op);
    static NTSTATUS AddSourceMode(const DXGK_VIDPN_INTERFACE *vi, D3DKMDT_HVIDPN hVidPn, D3DDDI_VIDEO_PRESENT_SOURCE_ID src, bool rotated);
    static NTSTATUS AddTargetMode(const DXGK_VIDPN_INTERFACE *vi, D3DKMDT_HVIDPN hVidPn, D3DDDI_VIDEO_PRESENT_TARGET_ID tgt);
};

bool             MwDisplay::s_enabled;
bool             MwDisplay::s_active;
CosKmAdapter    *MwDisplay::s_adapter;
DXGK_DISPLAY_INFORMATION MwDisplay::s_post;
PUCHAR           MwDisplay::s_fb;
PUCHAR           MwDisplay::s_fbs[MW_BUFFERS];
ULONG            MwDisplay::s_fbPa[MW_BUFFERS];
volatile LONG    MwDisplay::s_front;
volatile LONG    MwDisplay::s_ready;
volatile LONG    MwDisplay::s_next;
volatile LONG    MwDisplay::s_reportSwap;
LONG64           MwDisplay::s_nextFlip;
LONG64           MwDisplay::s_nextPa, MwDisplay::s_nextValue, MwDisplay::s_nextSince;
volatile LONG    MwDisplay::s_early, MwDisplay::s_second;
LONG             MwDisplay::s_secondBuffer;
LONG64           MwDisplay::s_secondFlip, MwDisplay::s_secondPa, MwDisplay::s_secondValue;
LONG             MwDisplay::s_users[MW_BUFFERS];
ULONG            MwDisplay::s_used[MW_BUFFERS], MwDisplay::s_useSeq;
KSPIN_LOCK       MwDisplay::s_useLock;
KEVENT           MwDisplay::s_scanWake;
KEVENT           MwDisplay::s_swapped;
PETHREAD         MwDisplay::s_scanThread;
volatile LONG    MwDisplay::s_scanOn;
KDPC             MwDisplay::s_scanDpc;
D3DKMDT_VIDPN_PRESENT_PATH_ROTATION MwDisplay::s_rotation = D3DKMDT_VPPR_IDENTITY;
UINT             MwDisplay::s_srcWidth, MwDisplay::s_srcHeight;
bool             MwDisplay::s_visible = true, MwDisplay::s_committed;
bool             MwDisplay::s_vsyncOn;
volatile LONG    MwDisplay::s_rate = 60;
volatile LONG64  MwDisplay::s_flipAddr;
volatile LONG    MwDisplay::s_unreported;
volatile ULONG   MwDisplay::s_flipSegment;
volatile LONG64  MwDisplay::s_pending;
volatile LONG64  MwDisplay::s_shown;
CosKmdAllocation *volatile MwDisplay::s_pendingAlloc;
KEVENT           MwDisplay::s_wake;
PETHREAD         MwDisplay::s_thread;
volatile LONG    MwDisplay::s_stop;
KTIMER           MwDisplay::s_timer;
KDPC             MwDisplay::s_timerDpc;
KDPC             MwDisplay::s_flipDpc;
FAST_MUTEX       MwDisplay::s_copyLock;
volatile LONG64  MwDisplay::s_flipQpc, MwDisplay::s_tickQpc;
volatile LONG    MwDisplay::s_frames;
DXGKARGCB_NOTIFY_INTERRUPT_DATA MwDisplay::s_vsyncData;
DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 MwDisplay::s_vsyncPlane;
volatile ULONG   MwDisplay::s_planeFlags;
volatile LONG    MwDisplay::s_planeFlips;

enum { MW_BANDS = 4 };
static struct {
    KEVENT   Go[MW_BANDS], Done;
    PETHREAD Thread[MW_BANDS];
    volatile LONG Left, Exit;
    PUCHAR   Dst; const UCHAR *Src;
    SIZE_T   DstPitch, SrcPitch, Bytes;
    UINT     Rows, Bands;
} s_band;

static void MwBandCopy(UINT i)
{
    for (UINT y = s_band.Rows * i / s_band.Bands, e = s_band.Rows * (i + 1) / s_band.Bands; y < e; y++)
        RtlCopyMemory(s_band.Dst + y * s_band.DstPitch, s_band.Src + y * s_band.SrcPitch, s_band.Bytes);
}
static void MwBandThread(PVOID ctx)
{
    UINT i = (UINT)(ULONG_PTR)ctx;
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY + 2);
    for (;;) {
        KeWaitForSingleObject(&s_band.Go[i], Executive, KernelMode, FALSE, NULL);
        if (s_band.Exit) break;
        MwBandCopy(i);
        if (!InterlockedDecrement(&s_band.Left)) KeSetEvent(&s_band.Done, 2, FALSE);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}
static void MwBandStart()
{
    RtlZeroMemory(&s_band, sizeof(s_band));
    KeInitializeEvent(&s_band.Done, SynchronizationEvent, FALSE);
    s_band.Bands = 1;
    for (UINT i = 1; i < MW_BANDS; i++) {
        HANDLE h;
        KeInitializeEvent(&s_band.Go[i], SynchronizationEvent, FALSE);
        if (!NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, MwBandThread, (PVOID)(ULONG_PTR)i))) break;
        ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&s_band.Thread[i], NULL);
        ZwClose(h);
    }
}
static void MwBandStop()
{
    InterlockedExchange(&s_band.Exit, 1);
    for (UINT i = 1; i < MW_BANDS; i++) {
        if (!s_band.Thread[i]) continue;
        KeSetEvent(&s_band.Go[i], 0, FALSE);
        KeWaitForSingleObject(s_band.Thread[i], Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(s_band.Thread[i]);
        s_band.Thread[i] = NULL;
    }
}
static void MwCopyRows(PUCHAR dst, SIZE_T dstPitch, const UCHAR *src, SIZE_T srcPitch, SIZE_T bytes, UINT rows)
{
    UINT n = 1;
    if (!(g_MwFlags & 0x10)) while (n < MW_BANDS && s_band.Thread[n]) n++;
    s_band.Dst = dst; s_band.DstPitch = dstPitch; s_band.Src = src; s_band.SrcPitch = srcPitch;
    s_band.Bytes = bytes; s_band.Rows = rows; s_band.Bands = n; s_band.Left = (LONG)n - 1;
    KeMemoryBarrier();
    for (UINT i = 1; i < n; i++) KeSetEvent(&s_band.Go[i], 2, FALSE);
    MwBandCopy(0);
    if (n > 1) KeWaitForSingleObject(&s_band.Done, Executive, KernelMode, FALSE, NULL);
}

static PCALLBACK_OBJECT s_boost;

NTSTATUS MwDisplay::Start(CosKmAdapter *a, ULONG *sources, ULONG *children)
{
    s_adapter = a;
    MwLogModules();
    if (!s_enabled) return STATUS_SUCCESS;

    const DXGKRNL_INTERFACE *dx = a->GetDxgkInterface();
    RtlZeroMemory(&s_post, sizeof(s_post));
    NTSTATUS st = dx->DxgkCbAcquirePostDisplayOwnership(dx->DeviceHandle, &s_post);
    MwLog("gpu: display: POST ownership -> %x, %ux%u pitch %u format %u at %llx, target %u\n", (ULONG)st,
          s_post.Width, s_post.Height, s_post.Pitch, (ULONG)s_post.ColorFormat, (ULONG64)s_post.PhysicAddress.QuadPart,
          s_post.TargetId);
    if (s_post.TargetId == D3DDDI_ID_UNINITIALIZED) s_post.TargetId = 0;
    if (!NT_SUCCESS(st) || s_post.Width == 0 || s_post.Height == 0 || s_post.PhysicAddress.QuadPart == 0) {
        MwLog("gpu: display: no boot framebuffer, staying render-only\n");
        return STATUS_SUCCESS;
    }
    s_fb = (PUCHAR)MmMapIoSpaceEx(s_post.PhysicAddress, (SIZE_T)s_post.Pitch * s_post.Height,
                                  PAGE_READWRITE | PAGE_WRITECOMBINE);
    if (!s_fb) {
        MwLog("gpu: display: framebuffer map failed\n");
        return STATUS_SUCCESS;
    }
    s_srcWidth = s_post.Width;
    s_srcHeight = s_post.Height;

    KeInitializeEvent(&s_wake, SynchronizationEvent, FALSE);
    ExInitializeFastMutex(&s_copyLock);
    KeInitializeDpc(&s_flipDpc, FlipDpc, NULL);
    if (!s_boost) {
        UNICODE_STRING bn = RTL_CONSTANT_STRING(L"\\Callback\\MwBoost");
        OBJECT_ATTRIBUTES bo;
        InitializeObjectAttributes(&bo, &bn, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT | OBJ_KERNEL_HANDLE, NULL, NULL);
        if (!NT_SUCCESS(ExCreateCallback(&s_boost, &bo, TRUE, TRUE))) s_boost = NULL;
    }
    s_stop = 0;
    MwBandStart();
    HANDLE h;
    st = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, CopyThread, NULL);
    if (NT_SUCCESS(st)) {
        ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&s_thread, NULL);
        ZwClose(h);
    }
    KeInitializeDpc(&s_timerDpc, TimerDpc, NULL);
    ScanInit();
    KeInitializeTimerEx(&s_timer, NotificationTimer);
    LARGE_INTEGER due; due.QuadPart = -10LL * 1000 * 16;
    KeSetTimerEx(&s_timer, due, 16, &s_timerDpc);

    s_active = true;
    *sources = 1;
    *children = 1;
    return STATUS_SUCCESS;
}

void MwDisplay::Stop()
{
    if (!s_active) return;
    s_active = false;
    KeCancelTimer(&s_timer);
    KeFlushQueuedDpcs();
    InterlockedExchange(&s_stop, 1);
    KeSetEvent(&s_wake, 0, FALSE);
    if (s_thread) {
        KeWaitForSingleObject(s_thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(s_thread);
        s_thread = NULL;
    }
    MwBandStop();
    if (s_scanThread) {
        KeSetEvent(&s_scanWake, 0, FALSE);
        KeWaitForSingleObject(s_scanThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(s_scanThread);
        s_scanThread = NULL;
    }
    if (s_front) {
        RtlCopyMemory(s_fbs[0], s_fbs[s_front], (SIZE_T)s_post.Pitch * s_post.Height);
        __dsb(_ARM64_BARRIER_SY);
        MwScanSetAddress(s_fbPa[0]);
        s_front = 0; s_fb = s_fbs[0];
    }
}

#define MW_OVL0_PA      0x14002000ull
#define MW_OVL1_2L_PA   0x14004000ull
#define MW_RDMA0_PA     0x14006000ull
#define MW_DSI0_PA      0x14017000ull
#define MW_TWO_BUFFERS  0x40
#define MW_NO_DIRECT    0x80
static volatile ULONG *s_ovl0, *s_ovl, *s_rdma, *s_dsi;

struct MwRate { UINT Hz, Vfp, Every; };
static const MwRate MwRates[] = { { 60, 44, 2 }, { 120, 44, 1 }, { 90, 870, 1 }, { 30, 44, 4 } };
static const MwRate *MwRateOf(LONG hz)
{
    for (int i = 0; i < (int)ARRAYSIZE(MwRates); i++) if (MwRates[i].Hz == (UINT)hz) return &MwRates[i];
    return &MwRates[0];
}
static ULONG MwVfp() { return READ_REGISTER_ULONG(s_dsi + 0x28 / 4) & 0x7FFF; }
static void MwSetVfp(ULONG lines) { WRITE_REGISTER_ULONG(s_dsi + 0x28 / 4, (READ_REGISTER_ULONG(s_dsi + 0x28 / 4) & ~0x7FFFu) | lines); }

static ULONG MwScanLine() { return READ_REGISTER_ULONG(s_rdma + 0x12C / 4) & 0x1FFF; }
static void MwScanSetAddress(ULONG pa) { WRITE_REGISTER_ULONG(s_ovl + 0xF40 / 4, pa); }
static LONG64 MwUs()
{
    LARGE_INTEGER f, t = KeQueryPerformanceCounter(&f);
    return (t.QuadPart / f.QuadPart) * 1000000 + (t.QuadPart % f.QuadPart) * 1000000 / f.QuadPart;
}
static struct MwEv { LONG64 t; ULONG what; LONG a; LONG64 b, c; } s_ev[64];
static volatile LONG s_evN, s_evDump;
static void Ev(ULONG what, LONG a, LONG64 b, LONG64 c)
{
    MwEv *e = &s_ev[(InterlockedIncrement(&s_evN) - 1) & 63];
    e->t = MwUs(); e->what = what; e->a = a; e->b = b; e->c = c;
}
static void EvDump()
{
    static LONG times;
    if (!s_evDump || times >= 6) return;
    times++; s_evDump = 0;
    const LONG n = s_evN; const LONG64 now = MwUs();
    for (LONG i = n > 64 ? n - 64 : 0; i < n; i++) {
        MwEv *e = &s_ev[i & 63];
        MwLog("gpu: display event %7d us %u buffer %d: %lld, %lld\n", (LONG)(e->t - now), e->what, e->a, e->b, e->c);
    }
}
static volatile ULONG *MwMapRegs(ULONG64 pa)
{
    PHYSICAL_ADDRESS p; p.QuadPart = (LONGLONG)pa;
    return (volatile ULONG *)MmMapIoSpaceEx(p, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
}

void MwDisplay::ScanInit()
{
    s_early = 0; s_second = 0; s_nextPa = 0;
    s_front = 0; s_ready = 0; s_scanOn = 0; s_next = 0; s_reportSwap = 0;
    s_fbs[0] = s_fb; s_fbPa[0] = (ULONG)s_post.PhysicAddress.QuadPart;
    KeInitializeEvent(&s_scanWake, SynchronizationEvent, FALSE);
    KeInitializeEvent(&s_swapped, NotificationEvent, TRUE);
    KeInitializeDpc(&s_scanDpc, TimerDpc, &s_scanDpc);
    const SIZE_T size = (SIZE_T)s_post.Pitch * s_post.Height;
    if (s_post.PhysicAddress.QuadPart != 0xFE0D0000 || size != 0x9F6000) return;
    if (!s_ovl) s_ovl = MwMapRegs(MW_OVL1_2L_PA);
    if (!s_rdma) s_rdma = MwMapRegs(MW_RDMA0_PA);
    if (!s_dsi) s_dsi = MwMapRegs(MW_DSI0_PA);
    if (!s_ovl || !s_rdma || !s_dsi) return;
    const ULONG en = READ_REGISTER_ULONG(s_ovl + 0x0C / 4), src = READ_REGISTER_ULONG(s_ovl + 0x2C / 4);
    const ULONG ad = READ_REGISTER_ULONG(s_ovl + 0xF40 / 4);
    if (!(en & 1) || !(en & (1u << 22)) || !(src & 1) || ad != s_fbPa[0]) {
        MwLog("gpu: display: one buffer: OVL1_2L EN %08x SRC_CON %08x address %08x\n", en, src, ad);
        return;
    }
    if (!s_fbs[1]) {
        PHYSICAL_ADDRESS p; p.QuadPart = s_post.PhysicAddress.QuadPart + 2 * (LONGLONG)size;
        s_fbPa[1] = (ULONG)p.QuadPart;
        s_fbs[1] = (PUCHAR)MmMapIoSpaceEx(p, size, PAGE_READWRITE | PAGE_WRITECOMBINE);
    }
    if (!s_fbs[1]) return;
    if (!s_ovl0) s_ovl0 = MwMapRegs(MW_OVL0_PA);
    if (s_ovl0 && !s_fbs[2]) {
        const ULONG on = READ_REGISTER_ULONG(s_ovl0 + 0x2C / 4), at = READ_REGISTER_ULONG(s_ovl0 + 0xF60 / 4);
        const ULONG third = s_fbPa[0] + (ULONG)size;
        if ((on & ~2u) == 0 && at == third && (READ_REGISTER_ULONG(s_ovl0 + 0x0C / 4) & (1u << 22))) {
            PHYSICAL_ADDRESS p; p.QuadPart = third;
            s_fbs[2] = (PUCHAR)MmMapIoSpaceEx(p, size, PAGE_READWRITE | PAGE_WRITECOMBINE);
            if (s_fbs[2]) {
                WRITE_REGISTER_ULONG(s_ovl0 + 0x2C / 4, 0);
                s_fbPa[2] = third;
            }
        }
        MwLog("gpu: display: OVL0 SRC_CON %08x layer 1 at %08x: %s\n", on, at, s_fbs[2] ? "off, three buffers" : "two buffers only");
    }
    if (g_MwDirectFlip && s_fbs[2]) {
        PHYSICAL_ADDRESS lo, hi, none;
        lo.QuadPart = 0; hi.QuadPart = 0xFFFFFFFFLL; none.QuadPart = 0;
        ULONG n = 0;
        for (LONG i = MW_DWM_BUFFERS; i < MW_BUFFERS; i++) {
            if (!s_fbs[i]) {
                s_fbs[i] = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(size, lo, hi, none, MmWriteCombined);
                if (!s_fbs[i]) continue;
                s_fbPa[i] = (ULONG)MmGetPhysicalAddress(s_fbs[i]).QuadPart;
                RtlZeroMemory(s_fbs[i], size);
            }
            n++;
        }
        MwLog("gpu: display: %u buffers for programs' own pictures, the first at %x; OVL1_2L layer 0 CON %08x\n", n, s_fbPa[MW_DWM_BUFFERS],
              READ_REGISTER_ULONG(s_ovl + 0x30 / 4));
    }
    HANDLE h;
    if (NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, ScanThread, NULL))) {
        ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&s_scanThread, NULL);
        ZwClose(h);
    }
}

void MwDisplay::SwapNow()
{
  while (s_ready) {
    MwScanSetAddress(s_fbPa[s_next]);
    s_front = s_next; s_fb = s_fbs[s_front];
    if (InterlockedExchange(&s_reportSwap, 0)) {
        InterlockedExchange64(&s_shown, s_nextFlip);
        InterlockedExchange(&s_unreported, 1);
    }
    if (!Promote()) KeSetEvent(&s_swapped, 0, FALSE);
  }
}

bool MwDisplay::Promote()
{
    KIRQL q;
    KeAcquireSpinLock(&s_useLock, &q);
    const bool more = s_second != 0;
    s_early = 0;
    if (more) {
        s_next = s_secondBuffer; s_nextFlip = s_secondFlip;
        s_nextPa = s_secondPa; s_nextValue = s_secondValue; s_nextSince = MwUs();
        s_second = 0;
        s_reportSwap = 1;
    } else {
        InterlockedExchange(&s_ready, 0);
    }
    KeReleaseSpinLock(&s_useLock, q);
    return more;
}

static bool MwDrawn(LONG64 pa, LONG64 value)
{
    if (!pa) return true;
    ULONG64 v = 0; SIZE_T n = 0; MM_COPY_ADDRESS a;
    a.PhysicalAddress.QuadPart = pa;
    if (!NT_SUCCESS(MmCopyMemory(&v, a, sizeof(v), MM_COPY_MEMORY_PHYSICAL, &n)) || n != sizeof(v)) return true;
    return v >= (ULONG64)value;
}
enum { MW_DRAW_LIMIT = 250000 };
static void MwWaitDrawn(CosKmdAllocation *al)
{
    if (!al || al->m_magic != CosAllocationExchange::kMagic || !al->m_mwWaitPa) return;
    LARGE_INTEGER t; t.QuadPart = -10LL * 300;
    for (const LONG64 end = MwUs() + MW_DRAW_LIMIT; !MwDrawn(al->m_mwWaitPa, al->m_mwWaitValue) && MwUs() < end; )
        KeDelayExecutionThread(KernelMode, FALSE, &t);
}

static volatile PETHREAD s_waitThread;
static LONG64 s_waitPa, s_waitValue;
extern "C" NTSTATUS MwDisplayFlipWait(ULONG64 va, ULONG64 value)
{
    if (!MwDisplay::s_active || !MwDisplay::s_scanOn) return STATUS_NOT_SUPPORTED;
    if ((va & 7) || va >= (ULONG64)MmUserProbeAddress || !MmIsAddressValid((PVOID)va)) return STATUS_INVALID_PARAMETER;
    const LONG64 pa = MmGetPhysicalAddress((PVOID)va).QuadPart;
    if (!pa) return STATUS_INVALID_PARAMETER;
    s_waitThread = NULL;
    s_waitPa = pa; s_waitValue = (LONG64)value;
    KeMemoryBarrier();
    s_waitThread = PsGetCurrentThread();
    return STATUS_SUCCESS;
}
void MwDisplayFlipPresented(CosKmdAllocation *al)
{
    const bool told = s_waitThread == PsGetCurrentThread();
    if (told) s_waitThread = NULL;
    if (!al || al->m_magic != CosAllocationExchange::kMagic) return;
    al->m_mwWaitValue = told ? s_waitValue : 0;
    al->m_mwWaitPa = told ? s_waitPa : 0;
}

void MwDisplay::ScanThread(PVOID)
{
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY + 4);
    PEX_TIMER timer = ExAllocateTimer(NULL, NULL, EX_TIMER_HIGH_RESOLUTION);
    const ULONG height = s_post.Height;
    LONG64 vb = 0, lastTick = 0;
    ULONG held = 0, swaps = 0, late = 0, still = 0, seen = ~0u;
    const ULONG firstVfp = MwVfp();
    while (!s_stop && timer) {
        if (!(g_MwFlags & MW_TWO_BUFFERS)) {
            if (s_ready == 0 && s_scanOn) { InterlockedExchange(&s_scanOn, 0); MwLog("gpu: display: one buffer, timer ticks\n"); }
            if (!s_scanOn) {
                LARGE_INTEGER t; t.QuadPart = -10LL * 1000 * 200;
                KeWaitForSingleObject(&s_scanWake, Executive, KernelMode, FALSE, &t);
                continue;
            }
        } else if (!s_scanOn) {
            still = 0; vb = 0;
            InterlockedExchange(&s_scanOn, 1);
            MwLog("gpu: display: two buffers (%x, %x), swapped between frames; line %u\n", s_fbPa[0], s_fbPa[1], MwScanLine());
        }
        const MwRate *rate = MwRateOf(s_rate);
        if (MwVfp() != rate->Vfp && firstVfp == 44) {
            for (int i = 0; i < 3000; i++) {
                const ULONG l = MwScanLine();
                if (l > 100 && l < height - 600) break;
                KeStallExecutionProcessor(5);
                if (i % 40 == 39) { LARGE_INTEGER t; t.QuadPart = -10LL * 500; KeDelayExecutionThread(KernelMode, FALSE, &t); }
            }
            MwSetVfp(rate->Vfp);
            vb = 0;
            MwLog("gpu: display: %u Hz: %u lines between frames, every %u. frame\n", rate->Hz, MwVfp(), rate->Every);
        }
        const ULONG gapLines = 44 + MwVfp();
        const LONG64 period = (LONG64)(height + gapLines) * 3344 / 1000, gap = (LONG64)gapLines * 3344 / 1000;
        LONG64 now = MwUs();
        ULONG y = MwScanLine();
        still = y == seen && y < height ? still + 1 : 0; seen = y;
        if (still > 50) {
            MwLog("gpu: display: line %u stands still, one buffer\n", y);
            SwapNow();
            InterlockedExchange(&s_scanOn, 0);
            break;
        }
        if (y < height) vb = now + (LONG64)(height - y) * 3344 / 1000;
        else { if (vb < now - 1000000) vb = now; while (vb <= now) vb += period; }
        LONG64 tick = vb;
        while (tick - lastTick < period * rate->Every - period / 3) tick += period;
        const bool idle = !s_vsyncOn && !s_unreported && !s_pending && !s_ready;
        LONG64 target = s_ready ? vb - 1300 : idle ? now + 10000 : tick + 20;
        if (target > now) {
            PVOID o[2] = { timer, &s_scanWake };
            LARGE_INTEGER t; t.QuadPart = -10LL * (target - now);
            if (!idle) ExSetTimer(timer, t.QuadPart, 0, NULL);
            NTSTATUS w = idle ? KeWaitForSingleObject(&s_scanWake, Executive, KernelMode, FALSE, &t)
                              : KeWaitForMultipleObjects(2, o, WaitAny, Executive, KernelMode, FALSE, NULL, NULL);
            if (s_stop) break;
            if (idle || w == STATUS_WAIT_1 || MwUs() < target - 200) continue;
        }
        if (s_ready) {
            const ULONG line = MwScanLine();
            if (line < height) {
                const LONG64 at = MwUs() + (LONG64)(height - line) * 3344 / 1000;
                if (at < vb + 2000) { if (tick == vb) tick = at; vb = at; }
            }
            while (MwScanLine() < height && MwUs() < vb + 1000) YieldProcessor();
            const bool drawn = MwDrawn(s_nextPa, s_nextValue) || MwUs() - s_nextSince > MW_DRAW_LIMIT;
            KIRQL q;
            KeRaiseIrql(DISPATCH_LEVEL, &q);
            now = MwUs();
            if (!drawn) { static LONG64 last; if (last != s_nextValue) { last = s_nextValue; Ev('h', s_next, s_nextFlip, s_nextValue); } }
            bool ok = drawn && MwScanLine() >= height && now < vb + gap - 150;
            if (ok) MwScanSetAddress(s_fbPa[s_next]);
            KeLowerIrql(q);
            if (ok) {
                s_front = s_next; s_fb = s_fbs[s_front];
                Ev('s', s_next, s_nextFlip, s_reportSwap);
                if (InterlockedExchange(&s_reportSwap, 0)) {
                    InterlockedExchange64(&s_shown, s_nextFlip);
                    InterlockedExchange(&s_unreported, 1);
                }
                if (!Promote()) KeSetEvent(&s_swapped, 0, FALSE);
                else if (MwUs() >= tick) { s_early = 1; }
                swaps++;
            } else if (drawn) { late++; Ev('l', (LONG)(now - vb), MwScanLine(), (LONG64)target - vb); }
            else { held++; if (MwUs() >= tick) s_early = 1; }
            if (s_ready && s_early && InterlockedExchange(&s_reportSwap, 0)) {
                Ev('e', s_next, s_nextFlip, s_nextValue);
                InterlockedExchange64(&s_shown, s_nextFlip);
                InterlockedExchange(&s_unreported, 1);
            }
            if (swaps == 1 || (ok && swaps % 1800 == 0))
                MwLog("gpu: display: %u swaps between frames, %u put off by a frame, %u still drawn; OVL address %08x, INTSTA %08x\n", swaps, late, held,
                      READ_REGISTER_ULONG(s_ovl + 0xF40 / 4), READ_REGISTER_ULONG(s_ovl + 0x08 / 4));
        }
        EvDump();
        if (MwUs() >= tick) { lastTick = tick; KeInsertQueueDpc(&s_scanDpc, NULL, NULL); }
    }
    InterlockedExchange(&s_scanOn, 0);
    if (firstVfp == 44 && MwVfp() != 44) MwSetVfp(44);
    SwapNow();
    if (timer) ExDeleteTimer(timer, TRUE, TRUE, NULL);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static ULONG MwBytesPerPixel() { return 4; }

bool MwOwnPicture(const CosKmdAllocation *al)
{
    return !al->m_isPrimary && al->m_shared && al->m_primaryDesc.DriverFlags == MW_SCAN_MARK;
}
ULONG64 MwDisplayRedirect(CosKmdAllocation *al, ULONG64 offset, ULONG64 pa)
{
    typedef MwDisplay D;
    const SIZE_T size = (SIZE_T)D::s_post.Pitch * D::s_post.Height;
    if (!al || al->m_magic != CosAllocationExchange::kMagic || !D::s_active || !D::s_fbs[2] || offset >= size) return pa;
    const bool own = MwOwnPicture(al);
    if (!al->m_isPrimary && !own) return pa;
    if (al->m_mwScreen < 0) return pa;
    if (!al->m_mwScreen) {
        if ((g_MwFlags & MW_NO_DIRECT) || !D::s_scanOn || al->m_mip0Info.TexelWidth != D::s_post.Width ||
            al->m_mip0Info.TexelHeight != D::s_post.Height || al->m_mip0Info.PhysicalWidth * 4 != D::s_post.Pitch ||
            al->m_format != DXGI_FORMAT_B8G8R8A8_UNORM || al->m_hwSizeBytes != size + PAGE_SIZE) {
            if (own) InterlockedCompareExchange(&al->m_mwScreen, -1, 0);
            return al->m_mwScreen > 0 ? D::s_fbPa[al->m_mwScreen - 1] + offset : pa;
        }
        KIRQL q;
        KeAcquireSpinLock(&D::s_useLock, &q);
        LONG b = own ? -1 : 0;
        if (!al->m_mwScreen) {
            for (LONG i = own ? (LONG)MW_DWM_BUFFERS : 1; i < (own ? (LONG)MW_BUFFERS : (LONG)MW_DWM_BUFFERS); i++) {
                if (own) {
                    if (D::s_fbs[i] && !D::s_users[i] && i != D::s_front && (!D::s_ready || i != D::s_next) &&
                        (!D::s_second || i != D::s_secondBuffer) && (b < 0 || D::s_used[i] < D::s_used[b])) b = i;
                } else if (D::s_users[i] < D::s_users[b] || (D::s_users[i] == D::s_users[b] && D::s_used[i] < D::s_used[b])) b = i;
            }
            if (b >= 0) { D::s_users[b]++; D::s_used[b] = ++D::s_useSeq; }
            al->m_mwScreen = b < 0 ? -1 : b + 1;
        }
        const LONG got = al->m_mwScreen;
        KeReleaseSpinLock(&D::s_useLock, q);
        if (got < 0) { MwLog("gpu: display: no buffer left for a program's picture %p\n", al); return pa; }
        MwLog("gpu: display: %s %p is drawn straight into buffer %d (%x), %d there\n", own ? "a program's picture" : "primary", al, got - 1,
              D::s_fbPa[got - 1], D::s_users[got - 1]);
    }
    InterlockedIncrement(&al->m_mwScreenPages);
    return D::s_fbPa[al->m_mwScreen - 1] + offset;
}
void MwDisplayForget(CosKmdAllocation *al)
{
    if (!al || al->m_magic != CosAllocationExchange::kMagic || al->m_mwScreen <= 0) return;
    KIRQL q;
    KeAcquireSpinLock(&MwDisplay::s_useLock, &q);
    MwDisplay::s_users[al->m_mwScreen - 1]--;
    KeReleaseSpinLock(&MwDisplay::s_useLock, q);
}

bool MwDisplay::ShowDirect(CosKmdAllocation *alloc, LONG64 flip)
{
    if (!alloc || alloc->m_magic != CosAllocationExchange::kMagic || alloc->m_mwScreen <= 0) return false;
    if ((SIZE_T)alloc->m_mwScreenPages < ((SIZE_T)s_post.Pitch * s_post.Height) >> PAGE_SHIFT) return false;
    const LONG b = alloc->m_mwScreen - 1;
    LARGE_INTEGER limit; limit.QuadPart = -10LL * 1000 * 300;
    {
        KIRQL q;
        KeAcquireSpinLock(&s_useLock, &q);
        const bool behind = s_ready && s_early && !s_second && !s_reportSwap && s_scanOn && b != s_next;
        if (behind) {
            s_secondBuffer = b; s_secondFlip = flip;
            s_secondPa = alloc->m_mwWaitPa; s_secondValue = alloc->m_mwWaitValue;
            s_second = 1;
        }
        KeReleaseSpinLock(&s_useLock, q);
        Ev(behind ? '2' : 'f', b, flip, alloc->m_mwWaitPa ? alloc->m_mwWaitValue : -1);
        if (behind) return true;
    }
    if (s_ready) KeWaitForSingleObject(&s_swapped, Executive, KernelMode, FALSE, &limit);
    if (s_scanOn && !s_ready && b != s_front) {
        KeClearEvent(&s_swapped);
        s_nextFlip = flip;
        s_next = b;
        s_nextPa = alloc->m_mwWaitPa; s_nextValue = alloc->m_mwWaitValue; s_nextSince = MwUs();
        s_early = 0;
        InterlockedExchange(&s_reportSwap, 1);
        InterlockedExchange(&s_ready, 1);
        KeSetEvent(&s_scanWake, 0, FALSE);
        return true;
    }
    Ev('n', b, flip, s_ready);
    MwWaitDrawn(alloc);
    if (b != s_front) {
        MwScanSetAddress(s_fbPa[b]);
        s_front = b; s_fb = s_fbs[b];
    }
    InterlockedExchange64(&s_shown, flip);
    InterlockedExchange(&s_unreported, 1);
    return true;
}

void MwDisplay::Show(LONG64 addr, CosKmdAllocation *alloc)
{
    CosKmAdapter *a = s_adapter;
    ULONG64 first = (ULONG64)addr >> PAGE_SHIFT;
    if (first >= (COS_APERTURE_SEGMENT_BASE_ADDRESS >> PAGE_SHIFT)) first -= (COS_APERTURE_SEGMENT_BASE_ADDRESS >> PAGE_SHIFT);
    bool fromAlloc = alloc && alloc->m_magic == CosAllocationExchange::kMagic && alloc->m_mwAperturePage > 0;
    if (fromAlloc) first = (ULONG64)(alloc->m_mwAperturePage - 1);
    {
        static volatile LONG n;
        if (InterlockedIncrement(&n) <= 6)
            MwLog("gpu: display: flip to segment %u address %llx, allocation %p (aperture page %lld, pitch %u): copy from page %llu\n",
                  s_flipSegment, (ULONG64)s_flipAddr, alloc,
                  (alloc && alloc->m_magic == CosAllocationExchange::kMagic) ? (LONG64)alloc->m_mwAperturePage - 1 : -2LL,
                  (alloc && alloc->m_magic == CosAllocationExchange::kMagic) ? alloc->m_mip0Info.PhysicalWidth : 0, first);
    }
    if (!fromAlloc && addr < (LONG64)COS_APERTURE_SEGMENT_BASE_ADDRESS) {
        static LONG once; if (!InterlockedExchange(&once, 1)) MwLog("gpu: display: flip with no aperture place known, not shown\n");
        return;
    }
    UINT sw = s_srcWidth, sh = s_srcHeight;
    if (alloc && alloc->m_magic == CosAllocationExchange::kMagic && alloc->m_mip0Info.TexelWidth && alloc->m_mip0Info.TexelHeight) {
        sw = alloc->m_mip0Info.TexelWidth;
        sh = alloc->m_mip0Info.TexelHeight;
    }
    UINT srcPitch = sw * 4;
    if (alloc && alloc->m_magic == CosAllocationExchange::kMagic && alloc->m_mip0Info.PhysicalWidth >= sw)
        srcPitch = alloc->m_mip0Info.PhysicalWidth * 4;
    SIZE_T bytes = (SIZE_T)srcPitch * sh;
    ULONG pages = (ULONG)((bytes + PAGE_SIZE - 1) >> PAGE_SHIFT);
    if (first + pages > a->m_aperturePageCount) {
        static LONG once; if (!InterlockedExchange(&once, 1)) MwLog("gpu: display: flip address %llx outside the aperture\n", (ULONG64)addr);
        return;
    }
    PMDL mdl = IoAllocateMdl(NULL, pages << PAGE_SHIFT, FALSE, FALSE, NULL);
    if (!mdl) return;
    PPFN_NUMBER pfn = MmGetMdlPfnArray(mdl);
    for (ULONG i = 0; i < pages; i++) {
        pfn[i] = a->m_aperturePageTable[first + i];
        if (!pfn[i]) { IoFreeMdl(mdl); return; }
    }
    mdl->MdlFlags |= MDL_PAGES_LOCKED;
    PUCHAR src = (PUCHAR)MmMapLockedPagesSpecifyCache(mdl, KernelMode, MmCached, NULL, FALSE,
                                                       (MM_PAGE_PRIORITY)(NormalPagePriority | MdlMappingNoExecute));
    if (src) {
        LONG64 q = KeQueryPerformanceCounter(NULL).QuadPart;
        KeFlushIoBuffers(mdl, TRUE, TRUE);
        MwStatAdd(MW_STAT_SHOW_FLUSH, KeQueryPerformanceCounter(NULL).QuadPart - q);
    }
    if (src) {
        static volatile LONG n;
        LONG k = InterlockedIncrement(&n);
        if (k <= 12 || (k % 120) == 0) {
            ULONG lit = 0, total = 0, x0r = 0, any = 0;
            for (UINT y = 0; y < sh; y += 16)
                for (UINT x = 0; x < sw; x += 16) {
                    ULONG v = *(const ULONG *)(src + (SIZE_T)y * srcPitch + x * 4);
                    total++; x0r ^= v; any |= v;
                    if (v & 0xffffff) lit++;
                }
            MwLog("gpu: display: source %d: %lu of %lu samples not black, xor %08lx, or %08lx; [0] %08lx mid %08lx, "
                  "pfn %llx\n", k, lit, total, x0r, any, *(const ULONG *)src,
                  *(const ULONG *)(src + (SIZE_T)(sh / 2) * srcPitch + (sw / 2) * 4), (ULONG64)pfn[0]);
        }
        const UINT fw = s_post.Width, fh = s_post.Height, fp = s_post.Pitch;
        LARGE_INTEGER limit; limit.QuadPart = -10LL * 1000 * 100;
        if (s_ready) KeWaitForSingleObject(&s_swapped, Executive, KernelMode, FALSE, &limit);
        const bool two = TwoBuffers() && !s_ready;
        const LONG to = two ? (s_front == 1 ? 0 : 1) : s_front;
        PUCHAR const dst = s_fbs[to] ? s_fbs[to] : s_fb;
        switch (sw == fw && sh == fh ? D3DKMDT_VPPR_IDENTITY : s_rotation) {
        default:
            MwCopyRows(dst, fp, src, srcPitch, (SIZE_T)min(fw, sw) * 4, min(fh, sh));
            break;
        case D3DKMDT_VPPR_ROTATE180:
            for (UINT y = 0; y < fh && y < sh; y++) {
                ULONG *d = (ULONG *)(dst + (SIZE_T)(fh - 1 - y) * fp);
                const ULONG *s = (const ULONG *)(src + (SIZE_T)y * srcPitch);
                for (UINT x = 0; x < fw && x < sw; x++) d[fw - 1 - x] = s[x];
            }
            break;
        case D3DKMDT_VPPR_ROTATE90:
            for (UINT y = 0; y < fh; y++) {
                ULONG *d = (ULONG *)(dst + (SIZE_T)y * fp);
                for (UINT x = 0; x < fw; x++) {
                    UINT sx = y, sy = fw - 1 - x;
                    d[x] = (sx < sw && sy < sh) ? *(const ULONG *)(src + (SIZE_T)sy * srcPitch + sx * 4) : 0;
                }
            }
            break;
        case D3DKMDT_VPPR_ROTATE270:
            for (UINT y = 0; y < fh; y++) {
                ULONG *d = (ULONG *)(dst + (SIZE_T)y * fp);
                for (UINT x = 0; x < fw; x++) {
                    UINT sx = fh - 1 - y, sy = x;
                    d[x] = (sx < sw && sy < sh) ? *(const ULONG *)(src + (SIZE_T)sy * srcPitch + sx * 4) : 0;
                }
            }
            break;
        }
        MmUnmapLockedPages(src, mdl);
        if (two) {
            __dsb(_ARM64_BARRIER_SY);
            KeClearEvent(&s_swapped);
            s_next = to;
            s_nextPa = 0; s_early = 0;
            InterlockedExchange(&s_reportSwap, 0);
            InterlockedExchange(&s_ready, 1);
            KeSetEvent(&s_scanWake, 0, FALSE);
        }
    }
    IoFreeMdl(mdl);
}

PUCHAR MwDisplay::MapAllocation(CosKmdAllocation *al, HANDLE context, ULONG64 gpuVa, PMDL *pm, UINT *pitch, UINT *w, UINT *h)
{
    *pm = NULL;
    if (!al || al->m_magic != CosAllocationExchange::kMagic) return NULL;
    LONG64 page = al->m_mwAperturePage;
    if (page <= 0 && (!context || !gpuVa)) return NULL;
    CosKmAdapter *a = s_adapter;
    *w = al->m_mip0Info.TexelWidth;
    *h = al->m_mip0Info.TexelHeight;
    *pitch = al->m_mip0Info.PhysicalWidth * 4;
    SIZE_T bytes = (SIZE_T)*pitch * *h;
    if (!bytes || bytes > al->m_hwSizeBytes) return NULL;
    ULONG pages = (ULONG)((bytes + PAGE_SIZE - 1) >> PAGE_SHIFT);
    PMDL mdl = IoAllocateMdl(NULL, pages << PAGE_SHIFT, FALSE, FALSE, NULL);
    if (!mdl) return NULL;
    PPFN_NUMBER pfn = MmGetMdlPfnArray(mdl);
    bool ok = true;
    if (page > 0) {
        ULONG64 first = (ULONG64)(page - 1);
        ok = first + pages <= a->m_aperturePageCount;
        for (ULONG i = 0; ok && i < pages; i++) {
            pfn[i] = a->m_aperturePageTable[first + i];
            if (!pfn[i]) ok = false;
        }
    } else {
        ok = a->MwVaPages(((CosKmContext *)context)->MwRoot(), gpuVa, pages, pfn);
    }
    if (!ok) { IoFreeMdl(mdl); return NULL; }
    mdl->MdlFlags |= MDL_PAGES_LOCKED;
    PUCHAR va = (PUCHAR)MmMapLockedPagesSpecifyCache(mdl, KernelMode, MmCached, NULL, FALSE,
                                                      (MM_PAGE_PRIORITY)(NormalPagePriority | MdlMappingNoExecute));
    if (!va) { IoFreeMdl(mdl); return NULL; }
    *pm = mdl;
    return va;
}

static void MwUnmap(PUCHAR va, PMDL mdl)
{
    if (va) MmUnmapLockedPages(va, mdl);
    if (mdl) IoFreeMdl(mdl);
}

static LONG MwClampL(LONG v, LONG lo, LONG hi) { return v < lo ? lo : v > hi ? hi : v; }

void MwDisplay::RunPresent(const MW_PRESENT_OP *op)
{
    static volatile LONG s_n;
    LONG n = InterlockedIncrement(&s_n);
    PMDL dm = NULL, sm = NULL;
    UINT dp = 0, dw = 0, dh = 0, sp = 0, sw = 0, sh = 0;
    LONG64 t0 = KeQueryPerformanceCounter(NULL).QuadPart;
    PUCHAR d = MapAllocation(op->Dst, op->Context, op->DstVa, &dm, &dp, &dw, &dh);
    PUCHAR s = op->Fill ? NULL : MapAllocation(op->Src, op->Context, op->SrcVa, &sm, &sp, &sw, &sh);
    if (!d || (!op->Fill && !s)) {
        static volatile LONG s_bad;
        if (n <= 8 || (op->Id && InterlockedIncrement(&s_bad) <= 12)) MwLog("gpu: present run %d: %s not mapped (dst %p page %lld, src %p page %lld, addresses %llx, %llx)\n", n,
                          op->Fill ? "fill" : "blt", op->Dst, op->Dst ? op->Dst->m_mwAperturePage : 0, op->Src,
                          op->Src ? op->Src->m_mwAperturePage : 0, op->DstVa, op->SrcVa);
        MwUnmap(d, dm); MwUnmap(s, sm);
        return;
    }
    LONG64 t1 = KeQueryPerformanceCounter(NULL).QuadPart;
    if (op->Id && sm) KeFlushIoBuffers(sm, TRUE, TRUE);
    LONG64 t2 = KeQueryPerformanceCounter(NULL).QuadPart;
    RECT one = op->DstRect;
    const RECT *rects = op->NumRects ? op->Rects : &one;
    ULONG count = op->NumRects ? op->NumRects : 1;
    LONG srcW = op->SrcRect.right - op->SrcRect.left, srcH = op->SrcRect.bottom - op->SrcRect.top;
    LONG dstW = op->DstRect.right - op->DstRect.left, dstH = op->DstRect.bottom - op->DstRect.top;
    bool same = srcW == dstW && srcH == dstH;
    for (ULONG i = 0; i < count; i++) {
        LONG x0 = MwClampL(rects[i].left, 0, (LONG)dw), x1 = MwClampL(rects[i].right, 0, (LONG)dw);
        LONG y0 = MwClampL(rects[i].top, 0, (LONG)dh), y1 = MwClampL(rects[i].bottom, 0, (LONG)dh);
        LONG ox = op->SrcRect.left - op->DstRect.left, oy = op->SrcRect.top - op->DstRect.top;
        if (op->Id && !op->Fill && same && x1 > x0 && y1 - y0 >= 64 && x0 + ox >= 0 && x1 + ox <= (LONG)sw && y0 + oy >= 0 &&
            y1 + oy <= (LONG)sh && ExTryToAcquireFastMutex(&s_copyLock)) {
            MwCopyRows(d + (SIZE_T)y0 * dp + (SIZE_T)x0 * 4, dp, s + (SIZE_T)(y0 + oy) * sp + (SIZE_T)(x0 + ox) * 4, sp,
                       (SIZE_T)(x1 - x0) * 4, (UINT)(y1 - y0));
            ExReleaseFastMutex(&s_copyLock);
            continue;
        }
        for (LONG y = y0; y < y1; y++) {
            ULONG *drow = (ULONG *)(d + (SIZE_T)y * dp);
            if (op->Fill) {
                for (LONG x = x0; x < x1; x++) drow[x] = op->Color;
                continue;
            }
            if (dstW <= 0 || dstH <= 0) break;
            LONG sy = same ? op->SrcRect.top + (y - op->DstRect.top)
                           : op->SrcRect.top + (LONG)((LONGLONG)(y - op->DstRect.top) * srcH / dstH);
            if (sy < 0 || sy >= (LONG)sh) continue;
            const ULONG *srow = (const ULONG *)(s + (SIZE_T)sy * sp);
            if (same) {
                LONG sx0 = op->SrcRect.left + (x0 - op->DstRect.left);
                LONG a = x0, b = x1;
                if (sx0 < 0) { a -= sx0; sx0 = 0; }
                if (sx0 + (b - a) > (LONG)sw) b = a + ((LONG)sw - sx0);
                if (b > a) RtlCopyMemory(drow + a, srow + sx0, (SIZE_T)(b - a) * 4);
            } else {
                for (LONG x = x0; x < x1; x++) {
                    LONG sx = op->SrcRect.left + (LONG)((LONGLONG)(x - op->DstRect.left) * srcW / dstW);
                    if (sx >= 0 && sx < (LONG)sw) drow[x] = srow[sx];
                }
            }
        }
    }
    LONG64 t3 = KeQueryPerformanceCounter(NULL).QuadPart;
    if (op->Id && dm) KeFlushIoBuffers(dm, FALSE, TRUE);
    if (op->Id) {
        static volatile LONG64 s_t[4];
        static volatile LONG s_tn;
        LARGE_INTEGER f;
        LONG64 t4 = KeQueryPerformanceCounter(&f).QuadPart;
        InterlockedAdd64(&s_t[0], t1 - t0); InterlockedAdd64(&s_t[1], t2 - t1);
        InterlockedAdd64(&s_t[2], t3 - t2); InterlockedAdd64(&s_t[3], t4 - t3);
        if (InterlockedIncrement(&s_tn) % 100 == 0) {
            LONG64 v[4];
            for (int k = 0; k < 4; k++) v[k] = InterlockedExchange64(&s_t[k], 0) * 10000 / f.QuadPart;
            MwLog("gpu: window blts %ux%u, us each: map %lld, flush %lld, copy %lld, flush %lld\n", dw, dh, v[0], v[1], v[2], v[3]);
        }
    }
    static volatile LONG s_prog;
    if (op->Id && InterlockedIncrement(&s_prog) <= 12)
        MwLog("gpu: window blt: %ux%u page %lld shared %u, rect %d,%d-%d,%d pixel %08x -> %ux%u page %lld shared %u, rect "
              "%d,%d-%d,%d pixel %08x\n", sw, sh, op->Src->m_mwAperturePage, (ULONG)op->Src->m_shared, op->SrcRect.left,
              op->SrcRect.top, op->SrcRect.right, op->SrcRect.bottom, *(ULONG *)(s + (SIZE_T)(sh / 2) * sp + sw / 2 * 4), dw, dh,
              op->Dst->m_mwAperturePage, (ULONG)op->Dst->m_shared, op->DstRect.left, op->DstRect.top, op->DstRect.right,
              op->DstRect.bottom, *(ULONG *)(d + (SIZE_T)(dh / 2) * dp + dw / 2 * 4));
    if (n <= 8 || (n % 500) == 0)
        MwLog("gpu: present run %d: %s into %ux%u (primary %u), %u rects\n", n, op->Fill ? "fill" : "blt", dw,
              dh, (ULONG)op->Dst->m_isPrimary, count);
    MwUnmap(d, dm); MwUnmap(s, sm);
    if (op->Dst->m_isPrimary && s_active) {
        LONG64 shown = s_shown;
        if (shown) InterlockedCompareExchange64(&s_pending, shown, 0);
    }
}

extern "C" void MwPresentRun(const MW_PRESENT_OP *op) { MwDisplay::RunPresent(op); }

static PVOID MwPtrAt(PVOID base, ULONG off)
{
    if (!base || !MmIsAddressValid((PUCHAR)base + off) || !MmIsAddressValid((PUCHAR)base + off + 7)) return NULL;
    return *(PVOID *)((PUCHAR)base + off);
}
static ULONG MwU32At(PVOID base, ULONG off)
{
    if (!base || !MmIsAddressValid((PUCHAR)base + off)) return 0xFFFFFFFF;
    return *(ULONG *)((PUCHAR)base + off);
}
static void MwDumpDxgAdapter(CosKmAdapter *a)
{
    PDEVICE_OBJECT dev = (PDEVICE_OBJECT)a->GetDxgkInterface()->DeviceHandle;
    PVOID ext = MwPtrAt(dev, FIELD_OFFSET(DEVICE_OBJECT, DeviceExtension));
    PVOID ad = MwPtrAt(ext, 0xf38);
    PVOID disp = MwPtrAt(ad, 0xbc8), rend = MwPtrAt(ad, 0xbd0);
    PVOID p68 = MwPtrAt(disp, 0x68), p78 = MwPtrAt(p68, 0x78);
    MwLog("gpu: ccd: ext %p type %x adapter %p state(+c8) %x display(+bc8) %p render(+bd0) %p "
          "sources(+60) %x targets(+68,+78,+28) %p iso(+127c) %x:%x\n", ext, MwU32At(ext, 0x14), ad, MwU32At(ad, 0xc8),
          disp, rend, MwU32At(disp, 0x60), MwPtrAt(p78, 0x28), MwU32At(ad, 0x127c), MwU32At(ad, 0x1280));
}

void MwDisplay::CopyThread(PVOID)
{
    LONG dumps = 0;
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY + 2);
    const ULONG64 began = KeQueryInterruptTime();
    bool confirmed = !g_MwWddm24, vram = !g_MwVram, flips = !g_MwDirectFlip, again = false;
    for (;;) {
        if (!again && s_frames >= 300 && KeQueryInterruptTime() - began > 400000000ull) {
            again = true;
            MwTryAgain();
        }
        if (!flips && s_frames >= 300 && KeQueryInterruptTime() - began > 400000000ull) {
            flips = true;
            MwTryWorksFlip(g_MwDirectFlip);
            MwLog("gpu: programs' pictures on the panel: Windows runs with it (40 s, %d frames)\n", s_frames);
        }
        if (!vram && s_frames >= 300 && KeQueryInterruptTime() - began > 400000000ull) {
            vram = true;
            MwTryWorksVram(g_MwVram);
            MwLog("gpu: %u MB of its own works (40 s, %d frames)\n", g_MwVram, s_frames);
        }
        if (!confirmed && s_frames >= 3 && KeQueryInterruptTime() - began > 200000000ull) {
            confirmed = true;
            MwTryWorks(g_MwWddm24);
            MwLog("gpu: WDDM 2.4 works (20 s, %d frames)\n", s_frames);
        }
        LARGE_INTEGER tenSeconds;
        tenSeconds.QuadPart = -100000000LL;
        NTSTATUS w = KeWaitForSingleObject(&s_wake, Executive, KernelMode, FALSE, dumps < 12 ? &tenSeconds : NULL);
        if (s_stop) break;
        if (w == STATUS_TIMEOUT) { dumps++; MwDumpDxgAdapter(s_adapter); continue; }
        LONG64 addr = InterlockedExchange64(&s_pending, 0);
        CosKmdAllocation *alloc = s_pendingAlloc;
        LONG64 flip = s_flipAddr;
        if (!addr) continue;
        KeMemoryBarrier();
        if (s_pending) { KeSetEvent(&s_wake, 0, FALSE); continue; }
        LONG64 q = KeQueryPerformanceCounter(NULL).QuadPart;
        ExAcquireFastMutex(&s_copyLock);
        const bool direct = ShowDirect(alloc, flip);
        const bool late = !direct && (g_MwFlags & 1) != 0;
        if (!direct) MwWaitDrawn(alloc);
        if (!direct && !late) {
            InterlockedExchange64(&s_shown, flip);
            InterlockedExchange(&s_unreported, 1);
        }
        if (s_visible && !direct) Show(addr, alloc);
        ExReleaseFastMutex(&s_copyLock);
        MwStatAdd(MW_STAT_SHOWS, 1);
        MwStatAdd(MW_STAT_SHOW_TIME, KeQueryPerformanceCounter(NULL).QuadPart - q);
        if (late) {
            InterlockedExchange64(&s_shown, flip);
            InterlockedExchange(&s_unreported, 1);
        }
        LONG n = InterlockedIncrement(&s_frames);
        if (n <= 3 || (n % 600) == 0)
            MwLog("gpu: display: frame %d from %llx (%ux%u, rotation %u, vsync %s), %d plane flips, flags %x\n", n,
                  (ULONG64)s_flipAddr, s_srcWidth, s_srcHeight, (ULONG)s_rotation, s_vsyncOn ? "on" : "off", s_planeFlips, s_planeFlags);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

BOOLEAN MwDisplay::NotifyVsync(PVOID)
{
    const DXGKRNL_INTERFACE *dx = s_adapter->GetDxgkInterface();
    dx->DxgkCbNotifyInterrupt(dx->DeviceHandle, &s_vsyncData);
    return TRUE;
}

void MwDisplay::FlipDpc(PKDPC, PVOID, PVOID, PVOID) { KeSetEvent(&s_wake, 2, FALSE); }

void MwDisplay::TimerDpc(PKDPC, PVOID scan, PVOID, PVOID)
{
    if (!s_active || (s_scanOn && !scan)) return;
    s_tickQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    MwStatAdd(MW_STAT_TICKS, 1);
    if (s_pending) KeSetEvent(&s_wake, 0, FALSE);
    if (!s_vsyncOn && !InterlockedExchange(&s_unreported, 0)) return;
    if (s_unreported || !s_vsyncOn) {
        LONG64 q = InterlockedExchange64(&s_flipQpc, 0);
        if (q) MwStatAdd(MW_STAT_FLIP_REPORT, s_tickQpc - q);
        Ev('r', s_vsyncOn, s_shown, q ? (s_tickQpc - q) / 13 : 0);
        if (q && s_tickQpc - q > 1300000) s_evDump = 1;
    }
    if (s_vsyncOn) InterlockedExchange(&s_unreported, 0);
    RtlZeroMemory(&s_vsyncData, sizeof(s_vsyncData));
    if (g_MwWddm24) {
        const LONG64 id = s_shown;
        LARGE_INTEGER freq;
        s_vsyncPlane.LayerIndex = 0;
        s_vsyncPlane.PresentId = (ULONGLONG)id;
        s_vsyncPlane.Flags.Value = 0;
        s_vsyncData.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2;
        s_vsyncData.CrtcVsyncWithMultiPlaneOverlay2.VidPnTargetId = s_post.TargetId;
        s_vsyncData.CrtcVsyncWithMultiPlaneOverlay2.PhysicalAdapterMask = 1;
        s_vsyncData.CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount = id ? 1 : 0;
        s_vsyncData.CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo = &s_vsyncPlane;
        s_vsyncData.CrtcVsyncWithMultiPlaneOverlay2.GpuClockCounter = (ULONGLONG)KeQueryPerformanceCounter(&freq).QuadPart;
        s_vsyncData.CrtcVsyncWithMultiPlaneOverlay2.GpuFrequency = (ULONGLONG)freq.QuadPart;
    } else {
        s_vsyncData.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
        s_vsyncData.CrtcVsync.VidPnTargetId = s_post.TargetId;
        s_vsyncData.CrtcVsync.PhysicalAddress.QuadPart = s_shown;
        s_vsyncData.CrtcVsync.PhysicalAdapterMask = 1;
    }
    const DXGKRNL_INTERFACE *dx = s_adapter->GetDxgkInterface();
    BOOLEAN ret;
    dx->DxgkCbSynchronizeExecution(dx->DeviceHandle, NotifyVsync, NULL, 0, &ret);
    dx->DxgkCbQueueDpc(dx->DeviceHandle);
}

enum { MW_HFP = 8, MW_HSYNC = 8, MW_HBP = 16, MW_VFP = 4, MW_VSYNC = 4, MW_VBP = 8 };
static UINT MwHTotal(UINT w) { return w + MW_HFP + MW_HSYNC + MW_HBP; }
static UINT MwVTotal(UINT h) { return h + MW_VFP + MW_VSYNC + MW_VBP; }
static ULONG MwPixelClock10k(UINT w, UINT h, UINT hz) { return (ULONG)(((ULONGLONG)MwHTotal(w) * MwVTotal(h) * hz + 9999) / 10000); }

static void MwFillSignal(D3DKMDT_VIDEO_SIGNAL_INFO *s, UINT w, UINT h, UINT hz)
{
    ULONGLONG rate = (ULONGLONG)MwPixelClock10k(w, h, hz) * 10000;
    s->VideoStandard = D3DKMDT_VSS_OTHER;
    s->TotalSize.cx = MwHTotal(w);  s->TotalSize.cy = MwVTotal(h);
    s->ActiveSize.cx = w;  s->ActiveSize.cy = h;
    s->VSyncFreq.Numerator = (UINT)rate;  s->VSyncFreq.Denominator = MwHTotal(w) * MwVTotal(h);
    s->HSyncFreq.Numerator = (UINT)rate;  s->HSyncFreq.Denominator = MwHTotal(w);
    s->PixelRate = (SIZE_T)rate;
    s->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
}

static void MwBuildEdid(UCHAR e[128], UINT w, UINT h)
{
    RtlZeroMemory(e, 128);
    static const UCHAR hdr[8] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
    RtlCopyMemory(e, hdr, 8);
    USHORT mfg = (USHORT)((('M' - '@') << 10) | (('W' - '@') << 5) | ('G' - '@'));
    e[8] = (UCHAR)(mfg >> 8); e[9] = (UCHAR)mfg;
    e[10] = 0x01;
    e[16] = 1; e[17] = 2024 - 1990;
    e[18] = 1; e[19] = 4;
    e[20] = 0xA0;
    const UINT wmm = 70, hmm = 155;
    e[21] = (UCHAR)(wmm / 10); e[22] = (UCHAR)(hmm / 10);
    e[23] = 120;
    e[24] = 0x06;
    static const UCHAR srgb[10] = { 0xEE, 0x91, 0xA3, 0x54, 0x4C, 0x99, 0x26, 0x0F, 0x50, 0x54 };
    RtlCopyMemory(e + 25, srgb, 10);
    for (int i = 38; i < 54; i++) e[i] = 0x01;

    UCHAR *t = e + 54;
    ULONG clk = MwPixelClock10k(w, h, MwRates[0].Hz);
    UINT hb = MwHTotal(w) - w, vb = MwVTotal(h) - h;
    t[0] = (UCHAR)clk; t[1] = (UCHAR)(clk >> 8);
    t[2] = (UCHAR)w; t[3] = (UCHAR)hb; t[4] = (UCHAR)(((w >> 8) << 4) | (hb >> 8));
    t[5] = (UCHAR)h; t[6] = (UCHAR)vb; t[7] = (UCHAR)(((h >> 8) << 4) | (vb >> 8));
    t[8] = MW_HFP; t[9] = MW_HSYNC;
    t[10] = (UCHAR)((MW_VFP << 4) | MW_VSYNC);
    t[11] = 0;
    t[12] = (UCHAR)wmm; t[13] = (UCHAR)hmm; t[14] = (UCHAR)(((wmm >> 8) << 4) | (hmm >> 8));
    t[17] = 0x1E;

    UCHAR *n = e + 72;
    n[3] = 0xFC;
    static const char name[13] = { 'M', 'o', 't', 'o', ' ', 'p', 'a', 'n', 'e', 'l', '\n', ' ', ' ' };
    RtlCopyMemory(n + 5, name, 13);
    e[90 + 3] = 0x10; e[108 + 3] = 0x10;

    UCHAR sum = 0;
    for (int i = 0; i < 127; i++) sum = (UCHAR)(sum + e[i]);
    e[127] = (UCHAR)(0x100 - sum);
}

static D3DDDIFORMAT MwFormat() { return D3DDDIFMT_A8R8G8B8; }

NTSTATUS MwDisplay::AddSourceMode(const DXGK_VIDPN_INTERFACE *vi, D3DKMDT_HVIDPN hVidPn, D3DDDI_VIDEO_PRESENT_SOURCE_ID src, bool rotated)
{
    D3DKMDT_HVIDPNSOURCEMODESET hSet; const DXGK_VIDPNSOURCEMODESET_INTERFACE *si;
    NTSTATUS st = vi->pfnCreateNewSourceModeSet(hVidPn, src, &hSet, &si);
    if (!NT_SUCCESS(st)) return st;
    D3DKMDT_VIDPN_SOURCE_MODE *m;
    st = si->pfnCreateNewModeInfo(hSet, &m);
    if (NT_SUCCESS(st)) {
        m->Type = D3DKMDT_RMT_GRAPHICS;
        UINT w = rotated ? Height() : Width(), h = rotated ? Width() : Height();
        m->Format.Graphics.PrimSurfSize.cx = w;  m->Format.Graphics.PrimSurfSize.cy = h;
        m->Format.Graphics.VisibleRegionSize = m->Format.Graphics.PrimSurfSize;
        m->Format.Graphics.Stride = w * 4;
        m->Format.Graphics.PixelFormat = MwFormat();
        m->Format.Graphics.ColorBasis = D3DKMDT_CB_SRGB;
        m->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
        st = si->pfnAddMode(hSet, m);
        if (!NT_SUCCESS(st)) si->pfnReleaseModeInfo(hSet, m);
    }
    if (NT_SUCCESS(st)) st = vi->pfnAssignSourceModeSet(hVidPn, src, hSet);
    if (!NT_SUCCESS(st)) vi->pfnReleaseSourceModeSet(hVidPn, hSet);
    return st;
}

NTSTATUS MwDisplay::AddTargetMode(const DXGK_VIDPN_INTERFACE *vi, D3DKMDT_HVIDPN hVidPn, D3DDDI_VIDEO_PRESENT_TARGET_ID tgt)
{
    D3DKMDT_HVIDPNTARGETMODESET hSet; const DXGK_VIDPNTARGETMODESET_INTERFACE *ti;
    NTSTATUS st = vi->pfnCreateNewTargetModeSet(hVidPn, tgt, &hSet, &ti);
    if (!NT_SUCCESS(st)) return st;
    for (int i = 0; i < (int)ARRAYSIZE(MwRates) && NT_SUCCESS(st); i++) {
        D3DKMDT_VIDPN_TARGET_MODE *m;
        st = ti->pfnCreateNewModeInfo(hSet, &m);
        if (!NT_SUCCESS(st)) break;
        MwFillSignal(&m->VideoSignalInfo, Width(), Height(), MwRates[i].Hz);
        m->Preference = i ? D3DKMDT_MP_NOTPREFERRED : D3DKMDT_MP_PREFERRED;
        st = ti->pfnAddMode(hSet, m);
        if (!NT_SUCCESS(st)) ti->pfnReleaseModeInfo(hSet, m);
    }
    if (NT_SUCCESS(st)) st = vi->pfnAssignTargetModeSet(hVidPn, tgt, hSet);
    if (!NT_SUCCESS(st)) vi->pfnReleaseTargetModeSet(hVidPn, hSet);
    return st;
}

static D3DKMDT_VIDPN_PRESENT_PATH_ROTATION MwBaseRotation(D3DKMDT_VIDPN_PRESENT_PATH_ROTATION r) { return r; }

extern "C" {

void MwBacklightInit();
NTSTATUS MwDisplayStart(CosKmAdapter *a, ULONG *sources, ULONG *children) { MwBacklightInit(); return MwDisplay::Start(a, sources, children); }
void MwDisplayStop() { MwDisplay::Stop(); }
bool MwDisplayActive() { return MwDisplay::s_active; }
void MwDisplaySetEnabled(bool on) { MwDisplay::s_enabled = on; }
void MwDisplayVsync(bool on)
{
    static volatile LONG n;
    if (MwDisplay::s_vsyncOn != on && InterlockedIncrement(&n) <= 40)
        MwLog("gpu: display: vsync interrupt %s (pending flip %llx, shown %llx, unreported %u)\n", on ? "on" : "off",
              (ULONG64)MwDisplay::s_pending, (ULONG64)MwDisplay::s_shown, (ULONG)MwDisplay::s_unreported);
    if (MwDisplay::s_vsyncOn != on) Ev('v', on, MwDisplay::s_shown, MwDisplay::s_unreported);
    MwDisplay::s_vsyncOn = on;
}

void MwDisplayLogState(const char *why)
{
    MwLog("gpu: display (%s): vsync %s, pending flip %llx, last flip address %llx, shown %llx, unreported %u, frames %d\n",
          why, MwDisplay::s_vsyncOn ? "on" : "off", (ULONG64)MwDisplay::s_pending, (ULONG64)MwDisplay::s_flipAddr,
          (ULONG64)MwDisplay::s_shown, (ULONG)MwDisplay::s_unreported, MwDisplay::s_frames);
}

NTSTATUS APIENTRY MwDdiQueryChildRelations(IN_CONST_PVOID ctx, PDXGK_CHILD_DESCRIPTOR rel, ULONG size)
{
    UNREFERENCED_PARAMETER(ctx);
    MW_TRACE_DDI();
    if (!MwDisplay::s_active) return STATUS_SUCCESS;
    if (size < 2 * sizeof(DXGK_CHILD_DESCRIPTOR)) return STATUS_BUFFER_TOO_SMALL;
    rel[0].ChildDeviceType = TypeVideoOutput;
    rel[0].ChildCapabilities.HpdAwareness = HpdAwarenessAlwaysConnected;
    rel[0].ChildCapabilities.Type.VideoOutput.InterfaceTechnology = D3DKMDT_VOT_INTERNAL;
    rel[0].ChildCapabilities.Type.VideoOutput.MonitorOrientationAwareness = D3DKMDT_MOA_NONE;
    rel[0].ChildCapabilities.Type.VideoOutput.SupportsSdtvModes = FALSE;
    rel[0].AcpiUid = 0;
    rel[0].ChildUid = MwDisplay::s_post.TargetId;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiQueryChildStatus(IN_CONST_PVOID ctx, PDXGK_CHILD_STATUS cs, BOOLEAN nonDestructive)
{
    UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(nonDestructive);
    MW_TRACE_DDI();
    switch (cs->Type) {
    case StatusConnection: cs->HotPlug.Connected = TRUE; return STATUS_SUCCESS;
    case StatusRotation:   cs->Rotation.Angle = 0;       return STATUS_SUCCESS;
    default:               return STATUS_SUCCESS;
    }
}

NTSTATUS APIENTRY MwDdiQueryDeviceDescriptor(IN_CONST_PVOID ctx, ULONG uid, PDXGK_DEVICE_DESCRIPTOR d)
{
    UNREFERENCED_PARAMETER(ctx);
    MW_TRACE_DDI();
    UCHAR edid[128];
    MwBuildEdid(edid, MwDisplay::Width(), MwDisplay::Height());
    ULONG off = d->DescriptorOffset, len = d->DescriptorLength;
    MwLog("gpu: display: device descriptor for %u, offset %u length %u\n", uid, off, len);
    if (off >= sizeof(edid)) return STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
    if (!d->DescriptorBuffer || !len) return STATUS_INVALID_PARAMETER;
    ULONG n = min(len, (ULONG)sizeof(edid) - off);
    RtlCopyMemory(d->DescriptorBuffer, edid + off, n);
    if (n < len) RtlZeroMemory((UCHAR *)d->DescriptorBuffer + n, len - n);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiRecommendMonitorModes(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_RECOMMENDMONITORMODES_CONST a)
{
    UNREFERENCED_PARAMETER(h);
    MW_TRACE_DDI();
    for (int i = 0; i < (int)ARRAYSIZE(MwRates); i++) {
    D3DKMDT_MONITOR_SOURCE_MODE *m;
    NTSTATUS st = a->pMonitorSourceModeSetInterface->pfnCreateNewModeInfo(a->hMonitorSourceModeSet, &m);
    if (!NT_SUCCESS(st)) return i ? STATUS_SUCCESS : st;
    MwFillSignal(&m->VideoSignalInfo, MwDisplay::Width(), MwDisplay::Height(), MwRates[i].Hz);
    m->ColorBasis = D3DKMDT_CB_SRGB;
    m->ColorCoeffDynamicRanges.FirstChannel = 8;
    m->ColorCoeffDynamicRanges.SecondChannel = 8;
    m->ColorCoeffDynamicRanges.ThirdChannel = 8;
    m->ColorCoeffDynamicRanges.FourthChannel = 0;
    m->Origin = D3DKMDT_MCO_DRIVER;
    m->Preference = i ? D3DKMDT_MP_NOTPREFERRED : D3DKMDT_MP_PREFERRED;
    st = a->pMonitorSourceModeSetInterface->pfnAddMode(a->hMonitorSourceModeSet, m);
    MwLog("gpu: display: monitor mode %ux%u %u Hz -> %x\n", MwDisplay::Width(), MwDisplay::Height(), MwRates[i].Hz, (ULONG)st);
    { static LONG once; if (!InterlockedExchange(&once, 1)) MwLogStack("monitormodes"); }
    if (!NT_SUCCESS(st) && st != STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
        a->pMonitorSourceModeSetInterface->pfnReleaseModeInfo(a->hMonitorSourceModeSet, m);
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiRecommendFunctionalVidPn(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_RECOMMENDFUNCTIONALVIDPN_CONST a)
{
    UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(a);
    MW_TRACE_DDI();
    return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
}

NTSTATUS APIENTRY MwDdiRecommendVidPnTopology(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_RECOMMENDVIDPNTOPOLOGY_CONST a)
{
    UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(a);
    MW_TRACE_DDI();
    return STATUS_GRAPHICS_NO_RECOMMENDED_VIDPN_TOPOLOGY;
}

NTSTATUS APIENTRY MwDdiIsSupportedVidPn(IN_CONST_HANDLE h, INOUT_PDXGKARG_ISSUPPORTEDVIDPN a)
{
    UNREFERENCED_PARAMETER(h);
    MW_TRACE_DDI();
    a->IsVidPnSupported = FALSE;
    const DXGKRNL_INTERFACE *dx = MwDisplay::s_adapter->GetDxgkInterface();
    const DXGK_VIDPN_INTERFACE *vi;
    NTSTATUS st = dx->DxgkCbQueryVidPnInterface(a->hDesiredVidPn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vi);
    if (!NT_SUCCESS(st)) return st;
    D3DKMDT_HVIDPNTOPOLOGY hTop; const DXGK_VIDPNTOPOLOGY_INTERFACE *ti;
    st = vi->pfnGetTopology(a->hDesiredVidPn, &hTop, &ti);
    if (!NT_SUCCESS(st)) return st;
    SIZE_T n = 0;
    ti->pfnGetNumPaths(hTop, &n);
    if (n == 0) { a->IsVidPnSupported = TRUE; return STATUS_SUCCESS; }
    const D3DKMDT_VIDPN_PRESENT_PATH *p;
    st = ti->pfnAcquireFirstPathInfo(hTop, &p);
    if (!NT_SUCCESS(st)) return st;
    bool ok = n == 1 && p->VidPnSourceId == 0 && p->VidPnTargetId == MwDisplay::s_post.TargetId;
    const ULONG askedRotation = (ULONG)p->ContentTransformation.Rotation;
    ti->pfnReleasePathInfo(hTop, p);
    UINT askedW = 0, askedH = 0;
    if (ok) {
        D3DKMDT_HVIDPNSOURCEMODESET hSet; const DXGK_VIDPNSOURCEMODESET_INTERFACE *si;
        if (NT_SUCCESS(vi->pfnAcquireSourceModeSet(a->hDesiredVidPn, 0, &hSet, &si))) {
            const D3DKMDT_VIDPN_SOURCE_MODE *m = NULL;
            if (si->pfnAcquirePinnedModeInfo(hSet, &m) == STATUS_SUCCESS && m) {
                UINT w = m->Format.Graphics.PrimSurfSize.cx, hh = m->Format.Graphics.PrimSurfSize.cy;
                askedW = w; askedH = hh;
                ok = m->Type == D3DKMDT_RMT_GRAPHICS &&
                     ((w == MwDisplay::Width() && hh == MwDisplay::Height()) || (w == MwDisplay::Height() && hh == MwDisplay::Width()));
                si->pfnReleaseModeInfo(hSet, m);
            }
            vi->pfnReleaseSourceModeSet(a->hDesiredVidPn, hSet);
        }
    }
    LONG askedHz = 0;
    if (ok) {
        D3DKMDT_HVIDPNTARGETMODESET hT; const DXGK_VIDPNTARGETMODESET_INTERFACE *tsi;
        if (NT_SUCCESS(vi->pfnAcquireTargetModeSet(a->hDesiredVidPn, MwDisplay::s_post.TargetId, &hT, &tsi))) {
            const D3DKMDT_VIDPN_TARGET_MODE *tm = NULL;
            if (tsi->pfnAcquirePinnedModeInfo(hT, &tm) == STATUS_SUCCESS && tm) {
                const D3DDDI_RATIONAL f = tm->VideoSignalInfo.VSyncFreq;
                askedHz = f.Denominator ? (LONG)(((ULONGLONG)f.Numerator + f.Denominator / 2) / f.Denominator) : -1;
                tsi->pfnReleaseModeInfo(hT, tm);
            }
            vi->pfnReleaseTargetModeSet(a->hDesiredVidPn, hT);
        }
    }
    a->IsVidPnSupported = ok;
    static volatile LONG rates;
    if (askedHz && askedHz != 60 && InterlockedIncrement(&rates) <= 60)
        MwLog("gpu: display: asked for %ux%u rotation %u at %d Hz: %s\n", askedW, askedH, askedRotation, askedHz, ok ? "yes" : "no");
    static volatile LONG asked;
    if ((askedRotation > 1 && askedRotation < 255) || askedW > askedH)
        if (InterlockedIncrement(&asked) <= 40)
            MwLog("gpu: display: asked for %ux%u rotation %u: %s\n", askedW, askedH, askedRotation, ok ? "yes" : "no");
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiEnumVidPnCofuncModality(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_ENUMVIDPNCOFUNCMODALITY_CONST a)
{
    UNREFERENCED_PARAMETER(h);
    MW_TRACE_DDI();
    const DXGKRNL_INTERFACE *dx = MwDisplay::s_adapter->GetDxgkInterface();
    const DXGK_VIDPN_INTERFACE *vi;
    NTSTATUS st = dx->DxgkCbQueryVidPnInterface(a->hConstrainingVidPn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vi);
    if (!NT_SUCCESS(st)) return st;
    D3DKMDT_HVIDPNTOPOLOGY hTop; const DXGK_VIDPNTOPOLOGY_INTERFACE *ti;
    st = vi->pfnGetTopology(a->hConstrainingVidPn, &hTop, &ti);
    if (!NT_SUCCESS(st)) return st;

    const D3DKMDT_VIDPN_PRESENT_PATH *p = NULL;
    st = ti->pfnAcquireFirstPathInfo(hTop, &p);
    if (st == STATUS_GRAPHICS_DATASET_IS_EMPTY) return STATUS_SUCCESS;
    if (!NT_SUCCESS(st)) return st;
    while (p) {
        const bool pivotS = a->EnumPivotType == D3DKMDT_EPT_VIDPNSOURCE && a->EnumPivot.VidPnSourceId == p->VidPnSourceId;
        const bool pivotT = a->EnumPivotType == D3DKMDT_EPT_VIDPNTARGET && a->EnumPivot.VidPnTargetId == p->VidPnTargetId;
        D3DKMDT_HVIDPNSOURCEMODESET hS; const DXGK_VIDPNSOURCEMODESET_INTERFACE *si;
        if (!pivotS && NT_SUCCESS(vi->pfnAcquireSourceModeSet(a->hConstrainingVidPn, p->VidPnSourceId, &hS, &si))) {
            const D3DKMDT_VIDPN_SOURCE_MODE *m = NULL;
            NTSTATUS ps = si->pfnAcquirePinnedModeInfo(hS, &m);
            if (m) si->pfnReleaseModeInfo(hS, m);
            vi->pfnReleaseSourceModeSet(a->hConstrainingVidPn, hS);
            if (ps != STATUS_SUCCESS || !m)
                MwDisplay::AddSourceMode(vi, a->hConstrainingVidPn, p->VidPnSourceId, false);
        }
        D3DKMDT_HVIDPNTARGETMODESET hT; const DXGK_VIDPNTARGETMODESET_INTERFACE *tsi;
        if (!pivotT && NT_SUCCESS(vi->pfnAcquireTargetModeSet(a->hConstrainingVidPn, p->VidPnTargetId, &hT, &tsi))) {
            const D3DKMDT_VIDPN_TARGET_MODE *m = NULL;
            NTSTATUS ps = tsi->pfnAcquirePinnedModeInfo(hT, &m);
            if (m) tsi->pfnReleaseModeInfo(hT, m);
            vi->pfnReleaseTargetModeSet(a->hConstrainingVidPn, hT);
            if (ps != STATUS_SUCCESS || !m)
                MwDisplay::AddTargetMode(vi, a->hConstrainingVidPn, p->VidPnTargetId);
        }
        D3DKMDT_VIDPN_PRESENT_PATH np = *p;
        bool upd = false;
        if (np.ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED && a->EnumPivotType != D3DKMDT_EPT_SCALING) {
            RtlZeroMemory(&np.ContentTransformation.ScalingSupport, sizeof(np.ContentTransformation.ScalingSupport));
            np.ContentTransformation.ScalingSupport.Identity = 1;
            upd = true;
        }
        if (np.ContentTransformation.Rotation == D3DKMDT_VPPR_UNPINNED && a->EnumPivotType != D3DKMDT_EPT_ROTATION) {
            RtlZeroMemory(&np.ContentTransformation.RotationSupport, sizeof(np.ContentTransformation.RotationSupport));
            np.ContentTransformation.RotationSupport.Identity = 1;
            np.ContentTransformation.RotationSupport.Rotate90 = 1;
            np.ContentTransformation.RotationSupport.Rotate180 = 1;
            np.ContentTransformation.RotationSupport.Rotate270 = 1;
            np.ContentTransformation.RotationSupport.Offset0 = 1;
            upd = true;
        }
        if (upd) {
            RtlZeroMemory(&np.CopyProtection, sizeof(np.CopyProtection));
            ti->pfnUpdatePathSupportInfo(hTop, &np);
        }
        const D3DKMDT_VIDPN_PRESENT_PATH *next = NULL;
        NTSTATUS ns = ti->pfnAcquireNextPathInfo(hTop, p, &next);
        ti->pfnReleasePathInfo(hTop, p);
        p = (ns == STATUS_SUCCESS) ? next : NULL;
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiCommitVidPn(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_COMMITVIDPN_CONST a)
{
    UNREFERENCED_PARAMETER(h);
    MW_TRACE_DDI();
    const DXGKRNL_INTERFACE *dx = MwDisplay::s_adapter->GetDxgkInterface();
    const DXGK_VIDPN_INTERFACE *vi;
    NTSTATUS st = dx->DxgkCbQueryVidPnInterface(a->hFunctionalVidPn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vi);
    if (!NT_SUCCESS(st)) return st;
    D3DKMDT_HVIDPNTOPOLOGY hTop; const DXGK_VIDPNTOPOLOGY_INTERFACE *ti;
    st = vi->pfnGetTopology(a->hFunctionalVidPn, &hTop, &ti);
    if (!NT_SUCCESS(st)) return st;
    SIZE_T n = 0;
    ti->pfnGetNumPaths(hTop, &n);
    if (n == 0) { MwDisplay::s_committed = false; MwLog("gpu: display: commit, no path\n"); return STATUS_SUCCESS; }

    const D3DKMDT_VIDPN_PRESENT_PATH *p;
    st = ti->pfnAcquireFirstPathInfo(hTop, &p);
    if (!NT_SUCCESS(st)) return st;
    D3DKMDT_VIDPN_PRESENT_PATH_ROTATION rot = MwBaseRotation(p->ContentTransformation.Rotation);
    ti->pfnReleasePathInfo(hTop, p);

    D3DKMDT_HVIDPNSOURCEMODESET hS; const DXGK_VIDPNSOURCEMODESET_INTERFACE *si;
    st = vi->pfnAcquireSourceModeSet(a->hFunctionalVidPn, 0, &hS, &si);
    if (!NT_SUCCESS(st)) return st;
    const D3DKMDT_VIDPN_SOURCE_MODE *m = NULL;
    si->pfnAcquirePinnedModeInfo(hS, &m);
    if (m) {
        MwDisplay::s_srcWidth = m->Format.Graphics.PrimSurfSize.cx;
        MwDisplay::s_srcHeight = m->Format.Graphics.PrimSurfSize.cy;
        si->pfnReleaseModeInfo(hS, m);
        MwDisplay::s_committed = true;
    }
    vi->pfnReleaseSourceModeSet(a->hFunctionalVidPn, hS);

    D3DKMDT_HVIDPNTARGETMODESET hT; const DXGK_VIDPNTARGETMODESET_INTERFACE *tsi;
    if (NT_SUCCESS(vi->pfnAcquireTargetModeSet(a->hFunctionalVidPn, MwDisplay::s_post.TargetId, &hT, &tsi))) {
        const D3DKMDT_VIDPN_TARGET_MODE *tm = NULL;
        tsi->pfnAcquirePinnedModeInfo(hT, &tm);
        if (tm) {
            const D3DDDI_RATIONAL f = tm->VideoSignalInfo.VSyncFreq;
            const LONG hz = f.Denominator ? (LONG)(((ULONGLONG)f.Numerator + f.Denominator / 2) / f.Denominator) : 60;
            InterlockedExchange(&MwDisplay::s_rate, (LONG)MwRateOf(hz)->Hz);
            tsi->pfnReleaseModeInfo(hT, tm);
        }
        vi->pfnReleaseTargetModeSet(a->hFunctionalVidPn, hT);
        KeSetEvent(&MwDisplay::s_scanWake, 0, FALSE);
    }
    MwDisplay::s_rotation = (rot == D3DKMDT_VPPR_UNINITIALIZED || rot == D3DKMDT_VPPR_UNPINNED) ? D3DKMDT_VPPR_IDENTITY : rot;
    MwLog("gpu: display: commit %ux%u rotation %u, %u Hz\n", MwDisplay::s_srcWidth, MwDisplay::s_srcHeight, (ULONG)MwDisplay::s_rotation, (ULONG)MwDisplay::s_rate);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiUpdateActiveVidPnPresentPath(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_UPDATEACTIVEVIDPNPRESENTPATH_CONST a)
{
    UNREFERENCED_PARAMETER(h);
    MW_TRACE_DDI();
    D3DKMDT_VIDPN_PRESENT_PATH_ROTATION r = MwBaseRotation(a->VidPnPresentPathInfo.ContentTransformation.Rotation);
    if (r >= D3DKMDT_VPPR_IDENTITY && r <= D3DKMDT_VPPR_ROTATE270) MwDisplay::s_rotation = r;
    return STATUS_SUCCESS;
}

#define BL_I2C_PA   0x11DB1000ull
#define BL_CLK_PA   0x11DB5000ull
#define BL_CLK_STA  0xE00
#define BL_CLK_SET  0xE08
#define BL_CLK_CLR  0xE04
#define BL_CLK_I2C6 (1u << 1)
#define BL_ADDR     0x36
#define BL_MODE     0x02
#define BL_LEVEL_LO 0x04
#define BL_LEVEL_HI 0x05

static bool BlXfer(PUCHAR i2c, const UCHAR *w, ULONG wlen, UCHAR *r)
{
    auto rd = [&](ULONG o) { return READ_REGISTER_USHORT((volatile USHORT *)(i2c + o)); };
    auto wr = [&](ULONG o, USHORT v) { WRITE_REGISTER_USHORT((volatile USHORT *)(i2c + o), v); };
    USHORT st = 0, ctl = rd(0x10) & (USHORT)~((1u << 1) | (1u << 2) | (1u << 4));
    if (r) ctl |= (1u << 1) | (1u << 4);
    wr(0x10, ctl);
    wr(0x94, BL_ADDR << 1);
    wr(0x0C, 0x1F);
    wr(0x38, 1);
    wr(0x08, 0x1F);
    wr(0x14, (USHORT)wlen);
    wr(0x44, r ? 1 : 0);
    wr(0x18, r ? 2 : 1);
    for (ULONG i = 0; i < wlen; i++) WRITE_REGISTER_UCHAR(i2c, w[i]);
    wr(0x24, (1u << 0) | (1u << 14));
    for (ULONG t = 0; t < 2000; t++) {
        st = rd(0x0C);
        if (st & 0x0F) break;
        KeStallExecutionProcessor(5);
    }
    wr(0x0C, st);
    wr(0x08, 0);
    if ((st & 0x0F) != 1) { wr(0x38, 1); return false; }
    if (r) *r = READ_REGISTER_UCHAR(i2c);
    return true;
}

static const struct { UCHAR Percent; USHORT Level; } BlCurve[] =
    { { 0, 500 }, { 2, 699 }, { 10, 1259 }, { 25, 1573 }, { 50, 1810 }, { 75, 1948 }, { 100, 2047 } };

static USHORT BlLevel(ULONG percent)
{
    for (int i = 1; i < (int)ARRAYSIZE(BlCurve); i++) {
        if (percent > BlCurve[i].Percent) continue;
        ULONG p0 = BlCurve[i - 1].Percent, l0 = BlCurve[i - 1].Level;
        return (USHORT)(l0 + (percent - p0) * (BlCurve[i].Level - l0) / (BlCurve[i].Percent - p0));
    }
    return 2047;
}

static ULONG BlPercent(USHORT level)
{
    ULONG p = 0;
    while (p < 100 && BlLevel(p) < level) p++;
    return p;
}

static FAST_MUTEX s_blLock;
static volatile LONG s_blPercent = -1;

}

template <class F> static bool BlWithBus(F f)
{
    PHYSICAL_ADDRESS pi, pc;
    pi.QuadPart = BL_I2C_PA; pc.QuadPart = BL_CLK_PA;
    PUCHAR i2c = (PUCHAR)MmMapIoSpaceEx(pi, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    PUCHAR clk = (PUCHAR)MmMapIoSpaceEx(pc, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    bool ok = false;
    if (i2c && clk) {
        const bool gated = (READ_REGISTER_ULONG((volatile ULONG *)(clk + BL_CLK_STA)) & BL_CLK_I2C6) != 0;
        if (gated) WRITE_REGISTER_ULONG((volatile ULONG *)(clk + BL_CLK_CLR), BL_CLK_I2C6);
        ok = f(i2c);
        if (gated) WRITE_REGISTER_ULONG((volatile ULONG *)(clk + BL_CLK_SET), BL_CLK_I2C6);
    }
    if (i2c) MmUnmapIoSpace(i2c, PAGE_SIZE);
    if (clk) MmUnmapIoSpace(clk, PAGE_SIZE);
    return ok;
}

extern "C" {

static void MwBacklight(bool on, const char *why)
{
    static bool s_isOff;
    ExAcquireFastMutex(&s_blLock);
    if (s_isOff == on) {
        UCHAR was = 0, now = 0;
        bool ok = BlWithBus([&](PUCHAR i2c) {
            UCHAR reg = BL_MODE;
            if (!BlXfer(i2c, &reg, 1, &was)) return false;
            UCHAR w[2] = { BL_MODE, (UCHAR)(on ? was | 1 : was & ~1) };
            return BlXfer(i2c, w, 2, NULL) && BlXfer(i2c, &reg, 1, &now) && now == w[1];
        });
        if (ok) s_isOff = !on;
        MwLog("gpu: light %s (%s): %s, register %02x -> %02x\n", on ? "on" : "off", why, ok ? "ok" : "FAILED", was, now);
    }
    ExReleaseFastMutex(&s_blLock);
}

static NTSTATUS BlGetPossible(PVOID, ULONG size, PUCHAR count, PUCHAR levels)
{
    if (size < 103) return STATUS_BUFFER_TOO_SMALL;
    levels[0] = 100;
    levels[1] = 50;
    for (int i = 0; i <= 100; i++) levels[2 + i] = (UCHAR)i;
    *count = 103;
    return STATUS_SUCCESS;
}

static NTSTATUS BlSet(PVOID, UCHAR percent)
{
    if (percent > 100) return STATUS_INVALID_PARAMETER;
    const USHORT level = BlLevel(percent);
    ExAcquireFastMutex(&s_blLock);
    bool ok = BlWithBus([&](PUCHAR i2c) {
        UCHAR lo[2] = { BL_LEVEL_LO, (UCHAR)(level & 7) }, hi[2] = { BL_LEVEL_HI, (UCHAR)(level >> 3) };
        return BlXfer(i2c, lo, 2, NULL) && BlXfer(i2c, hi, 2, NULL);
    });
    if (ok) s_blPercent = percent;
    ExReleaseFastMutex(&s_blLock);
    static volatile LONG n;
    if (!ok || InterlockedIncrement(&n) <= 60) MwLog("gpu: brightness %u%% -> level %u: %s\n", percent, level, ok ? "ok" : "FAILED");
    return ok ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

static NTSTATUS BlGet(PVOID, PUCHAR percent)
{
    ExAcquireFastMutex(&s_blLock);
    bool ok = s_blPercent >= 0;
    if (ok) *percent = (UCHAR)s_blPercent;
    else {
        UCHAR lo = 0, hi = 0, rl = BL_LEVEL_LO, rh = BL_LEVEL_HI;
        ok = BlWithBus([&](PUCHAR i2c) { return BlXfer(i2c, &rl, 1, &lo) && BlXfer(i2c, &rh, 1, &hi); });
        if (ok) *percent = (UCHAR)BlPercent((USHORT)(hi << 3 | (lo & 7)));
    }
    ExReleaseFastMutex(&s_blLock);
    MwLog("gpu: brightness asked: %u%%, %s\n", ok ? *percent : 0, ok ? "ok" : "FAILED");
    return ok ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

static VOID BlReference(PVOID) {}

extern "C" NTSTATUS MwDisplayQueryInterface(PQUERY_INTERFACE q)
{
    if (!MwDisplay::s_active || !IsEqualGUID(*q->InterfaceType, GUID_DEVINTERFACE_BRIGHTNESS) ||
        q->Version != DXGK_BRIGHTNESS_INTERFACE_VERSION_1 || q->Size < sizeof(DXGK_BRIGHTNESS_INTERFACE))
        return STATUS_NOT_SUPPORTED;
    PDXGK_BRIGHTNESS_INTERFACE b = (PDXGK_BRIGHTNESS_INTERFACE)q->Interface;
    b->Size = sizeof(*b);
    b->Version = DXGK_BRIGHTNESS_INTERFACE_VERSION_1;
    b->Context = q->Interface;
    b->InterfaceReference = BlReference;
    b->InterfaceDereference = BlReference;
    b->GetPossibleBrightness = BlGetPossible;
    b->SetBrightness = BlSet;
    b->GetBrightness = BlGet;
    return STATUS_SUCCESS;
}

extern "C" void MwBacklightInit() { ExInitializeFastMutex(&s_blLock); }

extern "C" void MwDisplayPanelPower(bool on)
{
    if (MwDisplay::s_active) MwBacklight(on, "panel power");
}

NTSTATUS APIENTRY MwDdiSetVidPnSourceVisibility(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_SETVIDPNSOURCEVISIBILITY a)
{
    UNREFERENCED_PARAMETER(h);
    MW_TRACE_DDI();
    MwDisplay::s_visible = a->Visible != FALSE;
    if (!a->Visible && MwDisplay::s_active) {
        ExAcquireFastMutex(&MwDisplay::s_copyLock);
        ExReleaseFastMutex(&MwDisplay::s_copyLock);
    }
    if (MwDisplay::s_active) MwBacklight(a->Visible != FALSE, "source visibility");
    return STATUS_SUCCESS;
}

static void MwBoost(LONG64 q)
{
    static LONG64 last, f; static ULONG n;
    if (!f) { LARGE_INTEGER x; KeQueryPerformanceCounter(&x); f = x.QuadPart; }
    const LONG64 d = q - last; last = q;
    if (d * 1000 > f * 150) n = 0;
    if (++n == 2) { if (d * 1000 < f * 60) { if (s_boost) ExNotifyCallback(s_boost, (PVOID)600, NULL); } else n = 1; }
    if (n > 1000) n = 1000;
}

static void MwFlip(CosKmdAllocation *al, UINT segment, LONG64 address, LONG64 report)
{
    LONG64 q = KeQueryPerformanceCounter(NULL).QuadPart;
    MwStatAdd(MW_STAT_FLIPS, 1);
    MwBoost(q);
    MwStatAdd(MW_STAT_FLIP_PHASE, q - MwDisplay::s_tickQpc);
    MwDisplay::s_flipQpc = q;
    MwDisplay::s_pendingAlloc = al;
    MwDisplay::s_flipAddr = report;
    MwDisplay::s_flipSegment = segment;
    InterlockedExchange64(&MwDisplay::s_pending, address ? address : 1);
    Ev('F', segment, report, address);
    if (MwDisplay::s_active && !(g_MwFlags & 1)) KeInsertQueueDpc(&MwDisplay::s_flipDpc, NULL, NULL);
}

NTSTATUS APIENTRY MwDdiSetVidPnSourceAddress(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESS a)
{
    UNREFERENCED_PARAMETER(h);
    MwFlip((CosKmdAllocation *)a->hAllocation, a->PrimarySegment, a->PrimaryAddress.QuadPart,
           g_MwWddm24 ? MwDisplay::s_flipAddr : a->PrimaryAddress.QuadPart);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiSetVidPnSourceAddressWithMultiPlaneOverlay3(IN_CONST_HANDLE h, IN_OUT_PDXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 a)
{
    UNREFERENCED_PARAMETER(h);
    a->OutputFlags.Value = 0;
    for (UINT i = 0; a->ppPlanes && i < a->PlaneCount; i++) {
        DXGK_MULTIPLANE_OVERLAY_PLANE3 *p = a->ppPlanes[i];
        if (!p) continue;
        p->OutputFlags.Value = 0;
        if (p->LayerIndex) continue;
        const LONG64 id = p->PresentId ? (LONG64)p->PresentId : MwDisplay::s_flipAddr;
        MwDisplay::s_planeFlags = p->InputFlags.Value;
        InterlockedIncrement(&MwDisplay::s_planeFlips);
        if (p->InputFlags.Enabled && p->ContextCount && p->ppContextData && p->ppContextData[0]) {
            const DXGK_PRIMARYCONTEXTDATA *c = p->ppContextData[0];
            MwFlip((CosKmdAllocation *)c->hAllocation, c->SegmentId, c->SegmentAddress.QuadPart, id);
        } else if (!p->InputFlags.Enabled && p->PresentId) {
            MwDisplay::s_flipAddr = id;
            InterlockedExchange64(&MwDisplay::s_shown, id);
            InterlockedExchange(&MwDisplay::s_unreported, 1);
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiSetVidPnSourceAddressWithMultiPlaneOverlay(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY a)
{
    for (UINT i = 0; a->pPlanes && i < a->PlaneCount; i++) {
        const DXGK_MULTIPLANE_OVERLAY_PLANE *p = &a->pPlanes[i];
        if (!p->Enabled || p->LayerIndex) continue;
        DXGKARG_SETVIDPNSOURCEADDRESS s;
        RtlZeroMemory(&s, sizeof(s));
        s.VidPnSourceId = a->VidPnSourceId;
        s.PrimarySegment = p->AllocationSegment;
        s.PrimaryAddress = p->AllocationAddress;
        s.hAllocation = p->hAllocation;
        s.ContextCount = a->ContextCount;
        s.Flags = a->Flags;
        s.Duration = a->Duration;
        return MwDdiSetVidPnSourceAddress(h, &s);
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiUpdateMonitorLinkInfo(IN_CONST_HANDLE h, INOUT_PDXGKARG_UPDATEMONITORLINKINFO a)
{
    UNREFERENCED_PARAMETER(h);
    MW_TRACE_DDI();
    a->MonitorLinkInfo.Capabilities.Value = 0;
    a->MonitorLinkInfo.DitheringSupport.Value = 0;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiQueryVidPnHWCapability(IN_CONST_HANDLE h, INOUT_PDXGKARG_QUERYVIDPNHWCAPABILITY a)
{
    UNREFERENCED_PARAMETER(h);
    MW_TRACE_DDI();
    RtlZeroMemory(&a->VidPnHWCaps, sizeof(a->VidPnHWCaps));
    a->VidPnHWCaps.DriverRotation = 1;
    a->VidPnHWCaps.DriverColorConvert = 1;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiGetScanLine(IN_CONST_HANDLE h, INOUT_PDXGKARG_GETSCANLINE a)
{
    UNREFERENCED_PARAMETER(h);
    ULONG y = MwDisplay::s_scanOn ? MwScanLine() : 0;
    a->InVerticalBlank = MwDisplay::s_scanOn && y >= MwDisplay::Height();
    a->ScanLine = a->InVerticalBlank ? 0 : y;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiSetPalette(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_SETPALETTE a)
{
    UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(a);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiSetPointerPosition(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_SETPOINTERPOSITION a)
{
    UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(a);
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiSetPointerShape(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_SETPOINTERSHAPE a)
{
    UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(a);
    MW_TRACE_DDI();
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS APIENTRY MwDdiStopDeviceAndReleasePostDisplayOwnership(IN_CONST_PVOID ctx, D3DDDI_VIDEO_PRESENT_TARGET_ID tgt,
                                                                PDXGK_DISPLAY_INFORMATION info)
{
    UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(tgt);
    MW_TRACE_DDI();
    { static LONG once; if (!InterlockedExchange(&once, 1)) MwLogStack("poststop"); }
    MwDisplay::Stop();
    *info = MwDisplay::s_post;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiSystemDisplayEnable(IN_CONST_PVOID ctx, D3DDDI_VIDEO_PRESENT_TARGET_ID tgt,
                                           PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS flags, UINT *w, UINT *hgt, D3DDDIFORMAT *fmt)
{
    UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(tgt); UNREFERENCED_PARAMETER(flags);
    if (!MwDisplay::s_fb) return STATUS_UNSUCCESSFUL;
    MwDisplay::s_rotation = D3DKMDT_VPPR_IDENTITY;
    *w = MwDisplay::Width(); *hgt = MwDisplay::Height(); *fmt = MwDisplay::s_post.ColorFormat;
    return STATUS_SUCCESS;
}

VOID APIENTRY MwDdiSystemDisplayWrite(IN_CONST_PVOID ctx, PVOID src, UINT sw, UINT sh, UINT sstride, UINT x, UINT y)
{
    UNREFERENCED_PARAMETER(ctx);
    if (!MwDisplay::s_fb) return;
    for (UINT r = 0; r < sh && y + r < MwDisplay::Height(); r++) {
        UINT n = min(sw, MwDisplay::Width() > x ? MwDisplay::Width() - x : 0);
        RtlCopyMemory(MwDisplay::s_fb + (SIZE_T)(y + r) * MwDisplay::s_post.Pitch + x * 4, (PUCHAR)src + (SIZE_T)r * sstride, (SIZE_T)n * 4);
    }
}

NTSTATUS MwDisplayReadScreen(ULONG64 va, ULONG64 size, ULONG pitch, ULONG *w, ULONG *h, ULONG *frames, ULONG *rot)
{
    if (!MwDisplay::s_fb) return STATUS_DEVICE_NOT_READY;
    const UINT fw = MwDisplay::s_post.Width, fh = MwDisplay::s_post.Height, fp = MwDisplay::s_post.Pitch;
    *w = fw; *h = fh; *frames = (ULONG)MwDisplay::s_frames; *rot = (ULONG)MwDisplay::s_rotation;
    if (!va) return STATUS_SUCCESS;
    if (pitch < fw * 4 || size < (ULONG64)pitch * fh || size > 0x10000000ull) return STATUS_BUFFER_TOO_SMALL;
    PMDL mdl = IoAllocateMdl((PVOID)(ULONG_PTR)va, (ULONG)((ULONG64)pitch * fh), FALSE, FALSE, NULL);
    if (!mdl) return STATUS_INSUFFICIENT_RESOURCES;
    __try {
        MmProbeAndLockPages(mdl, UserMode, IoWriteAccess);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        IoFreeMdl(mdl);
        return GetExceptionCode();
    }
    PUCHAR d = (PUCHAR)MmGetSystemAddressForMdlSafe(mdl, (MM_PAGE_PRIORITY)(NormalPagePriority | MdlMappingNoExecute));
    if (d) {
        ExAcquireFastMutex(&MwDisplay::s_copyLock);
        LARGE_INTEGER limit; limit.QuadPart = -10LL * 1000 * 100;
        if (MwDisplay::s_ready) KeWaitForSingleObject(&MwDisplay::s_swapped, Executive, KernelMode, FALSE, &limit);
        for (UINT y = 0; y < fh; y++)
            RtlCopyMemory(d + (SIZE_T)y * pitch, MwDisplay::s_fb + (SIZE_T)y * fp, (SIZE_T)fw * 4);
        ExReleaseFastMutex(&MwDisplay::s_copyLock);
    }
    MmUnlockPages(mdl);
    IoFreeMdl(mdl);
    return d ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

}
