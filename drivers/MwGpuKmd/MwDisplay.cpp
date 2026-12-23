// MwGpuKmd: the display half. DWM composes on the adapter that owns the display, so for Windows to draw its
// desktop on the PowerVR this driver has to own the screen too. It takes over the boot framebuffer that UEFI
// left (DxgkCbAcquirePostDisplayOwnership), reports one internal panel with that one mode, and shows a flipped
// primary by copying it into the framebuffer on a thread (rotating it when the desktop is rotated). A 60 Hz timer
// stands in for vsync and reports which primary is on screen, which completes the flips.
// Off unless the service key has MwDisplay = 1, and it needs GraphicsDrivers\DisableAutoAcpiPostDeivce = 0 (else
// dxgkrnl gives the boot framebuffer to Basic Display and the POST ownership call fails).
// SPDX-License-Identifier: MIT
#include "CosKmd.h"
#include "MwLog.h"
#include "CosKmdAdapter.h"
#include "CosKmdAllocation.h"
#include "MwPresent.h"
#include "MwGpuHw.h"
#include "MwUapi.h"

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

    static UINT Width() { return s_post.Width; }
    static UINT Height() { return s_post.Height; }

    static NTSTATUS Start(CosKmAdapter *a, ULONG *sources, ULONG *children);
    static void Stop();
    static void CopyThread(PVOID);
    static void TimerDpc(PKDPC, PVOID, PVOID, PVOID);
    static void FlipDpc(PKDPC, PVOID, PVOID, PVOID);
    static BOOLEAN NotifyVsync(PVOID);
    static void Show(LONG64 addr, CosKmdAllocation *alloc);
    static PUCHAR MapAllocation(CosKmdAllocation *al, PMDL *mdl, UINT *pitch, UINT *w, UINT *h);
    static void RunPresent(const MW_PRESENT_OP *op);
    static NTSTATUS AddSourceMode(const DXGK_VIDPN_INTERFACE *vi, D3DKMDT_HVIDPN hVidPn, D3DDDI_VIDEO_PRESENT_SOURCE_ID src, bool rotated);
    static NTSTATUS AddTargetMode(const DXGK_VIDPN_INTERFACE *vi, D3DKMDT_HVIDPN hVidPn, D3DDDI_VIDEO_PRESENT_TARGET_ID tgt);
};

bool             MwDisplay::s_enabled;
bool             MwDisplay::s_active;
CosKmAdapter    *MwDisplay::s_adapter;
DXGK_DISPLAY_INFORMATION MwDisplay::s_post;
PUCHAR           MwDisplay::s_fb;
D3DKMDT_VIDPN_PRESENT_PATH_ROTATION MwDisplay::s_rotation = D3DKMDT_VPPR_IDENTITY;
UINT             MwDisplay::s_srcWidth, MwDisplay::s_srcHeight;
bool             MwDisplay::s_visible = true, MwDisplay::s_committed;
bool             MwDisplay::s_vsyncOn;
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

NTSTATUS MwDisplay::Start(CosKmAdapter *a, ULONG *sources, ULONG *children)
{
    s_adapter = a;
    MwLogModules();
    if (!s_enabled) return STATUS_SUCCESS;

    const DXGKRNL_INTERFACE *dx = a->GetDxgkInterface();
    RtlZeroMemory(&s_post, sizeof(s_post));
    NTSTATUS st = dx->DxgkCbAcquirePostDisplayOwnership(dx->DeviceHandle, &s_post);
    MwLog("MwGpuKmd: display: POST ownership -> %x, %ux%u pitch %u format %u at %llx, target %u\n", (ULONG)st,
          s_post.Width, s_post.Height, s_post.Pitch, (ULONG)s_post.ColorFormat, (ULONG64)s_post.PhysicAddress.QuadPart,
          s_post.TargetId);
    if (s_post.TargetId == D3DDDI_ID_UNINITIALIZED) s_post.TargetId = 0;
    if (!NT_SUCCESS(st) || s_post.Width == 0 || s_post.Height == 0 || s_post.PhysicAddress.QuadPart == 0) {
        MwLog("MwGpuKmd: display: no boot framebuffer, staying render-only\n");
        return STATUS_SUCCESS;
    }
    s_fb = (PUCHAR)MmMapIoSpaceEx(s_post.PhysicAddress, (SIZE_T)s_post.Pitch * s_post.Height,
                                  PAGE_READWRITE | PAGE_WRITECOMBINE);
    if (!s_fb) {
        MwLog("MwGpuKmd: display: framebuffer map failed\n");
        return STATUS_SUCCESS;
    }
    s_srcWidth = s_post.Width;
    s_srcHeight = s_post.Height;

    KeInitializeEvent(&s_wake, SynchronizationEvent, FALSE);
    ExInitializeFastMutex(&s_copyLock);
    KeInitializeDpc(&s_flipDpc, FlipDpc, NULL);
    s_stop = 0;
    HANDLE h;
    st = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, CopyThread, NULL);
    if (NT_SUCCESS(st)) {
        ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&s_thread, NULL);
        ZwClose(h);
    }
    KeInitializeDpc(&s_timerDpc, TimerDpc, NULL);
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
}

static ULONG MwBytesPerPixel() { return 4; }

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
            MwLog("MwGpuKmd: display: flip to segment %u address %llx, allocation %p (aperture page %lld, pitch %u): copy from page %llu\n",
                  s_flipSegment, (ULONG64)s_flipAddr, alloc,
                  (alloc && alloc->m_magic == CosAllocationExchange::kMagic) ? (LONG64)alloc->m_mwAperturePage - 1 : -2LL,
                  (alloc && alloc->m_magic == CosAllocationExchange::kMagic) ? alloc->m_mip0Info.PhysicalWidth : 0, first);
    }
    if (!fromAlloc && addr < (LONG64)COS_APERTURE_SEGMENT_BASE_ADDRESS) {
        static LONG once; if (!InterlockedExchange(&once, 1)) MwLog("MwGpuKmd: display: flip with no aperture place known, not shown\n");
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
        static LONG once; if (!InterlockedExchange(&once, 1)) MwLog("MwGpuKmd: display: flip address %llx outside the aperture\n", (ULONG64)addr);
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
            MwLog("MwGpuKmd: display: source %d: %lu of %lu samples not black, xor %08lx, or %08lx; [0] %08lx mid %08lx, "
                  "pfn %llx\n", k, lit, total, x0r, any, *(const ULONG *)src,
                  *(const ULONG *)(src + (SIZE_T)(sh / 2) * srcPitch + (sw / 2) * 4), (ULONG64)pfn[0]);
        }
        const UINT fw = s_post.Width, fh = s_post.Height, fp = s_post.Pitch;
        switch (sw == fw && sh == fh ? D3DKMDT_VPPR_IDENTITY : s_rotation) {
        default:
            for (UINT y = 0; y < fh && y < sh; y++)
                RtlCopyMemory(s_fb + (SIZE_T)y * fp, src + (SIZE_T)y * srcPitch, (SIZE_T)min(fw, sw) * 4);
            break;
        case D3DKMDT_VPPR_ROTATE180:
            for (UINT y = 0; y < fh && y < sh; y++) {
                ULONG *d = (ULONG *)(s_fb + (SIZE_T)(fh - 1 - y) * fp);
                const ULONG *s = (const ULONG *)(src + (SIZE_T)y * srcPitch);
                for (UINT x = 0; x < fw && x < sw; x++) d[fw - 1 - x] = s[x];
            }
            break;
        case D3DKMDT_VPPR_ROTATE90:
            for (UINT y = 0; y < fh; y++) {
                ULONG *d = (ULONG *)(s_fb + (SIZE_T)y * fp);
                for (UINT x = 0; x < fw; x++) {
                    UINT sx = y, sy = fw - 1 - x;
                    d[x] = (sx < sw && sy < sh) ? *(const ULONG *)(src + (SIZE_T)sy * srcPitch + sx * 4) : 0;
                }
            }
            break;
        case D3DKMDT_VPPR_ROTATE270:
            for (UINT y = 0; y < fh; y++) {
                ULONG *d = (ULONG *)(s_fb + (SIZE_T)y * fp);
                for (UINT x = 0; x < fw; x++) {
                    UINT sx = fh - 1 - y, sy = x;
                    d[x] = (sx < sw && sy < sh) ? *(const ULONG *)(src + (SIZE_T)sy * srcPitch + sx * 4) : 0;
                }
            }
            break;
        }
        MmUnmapLockedPages(src, mdl);
    }
    IoFreeMdl(mdl);
}

PUCHAR MwDisplay::MapAllocation(CosKmdAllocation *al, PMDL *pm, UINT *pitch, UINT *w, UINT *h)
{
    *pm = NULL;
    if (!al || al->m_magic != CosAllocationExchange::kMagic) return NULL;
    LONG64 page = al->m_mwAperturePage;
    if (page <= 0) return NULL;
    CosKmAdapter *a = s_adapter;
    *w = al->m_mip0Info.TexelWidth;
    *h = al->m_mip0Info.TexelHeight;
    *pitch = al->m_mip0Info.PhysicalWidth * 4;
    SIZE_T bytes = (SIZE_T)*pitch * *h;
    ULONG first = (ULONG)(page - 1), pages = (ULONG)((bytes + PAGE_SIZE - 1) >> PAGE_SHIFT);
    if (!pages || (ULONG64)first + pages > a->m_aperturePageCount) return NULL;
    PMDL mdl = IoAllocateMdl(NULL, pages << PAGE_SHIFT, FALSE, FALSE, NULL);
    if (!mdl) return NULL;
    PPFN_NUMBER pfn = MmGetMdlPfnArray(mdl);
    for (ULONG i = 0; i < pages; i++) {
        pfn[i] = a->m_aperturePageTable[first + i];
        if (!pfn[i]) { IoFreeMdl(mdl); return NULL; }
    }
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
    PUCHAR d = MapAllocation(op->Dst, &dm, &dp, &dw, &dh);
    PUCHAR s = op->Fill ? NULL : MapAllocation(op->Src, &sm, &sp, &sw, &sh);
    if (!d || (!op->Fill && !s)) {
        if (n <= 8) MwLog("MwGpuKmd: present run %d: %s not mapped (dst %p page %lld, src %p page %lld)\n", n,
                          op->Fill ? "fill" : "blt", op->Dst, op->Dst ? op->Dst->m_mwAperturePage : 0, op->Src,
                          op->Src ? op->Src->m_mwAperturePage : 0);
        MwUnmap(d, dm); MwUnmap(s, sm);
        return;
    }
    RECT one = op->DstRect;
    const RECT *rects = op->NumRects ? op->Rects : &one;
    ULONG count = op->NumRects ? op->NumRects : 1;
    LONG srcW = op->SrcRect.right - op->SrcRect.left, srcH = op->SrcRect.bottom - op->SrcRect.top;
    LONG dstW = op->DstRect.right - op->DstRect.left, dstH = op->DstRect.bottom - op->DstRect.top;
    bool same = srcW == dstW && srcH == dstH;
    for (ULONG i = 0; i < count; i++) {
        LONG x0 = MwClampL(rects[i].left, 0, (LONG)dw), x1 = MwClampL(rects[i].right, 0, (LONG)dw);
        LONG y0 = MwClampL(rects[i].top, 0, (LONG)dh), y1 = MwClampL(rects[i].bottom, 0, (LONG)dh);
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
    if (n <= 8 || (n % 500) == 0)
        MwLog("MwGpuKmd: present run %d: %s into %ux%u (primary %u), %u rects\n", n, op->Fill ? "fill" : "blt", dw,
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
    MwLog("MwGpuKmd: ccd: ext %p type %x adapter %p state(+c8) %x display(+bc8) %p render(+bd0) %p "
          "sources(+60) %x targets(+68,+78,+28) %p iso(+127c) %x:%x\n", ext, MwU32At(ext, 0x14), ad, MwU32At(ad, 0xc8),
          disp, rend, MwU32At(disp, 0x60), MwPtrAt(p78, 0x28), MwU32At(ad, 0x127c), MwU32At(ad, 0x1280));
}

void MwDisplay::CopyThread(PVOID)
{
    LONG dumps = 0;
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY + 2);
    for (;;) {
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
        const bool late = (g_MwFlags & 1) != 0;
        if (!late) {
            InterlockedExchange64(&s_shown, flip);
            InterlockedExchange(&s_unreported, 1);
        }
        LONG64 q = KeQueryPerformanceCounter(NULL).QuadPart;
        ExAcquireFastMutex(&s_copyLock);
        if (s_visible) Show(addr, alloc);
        ExReleaseFastMutex(&s_copyLock);
        MwStatAdd(MW_STAT_SHOWS, 1);
        MwStatAdd(MW_STAT_SHOW_TIME, KeQueryPerformanceCounter(NULL).QuadPart - q);
        if (late) {
            InterlockedExchange64(&s_shown, flip);
            InterlockedExchange(&s_unreported, 1);
        }
        LONG n = InterlockedIncrement(&s_frames);
        if (n <= 3 || (n % 600) == 0)
            MwLog("MwGpuKmd: display: frame %d from %llx (%ux%u, rotation %u, vsync %s)\n", n, (ULONG64)s_flipAddr, s_srcWidth,
                  s_srcHeight, (ULONG)s_rotation, s_vsyncOn ? "on" : "off");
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

void MwDisplay::TimerDpc(PKDPC, PVOID, PVOID, PVOID)
{
    if (!s_active) return;
    s_tickQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    MwStatAdd(MW_STAT_TICKS, 1);
    if (s_pending) KeSetEvent(&s_wake, 0, FALSE);
    if (!s_vsyncOn && !InterlockedExchange(&s_unreported, 0)) return;
    if (s_unreported || !s_vsyncOn) {
        LONG64 q = InterlockedExchange64(&s_flipQpc, 0);
        if (q) MwStatAdd(MW_STAT_FLIP_REPORT, s_tickQpc - q);
    }
    if (s_vsyncOn) InterlockedExchange(&s_unreported, 0);
    RtlZeroMemory(&s_vsyncData, sizeof(s_vsyncData));
    s_vsyncData.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
    s_vsyncData.CrtcVsync.VidPnTargetId = s_post.TargetId;
    s_vsyncData.CrtcVsync.PhysicalAddress.QuadPart = s_shown;
    s_vsyncData.CrtcVsync.PhysicalAdapterMask = 1;
    const DXGKRNL_INTERFACE *dx = s_adapter->GetDxgkInterface();
    BOOLEAN ret;
    dx->DxgkCbSynchronizeExecution(dx->DeviceHandle, NotifyVsync, NULL, 0, &ret);
    dx->DxgkCbQueueDpc(dx->DeviceHandle);
}

enum { MW_HFP = 8, MW_HSYNC = 8, MW_HBP = 16, MW_VFP = 4, MW_VSYNC = 4, MW_VBP = 8 };
static UINT MwHTotal(UINT w) { return w + MW_HFP + MW_HSYNC + MW_HBP; }
static UINT MwVTotal(UINT h) { return h + MW_VFP + MW_VSYNC + MW_VBP; }
static ULONG MwPixelClock10k(UINT w, UINT h) { return (ULONG)(((ULONGLONG)MwHTotal(w) * MwVTotal(h) * 60 + 9999) / 10000); }

static void MwFillSignal(D3DKMDT_VIDEO_SIGNAL_INFO *s, UINT w, UINT h)
{
    ULONGLONG rate = (ULONGLONG)MwPixelClock10k(w, h) * 10000;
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
    ULONG clk = MwPixelClock10k(w, h);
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
    D3DKMDT_VIDPN_TARGET_MODE *m;
    st = ti->pfnCreateNewModeInfo(hSet, &m);
    if (NT_SUCCESS(st)) {
        MwFillSignal(&m->VideoSignalInfo, Width(), Height());
        m->Preference = D3DKMDT_MP_PREFERRED;
        st = ti->pfnAddMode(hSet, m);
        if (!NT_SUCCESS(st)) ti->pfnReleaseModeInfo(hSet, m);
    }
    if (NT_SUCCESS(st)) st = vi->pfnAssignTargetModeSet(hVidPn, tgt, hSet);
    if (!NT_SUCCESS(st)) vi->pfnReleaseTargetModeSet(hVidPn, hSet);
    return st;
}

static D3DKMDT_VIDPN_PRESENT_PATH_ROTATION MwBaseRotation(D3DKMDT_VIDPN_PRESENT_PATH_ROTATION r) { return r; }

extern "C" {

NTSTATUS MwDisplayStart(CosKmAdapter *a, ULONG *sources, ULONG *children) { return MwDisplay::Start(a, sources, children); }
void MwDisplayStop() { MwDisplay::Stop(); }
bool MwDisplayActive() { return MwDisplay::s_active; }
void MwDisplaySetEnabled(bool on) { MwDisplay::s_enabled = on; }
void MwDisplayVsync(bool on)
{
    static volatile LONG n;
    if (MwDisplay::s_vsyncOn != on && InterlockedIncrement(&n) <= 40)
        MwLog("MwGpuKmd: display: vsync interrupt %s (pending flip %llx, shown %llx, unreported %u)\n", on ? "on" : "off",
              (ULONG64)MwDisplay::s_pending, (ULONG64)MwDisplay::s_shown, (ULONG)MwDisplay::s_unreported);
    MwDisplay::s_vsyncOn = on;
}

void MwDisplayLogState(const char *why)
{
    MwLog("MwGpuKmd: display (%s): vsync %s, pending flip %llx, last flip address %llx, shown %llx, unreported %u, frames %d\n",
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
    rel[0].ChildCapabilities.Type.VideoOutput.InterfaceTechnology = D3DKMDT_VOT_HDMI;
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
    MwLog("MwGpuKmd: display: device descriptor for %u, offset %u length %u\n", uid, off, len);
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
    D3DKMDT_MONITOR_SOURCE_MODE *m;
    NTSTATUS st = a->pMonitorSourceModeSetInterface->pfnCreateNewModeInfo(a->hMonitorSourceModeSet, &m);
    if (!NT_SUCCESS(st)) return st;
    MwFillSignal(&m->VideoSignalInfo, MwDisplay::Width(), MwDisplay::Height());
    m->ColorBasis = D3DKMDT_CB_SRGB;
    m->ColorCoeffDynamicRanges.FirstChannel = 8;
    m->ColorCoeffDynamicRanges.SecondChannel = 8;
    m->ColorCoeffDynamicRanges.ThirdChannel = 8;
    m->ColorCoeffDynamicRanges.FourthChannel = 0;
    m->Origin = D3DKMDT_MCO_DRIVER;
    m->Preference = D3DKMDT_MP_PREFERRED;
    st = a->pMonitorSourceModeSetInterface->pfnAddMode(a->hMonitorSourceModeSet, m);
    MwLog("MwGpuKmd: display: monitor mode %ux%u -> %x\n", MwDisplay::Width(), MwDisplay::Height(), (ULONG)st);
    { static LONG once; if (!InterlockedExchange(&once, 1)) MwLogStack("monitormodes"); }
    if (!NT_SUCCESS(st) && st != STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
        a->pMonitorSourceModeSetInterface->pfnReleaseModeInfo(a->hMonitorSourceModeSet, m);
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
    a->IsVidPnSupported = ok;
    static volatile LONG asked;
    if ((askedRotation > 1 && askedRotation < 255) || askedW > askedH)
        if (InterlockedIncrement(&asked) <= 40)
            MwLog("MwGpuKmd: display: asked for %ux%u rotation %u: %s\n", askedW, askedH, askedRotation, ok ? "yes" : "no");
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
        D3DKMDT_HVIDPNSOURCEMODESET hS; const DXGK_VIDPNSOURCEMODESET_INTERFACE *si;
        if (NT_SUCCESS(vi->pfnAcquireSourceModeSet(a->hConstrainingVidPn, p->VidPnSourceId, &hS, &si))) {
            const D3DKMDT_VIDPN_SOURCE_MODE *m = NULL;
            NTSTATUS ps = si->pfnAcquirePinnedModeInfo(hS, &m);
            if (m) si->pfnReleaseModeInfo(hS, m);
            vi->pfnReleaseSourceModeSet(a->hConstrainingVidPn, hS);
            if (ps != STATUS_SUCCESS || !m)
                MwDisplay::AddSourceMode(vi, a->hConstrainingVidPn, p->VidPnSourceId, false);
        }
        D3DKMDT_HVIDPNTARGETMODESET hT; const DXGK_VIDPNTARGETMODESET_INTERFACE *tsi;
        if (NT_SUCCESS(vi->pfnAcquireTargetModeSet(a->hConstrainingVidPn, p->VidPnTargetId, &hT, &tsi))) {
            const D3DKMDT_VIDPN_TARGET_MODE *m = NULL;
            NTSTATUS ps = tsi->pfnAcquirePinnedModeInfo(hT, &m);
            if (m) tsi->pfnReleaseModeInfo(hT, m);
            vi->pfnReleaseTargetModeSet(a->hConstrainingVidPn, hT);
            if (ps != STATUS_SUCCESS || !m)
                MwDisplay::AddTargetMode(vi, a->hConstrainingVidPn, p->VidPnTargetId);
        }
        D3DKMDT_VIDPN_PRESENT_PATH np = *p;
        bool upd = false;
        if (np.ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED) {
            RtlZeroMemory(&np.ContentTransformation.ScalingSupport, sizeof(np.ContentTransformation.ScalingSupport));
            np.ContentTransformation.ScalingSupport.Identity = 1;
            upd = true;
        }
        if (np.ContentTransformation.Rotation == D3DKMDT_VPPR_UNPINNED) {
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
    if (n == 0) { MwDisplay::s_committed = false; MwLog("MwGpuKmd: display: commit, no path\n"); return STATUS_SUCCESS; }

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
    MwDisplay::s_rotation = (rot == D3DKMDT_VPPR_UNINITIALIZED || rot == D3DKMDT_VPPR_UNPINNED) ? D3DKMDT_VPPR_IDENTITY : rot;
    MwLog("MwGpuKmd: display: commit %ux%u rotation %u\n", MwDisplay::s_srcWidth, MwDisplay::s_srcHeight, (ULONG)MwDisplay::s_rotation);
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

NTSTATUS APIENTRY MwDdiSetVidPnSourceVisibility(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_SETVIDPNSOURCEVISIBILITY a)
{
    UNREFERENCED_PARAMETER(h);
    MW_TRACE_DDI();
    MwDisplay::s_visible = a->Visible != FALSE;
    if (!a->Visible && MwDisplay::s_active) {
        ExAcquireFastMutex(&MwDisplay::s_copyLock);
        ExReleaseFastMutex(&MwDisplay::s_copyLock);
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiSetVidPnSourceAddress(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESS a)
{
    UNREFERENCED_PARAMETER(h);
    LONG64 q = KeQueryPerformanceCounter(NULL).QuadPart;
    MwStatAdd(MW_STAT_FLIPS, 1);
    MwStatAdd(MW_STAT_FLIP_PHASE, q - MwDisplay::s_tickQpc);
    MwDisplay::s_flipQpc = q;
    MwDisplay::s_pendingAlloc = (CosKmdAllocation *)a->hAllocation;
    MwDisplay::s_flipAddr = a->PrimaryAddress.QuadPart;
    MwDisplay::s_flipSegment = a->PrimarySegment;
    InterlockedExchange64(&MwDisplay::s_pending, a->PrimaryAddress.QuadPart ? a->PrimaryAddress.QuadPart : 1);
    if (MwDisplay::s_active && !(g_MwFlags & 1)) KeInsertQueueDpc(&MwDisplay::s_flipDpc, NULL, NULL);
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
    LARGE_INTEGER t = KeQueryPerformanceCounter(NULL);
    (void)t;
    a->InVerticalBlank = FALSE;
    a->ScanLine = 0;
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
    if (d)
        for (UINT y = 0; y < fh; y++)
            RtlCopyMemory(d + (SIZE_T)y * pitch, MwDisplay::s_fb + (SIZE_T)y * fp, (SIZE_T)fw * 4);
    MmUnlockPages(mdl);
    IoFreeMdl(mdl);
    return d ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

}
