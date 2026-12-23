/*
 * MwGpuKmd hardware side: the PowerVR BXM-8-256 power-on and firmware boot that drivers/MwGpu (KMDF test driver)
 * proved out, shared source: GpuCore.c (MwGpuDxe), drivers/MwGpu/GpuFw.c and GpuMem.c. C, not C++, because those
 * files are C written for the DDK headers in drivers/MwGpu/ddk.
 *
 * The WDDM side (Cos*.cpp) calls MwHwStart at adapter start / D0, MwHwStop at adapter stop / leaving D0,
 * MwHwInterrupt from DxgkDdiInterruptRoutine and MwHwDpc from DxgkDdiDpcRoutine. Nothing is submitted to the GPU
 * yet: the firmware boots, takes health checks and powers off cleanly.
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 */
#include <ntddk.h>
#include "MwLog.h"
#include "MwGpuHw.h"

#define TAG 'hGwM'
#define Log MwLog

static PVOID MapPa(ULONG64 pa, SIZE_T len)
{
    PHYSICAL_ADDRESS p;
    p.QuadPart = (LONGLONG)pa;
    return MmMapIoSpaceEx(p, len, PAGE_READWRITE | PAGE_NOCACHE);
}

typedef char          CHAR8;
typedef ULONG_PTR     UINTN;
typedef LONG_PTR      INTN;
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof (a) / sizeof ((a)[0]))
#endif

typedef struct { ULONG64 Pa; ULONG Len; PUCHAR Va; } MW_WINDOW;
static MW_WINDOW g_Win[] = {
    { 0x13000000, 0x100000, NULL },
    { 0x1C001000, 0x1000,   NULL },
    { 0x10001000, 0x1000,   NULL },
    { 0x13F91000, 0x1000,   NULL },
    { 0x13FA0000, 0x1000,   NULL },
    { 0x13FBF000, 0x1000,   NULL },
    { 0x1021C000, 0x1000,   NULL },
    { 0x10270000, 0x1000,   NULL },
    { 0x10351000, 0x1000,   NULL },
};
#define WIN_RGX 0

static volatile ULONG *GpuReg(UINT64 pa)
{
    ULONG i;
    for (i = 0; i < ARRAY_SIZE(g_Win); i++) {
        if (pa >= g_Win[i].Pa && pa < g_Win[i].Pa + g_Win[i].Len && g_Win[i].Va) {
            return (volatile ULONG *)(g_Win[i].Va + (pa - g_Win[i].Pa));
        }
    }
    Log("MwGpuKmd: no mapping for %llx\n", pa);
    return NULL;
}

static UINT32 GpuRd32(UINT64 pa)            { volatile ULONG *r = GpuReg(pa); return r ? READ_REGISTER_ULONG(r) : 0; }
static VOID   GpuWr32(UINT64 pa, UINT32 v)  { volatile ULONG *r = GpuReg(pa); if (r) WRITE_REGISTER_ULONG(r, v); }
static VOID   GpuStall(UINT32 us)
{
    while (us > 1000) { KeStallExecutionProcessor(1000); us -= 1000; }
    KeStallExecutionProcessor(us);
}

#define STATIC          static
#define GPU_NO_PMIC
#define GPU_R32(pa)     GpuRd32 (pa)
#define GPU_W32(pa, v)  GpuWr32 ((pa), (v))
#define GPU_STALL(us)   GpuStall (us)
#define GPU_LOG(x)      Log x
#define GPU_MEMCPY(d, s, n) RtlCopyMemory ((d), (s), (n))
#define GPU_MEMSET(d, v, n) RtlFillMemory ((d), (n), (UCHAR)(v))
#define GPU_BARRIER()   __dsb (_ARM64_BARRIER_SY)
#pragma warning(disable: 4505)
#pragma warning(disable: 4201 4214)
#include "..\..\uefi\Platforms\Motorola\cancunnPkg\Drivers\MwGpuDxe\GpuCore.c"
#pragma warning(push)
#pragma warning(disable: 4200 4214 4100 4127 4324)
#include "..\MwGpu\GpuFw.c"
#include "..\MwGpu\GpuMem.c"
static BOOLEAN KccbYield(VOID);
#include "..\MwGpu\GpuJob.c"
#include "..\MwGpu\GpuReplay.c"
#include "..\MwGpu\GpuRender.c"
#include "MwUapi.h"
#pragma warning(pop)

static GPU_FW  g_Fw;
static PUCHAR  g_FwImage;
static ULONG   g_FwImageLen;
static volatile LONG g_Powered;
static volatile LONG g_FwRunning;
static ULONG64 g_Bvnc;
static GPU_MEMCTX g_JobMem;
static GPU_JOBCTX g_Job;
static GPU_BLOCK g_Pb[2048];
static volatile LONG g_FlIds;
static struct {
    GPU_FREELIST F;
    PMDL         Mdl;
    PVOID        Map;
    PUCHAR       Sys;
    ULONG        Gen;
    PVOID        Owner;
    USHORT       Pb[32];
    ULONG        NPb;
    BOOLEAN      Global;
} g_Fl[1024];
static VOID FlUnmap(ULONG k);
static struct {
    IMG_UINT32   FwAddr[GPU_NUM_RTDATAS], Off3[1 + GPU_NUM_RTDATAS];
    PVOID        Owner;
    ULONG        Gen;
} g_Hwrt[1024];
static volatile LONG g_GrowReq[8];
static VOID KccbLock(VOID);
static VOID KccbUnlock(VOID);
static GPU_REPLAY g_Rp;
static volatile LONG g_Irqs, g_IrqsOurs;
volatile LONG64 g_MwStats[16];
volatile LONG g_MwFlags;
static volatile LONG g_FwGen;

static BOOLEAN FwAllocBlock(GPU_BLOCK *b, ULONG size)
{
    PHYSICAL_ADDRESS lo, hi, bound;
    lo.QuadPart = 0;
    hi.QuadPart = 0xFFFFFFFFLL;
    bound.QuadPart = 0;
    b->Va = (IMG_UINT8 *)MmAllocateContiguousMemorySpecifyCache(size, lo, hi, bound, MmWriteCombined);
    if (!b->Va) return FALSE;
    b->Pa = (IMG_UINT64)MmGetPhysicalAddress(b->Va).QuadPart;
    b->Size = size;
    return TRUE;
}

static VOID FwFreeBlock(GPU_BLOCK *b)
{
    if (b->Va) MmFreeContiguousMemorySpecifyCache(b->Va, b->Size, MmWriteCombined);
    b->Va = NULL;
}

static VOID FwFree(VOID)
{
    FwFreeBlock(&g_Fw.Main);
    FwFreeBlock(&g_Fw.Cfg);
    FwFreeBlock(&g_Fw.Pt);
    FwFreeBlock(&g_JobMem.Tables);
    FwFreeBlock(&g_Rp.Mem.Tables);
    for (ULONG k = 0; k < ARRAY_SIZE(g_Pb); k++) FwFreeBlock(&g_Pb[k]);
    FwFreeBlock(&g_Rp.Data);
    if (g_FwImage) ExFreePoolWithTag(g_FwImage, TAG);
    g_FwImage = NULL;
}

static NTSTATUS ReadWholeFile(PCWSTR path, ULONG minLen, ULONG maxLen, PUCHAR *pBuf, ULONG *pLen)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    FILE_STANDARD_INFORMATION info;
    HANDLE h;
    NTSTATUS s;
    PUCHAR buf = NULL;
    ULONG len = 0;

    RtlInitUnicodeString(&name, path);
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    s = ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                     FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(s)) return s;
    s = ZwQueryInformationFile(h, &io, &info, sizeof(info), FileStandardInformation);
    if (NT_SUCCESS(s) && (info.EndOfFile.QuadPart < minLen || info.EndOfFile.QuadPart > maxLen)) s = STATUS_INVALID_IMAGE_FORMAT;
    if (NT_SUCCESS(s)) {
        len = (ULONG)info.EndOfFile.QuadPart;
        buf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, len, TAG);
        s = buf ? ZwReadFile(h, NULL, NULL, NULL, &io, buf, len, NULL, NULL) : STATUS_NO_MEMORY;
        if (NT_SUCCESS(s) && io.Information != len) s = STATUS_END_OF_FILE;
    }
    ZwClose(h);
    if (!NT_SUCCESS(s)) { if (buf) ExFreePoolWithTag(buf, TAG); return s; }
    *pBuf = buf;
    *pLen = len;
    return STATUS_SUCCESS;
}

static VOID RunReplay(VOID)
{
    static const PCWSTR names[] = { L"\\SystemRoot\\System32\\drivers\\mwjob.bin",
                                    L"\\SystemRoot\\System32\\drivers\\mwjob2.bin",
                                    L"\\SystemRoot\\System32\\drivers\\mwjob3.bin" };
    ULONG n;

    for (n = 0; n < ARRAY_SIZE(names); n++) {
        PUCHAR img;
        ULONG len, need;
        if (!NT_SUCCESS(ReadWholeFile(names[n], sizeof(GPU_RP_HDR), 0x2000000, &img, &len))) continue;
        need = GpuReplayDataSize(img, len);
        Log("MwGpuKmd: replay %u: file %u bytes, %u KiB of GPU memory\n", n + 1, len, need >> 10);
        if (need != 0 && (g_Rp.Data.Va == NULL || g_Rp.Data.Size < need)) {
            FwFreeBlock(&g_Rp.Data);
            if (!FwAllocBlock(&g_Rp.Data, (need + 0xFFF) & ~0xFFFu)) need = 0;
        }
        if (need != 0 && (g_Rp.Mem.Tables.Va != NULL || FwAllocBlock(&g_Rp.Mem.Tables, GPU_RP_TABLES))) {
            Log("MwGpuKmd: replay %u %s\n", n + 1, GpuReplayRun(&g_Rp, &g_Fw, img, len, 2 + n) ? "MATCHES" : "does not match");
        } else {
            Log("MwGpuKmd: replay: bad file or no memory\n");
        }
        ExFreePoolWithTag(img, TAG);
    }
}

static BOOLEAN FwLoad(VOID)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\SystemRoot\\System32\\drivers\\rgx.fw");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    FILE_STANDARD_INFORMATION info;
    HANDLE h;
    NTSTATUS s;

    if (g_FwImage) return TRUE;
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    s = ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                     FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(s)) { Log("MwGpuKmd: no rgx.fw (%x), firmware not started\n", s); return FALSE; }
    s = ZwQueryInformationFile(h, &io, &info, sizeof(info), FileStandardInformation);
    if (NT_SUCCESS(s) && (info.EndOfFile.QuadPart < 0x2000 || info.EndOfFile.QuadPart > 0x100000)) s = STATUS_INVALID_IMAGE_FORMAT;
    if (NT_SUCCESS(s)) {
        g_FwImageLen = (ULONG)info.EndOfFile.QuadPart;
        g_FwImage = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, g_FwImageLen, TAG);
        s = g_FwImage ? ZwReadFile(h, NULL, NULL, NULL, &io, g_FwImage, g_FwImageLen, NULL, NULL) : STATUS_NO_MEMORY;
        if (NT_SUCCESS(s) && io.Information != g_FwImageLen) s = STATUS_END_OF_FILE;
    }
    ZwClose(h);
    if (!NT_SUCCESS(s)) { Log("MwGpuKmd: reading rgx.fw failed (%x)\n", s); FwFree(); return FALSE; }
    if (!FwAllocBlock(&g_Fw.Main, GPU_FW_MAIN_SIZE) || !FwAllocBlock(&g_Fw.Cfg, GPU_FW_CFG_SIZE) ||
        !FwAllocBlock(&g_Fw.Pt, GPU_FW_PT_SIZE)) {
        Log("MwGpuKmd: can't allocate firmware memory\n");
        FwFree();
        return FALSE;
    }
    Log("MwGpuKmd: rgx.fw %u bytes; firmware memory main %llx config %llx tables %llx\n", g_FwImageLen, g_Fw.Main.Pa,
        g_Fw.Cfg.Pa, g_Fw.Pt.Pa);
    return TRUE;
}

static ULONG Rgx(ULONG off) { return READ_REGISTER_ULONG((volatile ULONG *)(g_Win[WIN_RGX].Va + off)); }
static VOID  RgxW(ULONG off, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(g_Win[WIN_RGX].Va + off), v); }

static BOOLEAN MapWindows(VOID)
{
    ULONG i;
    for (i = 0; i < ARRAY_SIZE(g_Win); i++) {
        if (!g_Win[i].Va) g_Win[i].Va = (PUCHAR)MapPa(g_Win[i].Pa, g_Win[i].Len);
        if (!g_Win[i].Va) { Log("MwGpuKmd: can't map %llx\n", g_Win[i].Pa); return FALSE; }
    }
    return TRUE;
}

NTSTATUS MwHwStart(VOID)
{
    ULONG lo, hi, i;

    if (g_Powered) return STATUS_SUCCESS;
    if (!MapWindows()) return STATUS_INSUFFICIENT_RESOURCES;
    GpuLogState("start, as found");
    if (!GpuPowerOn(390)) {
        GpuLogState("power-on failed");
        GpuPowerOff();
        return STATUS_DEVICE_NOT_CONNECTED;
    }
    if (!GpuMtcmos(GPU_SPM_MFG2, "MFG2", FALSE, TRUE)) Log("MwGpuKmd: MFG2 didn't come up, MFG1 only\n");
    lo = Rgx(RGX_CR_CORE_ID);
    hi = Rgx(RGX_CR_CORE_ID + 4);
    g_Bvnc = ((ULONG64)hi << 32) | lo;
    Log("MwGpuKmd: GPU on, BVNC %u.%u.%u.%u\n", hi >> 16, hi & 0xFFFF, lo >> 16, lo & 0xFFFF);
    if ((hi >> 16) != 35 || (lo >> 16) != 408) {
        Log("MwGpuKmd: unexpected core id, powering off\n");
        GpuPowerOff();
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    InterlockedExchange(&g_Powered, 1);

    mGpuFwYield = NULL;
    if (FwLoad()) {
        for (i = 0; i < 2 && !g_FwRunning; i++) {
            if (!GpuFwPrepare(&g_Fw, g_FwImage, g_FwImageLen)) { Log("MwGpuKmd: firmware image preparation failed\n"); break; }
            if (GpuFwStart(&g_Fw, 1000, i == 1)) { InterlockedIncrement(&g_FwGen); InterlockedExchange(&g_FwRunning, 1); }
            Log("MwGpuKmd: firmware %s\n", g_FwRunning ? "STARTED" : "did not start");
            if (!g_FwRunning) GpuFwStop();
        }
        if (g_FwRunning) {
            GpuStall(5000);
            GpuFwHealthCheck(&g_Fw);
            if ((g_JobMem.Tables.Va != NULL || FwAllocBlock(&g_JobMem.Tables, GPU_MEMCTX_TABLES)) &&
                GpuMemCtxInit(&g_JobMem, &g_Fw) && GpuJobCtxInit(&g_Job, &g_Fw, g_JobMem.FwCtxAddr, RGXFWIF_DM_GP)) {
                Log("MwGpuKmd: job context at %08x, CCB at %08x, sync at %08x\n", g_Job.CtxAddr,
                    g_Job.Ctx->psCCB.ui32Addr, g_Job.SyncAddr);
                for (i = 0; i < 2; i++) Log("MwGpuKmd: self-test job %u %s\n", i + 1, GpuJobKickNull(&g_Job, &g_Fw, 100) ? "DONE" : "FAILED");
            } else {
                Log("MwGpuKmd: job context setup failed\n");
            }
            RunReplay();
            GpuFwDrainFwccb(&g_Fw);
            mGpuFwYield = KccbYield;
        }
    }
    return STATUS_SUCCESS;
}

VOID MwHwStop(VOID)
{
    if (!g_Powered) return;
    Log("MwGpuKmd: GPU stop, interrupts %u (ours %u), firmware messages %u\n", g_Irqs, g_IrqsOurs, g_Fw.FwccbMsgs);
    if (g_FwRunning) {
        GpuFwLogBoot(&g_Fw, "stop");
        GpuFwPowerOffReq(&g_Fw);
        GpuFwDumpTrace(&g_Fw, 30);
        InterlockedExchange(&g_FwRunning, 0);
        GpuFwStop();
    }
    InterlockedExchange(&g_Powered, 0);
    GpuPowerOff();
    GpuLogState("after off");
}

BOOLEAN MwHwRestart(VOID)
{
    ULONG64 t0 = KeQueryInterruptTime();
    if (!g_Powered) return FALSE;
    KccbLock();
    Log("MwGpuKmd: GPU restart (firmware %s)\n", g_FwRunning ? "running" : "not running");
    if (g_FwRunning) GpuFwDumpTrace(&g_Fw, g_Fw.Dead ? 150 : 20);
    InterlockedExchange(&g_FwRunning, 0);
    GpuFwStop();
    InterlockedExchange(&g_Powered, 0);
    GpuPowerOff();
    KccbUnlock();
    MwHwStart();
    Log("MwGpuKmd: GPU restart done in %llu ms, firmware %s\n", (KeQueryInterruptTime() - t0) / 10000,
        g_FwRunning ? "running" : "NOT running");
    return g_FwRunning != 0;
}

BOOLEAN MwHwInterrupt(BOOLEAN *QueueDpc)
{
    ULONG st;
    *QueueDpc = FALSE;
    InterlockedIncrement(&g_Irqs);
    if (!g_Powered || !g_Win[WIN_RGX].Va) return FALSE;
    st = Rgx(RGX_CR_IRQ_OS0_EVENT_STATUS);
    if (!st) return FALSE;
    RgxW(RGX_CR_IRQ_OS0_EVENT_CLEAR, st);
    InterlockedIncrement(&g_IrqsOurs);
    *QueueDpc = g_FwRunning != 0;
    return TRUE;
}

VOID MwHwDpc(VOID)
{
    RGXFWIF_CCB_CTL *Ctl;
    ULONG n = 0, k;

    if (!g_FwRunning) return;
    Ctl = g_Fw.FwccbCtl;
    while (Ctl->ui32ReadOffset != Ctl->ui32WriteOffset && n < 64) {
        CONST RGXFWIF_FWCCB_CMD *Cmd = (CONST RGXFWIF_FWCCB_CMD *)(g_Fw.Fwccb + Ctl->ui32ReadOffset * Ctl->ui32CmdSize);
        if (Cmd->eCmdType == RGXFWIF_FWCCB_CMD_FREELIST_GROW) {
            ULONG id = Cmd->uCmdData.sCmdFreeListGS.ui32FreelistID;
            for (k = 0; k < ARRAY_SIZE(g_GrowReq); k++)
                if (InterlockedCompareExchange(&g_GrowReq[k], (LONG)id, 0) == 0) break;
            Log("MwGpuKmd: firmware asks to grow free list %u\n", id);
        } else if (Cmd->eCmdType == RGXFWIF_FWCCB_CMD_CONTEXT_RESET_NOTIFICATION) {
            CONST RGXFWIF_FWCCB_CMD_CONTEXT_RESET_DATA *r = &Cmd->uCmdData.sCmdContextResetNotification;
            Log("MwGpuKmd: firmware reset context %u (DM %u): reason %u, job %u, flags %x, PC %llx, fault address %llx\n",
                r->ui32ServerCommonContextID, (ULONG)r->eDM, (ULONG)r->eResetReason, r->ui32ResetJobRef, r->ui32Flags,
                r->ui64PCAddress, r->sFaultAddress.uiAddr);
        } else {
            Log("MwGpuKmd: firmware message %x\n", (ULONG)Cmd->eCmdType);
        }
        Ctl->ui32ReadOffset = (Ctl->ui32ReadOffset + 1) & Ctl->ui32WrapMask;
        n++;
    }
    GPU_BARRIER();
    g_Fw.FwccbMsgs += n;
}

VOID MwHwProcessRequests(VOID)
{
    ULONG k, i;
    for (k = 0; k < ARRAY_SIZE(g_GrowReq); k++) {
        LONG id = InterlockedExchange(&g_GrowReq[k], 0);
        GPU_BLOCK *pb = NULL;
        RGXFWIF_KCCB_CMD Cmd;
        IMG_UINT32 delta = 0, newPages = 0, ready = 0;
        if (id == 0 || !g_FwRunning) continue;
        for (i = 0; i < ARRAY_SIZE(g_Fl); i++) if (g_Fl[i].F.Fw && g_Fl[i].F.Id == (ULONG)id && g_Fl[i].Gen == (ULONG)g_FwGen) break;
        if (i == ARRAY_SIZE(g_Fl)) { Log("MwGpuKmd: grow: unknown free list %u\n", id); continue; }
        if (g_Fl[i].Sys && g_Fl[i].F.P.GrowPages) {
            ULONG j;
            if (g_Fl[i].NPb < ARRAY_SIZE(g_Fl[i].Pb))
                for (j = 0; j < ARRAY_SIZE(g_Pb); j++) if (!g_Pb[j].Va) { pb = &g_Pb[j]; break; }
            if (pb && !FwAllocBlock(pb, g_Fl[i].F.P.GrowPages << GPU_PM_PAGE_SHIFT)) pb = NULL;
        }
        KccbLock();
        delta = GpuFlGrow(&g_Fl[i].F, pb ? (volatile IMG_UINT8 *)g_Fl[i].Sys : NULL, pb ? pb->Pa : 0,
                          pb ? g_Fl[i].F.P.GrowPages : 0, &newPages, &ready);
        if (pb && delta && g_Fl[i].NPb < ARRAY_SIZE(g_Fl[i].Pb)) g_Fl[i].Pb[g_Fl[i].NPb++] = (USHORT)(pb - g_Pb);
        RtlZeroMemory(&Cmd, sizeof(Cmd));
        Cmd.eCmdType = RGXFWIF_KCCB_CMD_FREELIST_GROW_UPDATE;
        Cmd.uCmdData.sFreeListGSData.sFreeListFWDevVAddr.ui32Addr = g_Fl[i].F.FwAddr;
        Cmd.uCmdData.sFreeListGSData.ui32DeltaPages = delta;
        Cmd.uCmdData.sFreeListGSData.ui32NewPages = newPages;
        Cmd.uCmdData.sFreeListGSData.ui32ReadyPages = ready;
        GpuFwSendCmd(&g_Fw, &Cmd);
        KccbUnlock();
        Log("MwGpuKmd: free list %u grown by %u pages: %u pages, %u ready\n", id, delta, newPages, ready);
    }
}

BOOLEAN MwHwFirmwareRunning(VOID) { return g_FwRunning != 0; }

ULONG64 MwHwMmuEntry(ULONG Level, BOOLEAN Valid, BOOLEAN ReadOnly, BOOLEAN CacheCoherent, ULONG64 Pa)
{
    if (!Valid) return 0;
    switch (Level) {
    case 0:
        return (Pa & 0xFFFFFFF000ull) | RGX_MMUCTRL_PT_DATA_VALID_EN |
               (ReadOnly ? RGX_MMUCTRL_PT_DATA_READ_ONLY_EN : 0);
        (VOID)CacheCoherent;
    case 1:
        return (Pa & 0xFFFFFFF000ull) | RGX_MMUCTRL_PD_DATA_VALID_EN;
    default:
        return ((Pa >> RGX_MMUCTRL_PC_DATA_PD_BASE_ALIGNSHIFT) << RGX_MMUCTRL_PC_DATA_PD_BASE_SHIFT) |
               RGX_MMUCTRL_PC_DATA_VALID_EN;
    }
}

ULONG64 MwHwMmuEntryPa(ULONG Level, ULONG64 Entry)
{
    switch (Level) {
    case 0:  return (Entry & RGX_MMUCTRL_PT_DATA_VALID_EN) ? (Entry & 0xFFFFFFF000ull) : 0;
    case 1:  return (Entry & RGX_MMUCTRL_PD_DATA_VALID_EN) ? (Entry & 0xFFFFFFF000ull) : 0;
    default: return (Entry & RGX_MMUCTRL_PC_DATA_VALID_EN) ?
                    ((Entry >> RGX_MMUCTRL_PC_DATA_PD_BASE_SHIFT) << RGX_MMUCTRL_PC_DATA_PD_BASE_ALIGNSHIFT) : 0;
    }
}

typedef struct {
    RGXFWIF_FWMEMCONTEXT *FwCtx;
    ULONG   FwCtxAddr;
    ULONG   FwOff;
    ULONG   Gen;
    ULONG64 Pc;
} MW_MEMCTX;

static FAST_MUTEX    g_KccbLock;
static FAST_MUTEX    g_CleanLock;
static volatile LONG g_KccbLockInit;

static VOID LockInit(VOID)
{
    if (InterlockedCompareExchange(&g_KccbLockInit, 1, 0) == 0) { ExInitializeFastMutex(&g_KccbLock); ExInitializeFastMutex(&g_CleanLock); InterlockedExchange(&g_KccbLockInit, 2); }
    while (g_KccbLockInit != 2) YieldProcessor();
}
static VOID KccbLock(VOID)
{
    LockInit();
    ExAcquireFastMutex(&g_KccbLock);
}
static VOID KccbUnlock(VOID) { ExReleaseFastMutex(&g_KccbLock); }
static VOID CleanLock(VOID)   { LockInit(); ExAcquireFastMutex(&g_CleanLock); KccbLock(); }
static VOID CleanUnlock(VOID) { KccbUnlock(); ExReleaseFastMutex(&g_CleanLock); }
static BOOLEAN KccbYield(VOID)
{
    LARGE_INTEGER d;
    LONG gen = g_FwGen;
    d.QuadPart = -10000;
    KccbUnlock();
    KeDelayExecutionThread(KernelMode, FALSE, &d);
    KccbLock();
    return g_FwRunning && g_FwGen == gen;
}

VOID MwHwMemCtxFree(PVOID Handle)
{
    MW_MEMCTX *c = (MW_MEMCTX *)Handle;
    if (!c) return;
    if (c->FwCtx && g_FwRunning && c->Gen == (ULONG)g_FwGen) {
        KccbLock();
        if (GpuFwMmuInvalidate(&g_Fw, RGXFWIF_MMUCACHEDATA_FLAGS_PT | RGXFWIF_MMUCACHEDATA_FLAGS_PD |
                               RGXFWIF_MMUCACHEDATA_FLAGS_PC | RGXFWIF_MMUCACHEDATA_FLAGS_CTX_ALL))
        {
            GpuFwFree(&g_Fw, c->FwOff, sizeof(RGXFWIF_FWMEMCONTEXT));
            if (!GpuReplaySlcFlush(&g_Fw)) Log("MwGpuKmd: SLC flush for a gone memory context failed\n");
        }
        else
            Log("MwGpuKmd: MMU invalidate failed, memory context %08x kept\n", c->FwCtxAddr);
        KccbUnlock();
    }
    ExFreePoolWithTag(c, TAG);
}

static VOID MemCtxRenew(MW_MEMCTX *m)
{
    if (m && m->Pc && m->Gen != (ULONG)g_FwGen) {
        PVOID h = m;
        MwHwMmuFlush(&h, m->Pc);
    }
}

BOOLEAN MwHwMmuFlush(PVOID *Handle, ULONG64 PcPa)
{
    MW_MEMCTX *c = (MW_MEMCTX *)*Handle;
    BOOLEAN ok;
    IMG_UINT32 Off;

    if (!g_FwRunning) return FALSE;
    if (KeGetCurrentIrql() > APC_LEVEL) { Log("MwGpuKmd: MMU flush at IRQL %u skipped\n", KeGetCurrentIrql()); return FALSE; }
    KccbLock();
    if (!c) {
        c = (MW_MEMCTX *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*c), TAG);
        if (!c) { KccbUnlock(); return FALSE; }
        *Handle = c;
    }
    if (c->FwCtx == NULL || c->Gen != (ULONG)g_FwGen) {
        if ((Off = GpuFwAlloc(&g_Fw, sizeof(RGXFWIF_FWMEMCONTEXT), 64, (void **)&c->FwCtx)) == 0) {
            Log("MwGpuKmd: no firmware heap left for a memory context\n");
            c->FwCtx = NULL;
            KccbUnlock();
            return FALSE;
        }
        c->FwCtxAddr = GpuFwAddrUc(Off);
        c->FwOff = Off;
        c->Gen = (ULONG)g_FwGen;
        c->FwCtx->uiPageCatBaseRegID = RGXFW_BIF_INVALID_PCREG;
        c->FwCtx->ui64FBCStateIDMask = 0;
        c->FwCtx->ui32FwMemCtxFlags  = 0;
        c->Pc = 0;
        Log("MwGpuKmd: firmware memory context at %08x\n", c->FwCtxAddr);
        if (!GpuReplaySlcFlush(&g_Fw)) Log("MwGpuKmd: SLC flush for a new memory context failed\n");
    }
    if (c->Pc != PcPa) {
        c->FwCtx->sPCDevPAddr.uiAddr = PcPa;
        c->Pc = PcPa;
    }
    GPU_BARRIER();
    ok = GpuFwMmuInvalidate(&g_Fw, RGXFWIF_MMUCACHEDATA_FLAGS_PT | RGXFWIF_MMUCACHEDATA_FLAGS_PD |
                            RGXFWIF_MMUCACHEDATA_FLAGS_PC | RGXFWIF_MMUCACHEDATA_FLAGS_CTX_ALL |
                            RGXFWIF_MMUCACHEDATA_FLAGS_INTERRUPT);
    KccbUnlock();
    return ok;
}

BOOLEAN MwHwKickNull(ULONG TimeoutMs, ULONG *pJob)
{
    BOOLEAN ok;
    if (!g_FwRunning || !g_Job.Ctx) return FALSE;
    KccbLock();
    ok = GpuJobKickNull(&g_Job, &g_Fw, TimeoutMs);
    if (pJob) *pJob = g_Job.SyncValue;
    KccbUnlock();
    return ok;
}

ULONG64 MwHwClockHz(VOID) { return g_Powered ? GPU_FW_CLOCK_HZ : 0; }

#define LVTS_GPU_PA      0x10315000ull
#define LVTS_COEFF_A     (-250460)
#define LVTS_OFFSET_MC   280460
ULONG MwHwGpuTempDeci(VOID)
{
    static volatile ULONG *s_Lvts;
    static LONG s_Logged;
    if (!s_Lvts)
    {
        PVOID va = MapPa(LVTS_GPU_PA, PAGE_SIZE);
        if (!va) return 0;
        if (InterlockedCompareExchangePointer((PVOID volatile *)&s_Lvts, va, NULL) != NULL) MmUnmapIoSpace(va, PAGE_SIZE);
    }
    LONG best = 0;
    ULONG raw[2];
    for (int i = 0; i < 2; i++)
    {
        raw[i] = s_Lvts[(0x90 >> 2) + i];
        if (!(raw[i] & 0x10000)) continue;
        LONG mc = (LONG)(((LONG64)(raw[i] & 0xFFFF) * LVTS_COEFF_A) >> 14) + LVTS_OFFSET_MC;
        if (mc > best) best = mc;
    }
    if (InterlockedExchange(&s_Logged, 1) == 0)
        Log("MwGpuKmd: LVTS ctrl %08x msr %08x %08x: GPU %d mC\n", s_Lvts[0], raw[0], raw[1], best);
    return best > 0 && best < 150000 ? (ULONG)(best / 100) : 0;
}

typedef struct {
    GPU_JOBCTX               Job;
    PVOID                    Fw;
    ULONG                    Type;
    ULONG                    OffCtx, SizeCtx, OffState;
    MW_MEMCTX                *Mem;
    ULONG                    Gen;
    ULONG                    Kicks;
    ULONG                    OffRf, SizeRf;
} MW_CMPCTX;

static volatile LONG g_CtxIds = 16;

VOID MwHwComputeCtxFree(PVOID Ctx)
{
    MW_CMPCTX *c = (MW_CMPCTX *)Ctx;
    if (!c) return;
    if (c->Fw && g_FwRunning && c->Gen == (ULONG)g_FwGen) {
        CleanLock();
        if (GpuJobCtxFree(&c->Job, &g_Fw)) {
            GpuFwFree(&g_Fw, c->OffCtx, c->SizeCtx);
            GpuFwFree(&g_Fw, c->OffState, sizeof(RGXFWIF_COMPUTECTX_STATE));
            GpuFwFree(&g_Fw, c->OffRf, c->SizeRf);
        } else {
            Log("MwGpuKmd: context %08x still held by the firmware, memory kept\n", c->Job.CtxAddr);
        }
        CleanUnlock();
    }
    ExFreePoolWithTag(c, TAG);
}

BOOLEAN MwHwKickUser(PVOID *pCtx, ULONG Type, PVOID MemCtx, const VOID *Static, ULONG StaticSize, const VOID *Cmd,
                     ULONG CmdSize, volatile ULONG **pSync, ULONG *pJob)
{
    MW_MEMCTX *m = (MW_MEMCTX *)MemCtx;
    MW_CMPCTX *c = (MW_CMPCTX *)*pCtx;
    RGXFWIF_COMPUTECTX_STATE *State;
    IMG_UINT32 OffCtx, OffState = 0;
    BOOLEAN ok, cmp = (Type == 1);
    RGXFWIF_FWCOMMONCONTEXT *common;

    if (!g_FwRunning) return FALSE;
    MemCtxRenew(m);
    if (!m || !m->FwCtx || m->Gen != (ULONG)g_FwGen) {
        Log("MwGpuKmd: kick without a GPU address space (nothing mapped since the firmware started)\n");
        return FALSE;
    }
    if (StaticSize > (cmp ? sizeof(RGXFWIF_STATIC_COMPUTECONTEXT_STATE) : 256u)) return FALSE;
    KccbLock();
    if (!c) {
        c = (MW_CMPCTX *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*c), TAG);
        if (!c) { KccbUnlock(); return FALSE; }
        *pCtx = c;
    }
    if (c->Fw == NULL || c->Gen != (ULONG)g_FwGen || c->Mem != m || c->Type != Type) {
        CONST ULONG size = cmp ? sizeof(RGXFWIF_FWCOMPUTECONTEXT) : sizeof(RGXFWIF_FWTDMCONTEXT);
        CONST ULONG commonOff = cmp ? (ULONG)offsetof(RGXFWIF_FWCOMPUTECONTEXT, sCDMContext)
                                    : (ULONG)offsetof(RGXFWIF_FWTDMCONTEXT, sTDMContext);
        if ((OffCtx = GpuFwAlloc(&g_Fw, size, 64, &c->Fw)) == 0 ||
            (cmp && (OffState = GpuFwAlloc(&g_Fw, sizeof(RGXFWIF_COMPUTECTX_STATE), 64, (void **)&State)) == 0) ||
            !GpuJobCtxInitAt(&c->Job, &g_Fw, m->FwCtxAddr, cmp ? RGXFWIF_DM_CDM : RGXFWIF_DM_TDM,
                             (RGXFWIF_FWCOMMONCONTEXT *)((PUCHAR)c->Fw + commonOff), GpuFwAddrUc(OffCtx + commonOff),
                             (IMG_UINT32)InterlockedIncrement(&g_CtxIds))) {
            Log("MwGpuKmd: no firmware heap left for a context\n");
            c->Fw = NULL;
            KccbUnlock();
            return FALSE;
        }
        common = (RGXFWIF_FWCOMMONCONTEXT *)((PUCHAR)c->Fw + commonOff);
        c->OffCtx = OffCtx; c->SizeCtx = size; c->OffState = cmp ? OffState : 0;
        if (cmp) {
            common->psContextState.ui32Addr = GpuFwAddrUc(OffState);
            RtlCopyMemory(&((RGXFWIF_FWCOMPUTECONTEXT *)c->Fw)->sStaticComputeContextState, Static, StaticSize);
        }
        c->OffRf = 0; c->SizeRf = 0;
        if (!cmp && StaticSize != 0) {
            PVOID rf;
            ULONG off = GpuFwAlloc(&g_Fw, StaticSize, 64, &rf);
            if (off) {
                RtlCopyMemory(rf, Static, StaticSize);
                common->psRFCmd.ui32Addr = GpuFwAddrUc(off);
                c->OffRf = off; c->SizeRf = StaticSize;
            } else Log("MwGpuKmd: no firmware heap for a framework command\n");
        }
        c->Type = Type;
        c->Mem = m;
        c->Gen = (ULONG)g_FwGen;
        GPU_BARRIER();
        Log("MwGpuKmd: %s context at %08x for memory context %08x (PC %llx)\n", cmp ? "compute" : "transfer",
            c->Job.CtxAddr, m->FwCtxAddr, m->Pc);
    }
    if (!cmp && CmdSize == 0) {
        RGXFWIF_KCCB_CMD n;
        static volatile LONG nn;
        RtlZeroMemory(&n, sizeof(n));
        n.eCmdType = RGXFWIF_KCCB_CMD_NOTIFY_WRITE_OFFSET_UPDATE;
        n.uCmdData.sWriteOffsetUpdateData.psContext.ui32Addr = c->Job.CtxAddr;
        if (GpuFwSendCmd(&g_Fw, &n) == ~0u) Log("MwGpuKmd: TDM write offset update: kernel CCB full\n");
        else if (InterlockedIncrement(&nn) <= 20) Log("MwGpuKmd: TDM write offset update for context %08x\n", c->Job.CtxAddr);
    }
    ok = GpuJobKick(&c->Job, &g_Fw, cmp ? RGXFWIF_CCB_CMD_TYPE_CDM : CmdSize ? RGXFWIF_CCB_CMD_TYPE_TQ_TDM : RGXFWIF_CCB_CMD_TYPE_NULL,
                    Cmd, CmdSize, 0);
    *pSync = c->Job.Sync;
    if (pJob) *pJob = c->Job.SyncValue;
    KccbUnlock();
    {
        static volatile LONG nCtx;
        if (!cmp && ++c->Kicks <= 2 && (c->Kicks == 2 || InterlockedIncrement(&nCtx) <= 10) && nCtx <= 10) {
            KeStallExecutionProcessor(1000);
            Log("MwGpuKmd: trace after kick %u of transfer context %08x (CCB write %x read %x)\n", c->Kicks,
                c->Job.CtxAddr, c->Job.CcbCtl->ui32WriteOffset, c->Job.CcbCtl->ui32ReadOffset);
            MwHwDumpTrace();
        }
    }
    return ok;
}

static NTSTATUS EscCache(MW_ESC_CACHE *e)
{
    ULONG64 va = e->Va, end = e->Va + e->Size;
    if (e->Size == 0) return STATUS_SUCCESS;
    if (e->Size > 0x40000000ull || end < va || e->Op == 0 || e->Op > 3) return STATUS_INVALID_PARAMETER;
    while (va < end) {
        ULONG len = (ULONG)min(end - va, 0x100000ull);
        PMDL mdl = IoAllocateMdl((PVOID)(ULONG_PTR)va, len, FALSE, FALSE, NULL);
        if (!mdl) return STATUS_INSUFFICIENT_RESOURCES;
        __try {
            MmProbeAndLockPages(mdl, UserMode, IoReadAccess);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            IoFreeMdl(mdl);
            return GetExceptionCode();
        }
        if (e->Op & 1) KeFlushIoBuffers(mdl, FALSE, TRUE);
        if (e->Op & 2) KeFlushIoBuffers(mdl, TRUE, TRUE);
        MmUnlockPages(mdl);
        IoFreeMdl(mdl);
        va += len;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EscFreeList(MW_ESC_FREELIST *e, PVOID Owner)
{
    GPU_FL_PARAMS P;
    GPU_FREELIST F;
    GPU_BLOCK *pb = NULL;
    ULONG k, bytes, slot;
    BOOLEAN ok = FALSE;

    if (!g_FwRunning) return STATUS_DEVICE_NOT_READY;
    P.MaxPages = e->MaxPages; P.InitPages = e->InitPages; P.GrowPages = e->GrowPages;
    P.GrowThreshold = e->GrowThreshold; P.StateVa = e->StateVa;
    if (P.InitPages == 0 || P.InitPages > P.MaxPages || P.MaxPages > (1u << 20) ||
        e->BufSize < GPU_FL_STATE_SIZE + (ULONG64)P.MaxPages * 4) return STATUS_INVALID_PARAMETER;
    bytes = GpuFlPbBytes(&P);
    for (slot = 0; slot < ARRAY_SIZE(g_Fl); slot++) if (!g_Fl[slot].F.Fw || g_Fl[slot].Gen != (ULONG)g_FwGen) break;
    if (slot == ARRAY_SIZE(g_Fl)) { Log("MwGpuKmd: free list table full (%u)\n", (ULONG)ARRAY_SIZE(g_Fl)); return STATUS_NO_MEMORY; }
    for (k = 0; k < ARRAY_SIZE(g_Pb); k++) if (!g_Pb[k].Va) { pb = &g_Pb[k]; break; }
    if (!pb || !FwAllocBlock(pb, bytes)) { Log("MwGpuKmd: no memory for a %u KiB parameter buffer\n", bytes >> 10); return STATUS_NO_MEMORY; }
    KccbLock();
    __try {
        ProbeForWrite((PVOID)(ULONG_PTR)e->StateCpu, (SIZE_T)e->BufSize, sizeof(ULONG));
        ok = GpuFlInit(&F, &g_Fw, &P, (volatile IMG_UINT8 *)(ULONG_PTR)e->StateCpu, pb->Pa,
                       (IMG_UINT32)InterlockedIncrement(&g_FlIds));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = FALSE;
        Log("MwGpuKmd: free list buffer %llx not writable\n", e->StateCpu);
    }
    KccbUnlock();
    if (!ok) { FwFreeBlock(pb); return STATUS_INVALID_PARAMETER; }
    e->FwAddr = F.FwAddr;
    e->Id = F.Id;

    k = slot;
    {
        PMDL mdl;
        FlUnmap(k);
        RtlZeroMemory(&g_Fl[k], sizeof(g_Fl[k]));
        g_Fl[k].F = F;
        g_Fl[k].Gen = (ULONG)g_FwGen;
        g_Fl[k].Owner = Owner;
        g_Fl[k].Pb[0] = (USHORT)(pb - g_Pb);
        g_Fl[k].NPb = 1;
        mdl = IoAllocateMdl((PVOID)(ULONG_PTR)e->StateCpu, (ULONG)e->BufSize, FALSE, FALSE, NULL);
        if (mdl) {
            BOOLEAN locked = FALSE;
            __try { MmProbeAndLockPages(mdl, UserMode, IoWriteAccess); locked = TRUE; }
            __except (EXCEPTION_EXECUTE_HANDLER) { locked = FALSE; }
            if (locked) {
                ULONG pages = (ULONG)ADDRESS_AND_SIZE_TO_SPAN_PAGES(MmGetMdlVirtualAddress(mdl), MmGetMdlByteCount(mdl));
                PMDL own = IoAllocateMdl(NULL, pages << PAGE_SHIFT, FALSE, FALSE, NULL);
                if (own) {
                    RtlCopyMemory(MmGetMdlPfnArray(own), MmGetMdlPfnArray(mdl), pages * sizeof(PFN_NUMBER));
                    own->MdlFlags |= MDL_PAGES_LOCKED;
                    g_Fl[k].Map = MmMapLockedPagesSpecifyCache(own, KernelMode, MmCached, NULL, FALSE,
                                                               (MM_PAGE_PRIORITY)(NormalPagePriority | MdlMappingNoExecute));
                    if (g_Fl[k].Map) {
                        g_Fl[k].Mdl = own;
                        g_Fl[k].Sys = (PUCHAR)g_Fl[k].Map + MmGetMdlByteOffset(mdl);
                    } else {
                        IoFreeMdl(own);
                    }
                }
                MmUnlockPages(mdl);
            }
            IoFreeMdl(mdl);
        }
        Log("MwGpuKmd: free list %u: list buffer %s for grows\n", F.Id, g_Fl[k].Sys ? "mapped" : "NOT mapped");
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EscHwrt(MW_ESC_HWRT *e, PVOID Owner)
{
    GPU_HWRT_PARAMS P;
    GPU_FREELIST L, G;
    IMG_UINT32 addr[GPU_NUM_RTDATAS] = { 0 }, off3[1 + GPU_NUM_RTDATAS] = { 0 };
    ULONG k;
    BOOLEAN ok = FALSE;

    if (!g_FwRunning) return STATUS_DEVICE_NOT_READY;
    for (k = 0; k < ARRAY_SIZE(g_Hwrt); k++) if (!g_Hwrt[k].Owner || g_Hwrt[k].Gen != (ULONG)g_FwGen) break;
    if (k == ARRAY_SIZE(g_Hwrt)) { Log("MwGpuKmd: HWRT table full (%u)\n", (ULONG)ARRAY_SIZE(g_Hwrt)); return STATUS_NO_MEMORY; }
    RtlZeroMemory(&L, sizeof(L)); RtlZeroMemory(&G, sizeof(G));
    L.FwAddr = e->LocalFwAddr;  L.MaxPages = e->LocalMaxPages;
    G.FwAddr = e->GlobalFwAddr; G.MaxPages = e->GlobalMaxPages;
    P.TailPtrsVa = e->TailPtrsVa; P.VHeapTableVa = e->VHeapTableVa; P.PPPMultiSampleCtl = e->PPPMultiSampleCtl;
    P.MListsVa = e->MListsVa; P.PMStatesVa = e->PMStatesVa; P.PMSecureStatesVa = e->PMSecureStatesVa;
    P.ISPMergeLowerX = e->ISPMergeLowerX; P.ISPMergeLowerY = e->ISPMergeLowerY;
    P.ISPMergeScaleX = e->ISPMergeScaleX; P.ISPMergeScaleY = e->ISPMergeScaleY;
    P.ISPMergeUpperX = e->ISPMergeUpperX; P.ISPMergeUpperY = e->ISPMergeUpperY;
    P.PPPScreen = e->PPPScreen; P.RgnStride = e->RgnStride; P.TEAA = e->TEAA; P.TEMTILE1 = e->TEMTILE1;
    P.TEMTILE2 = e->TEMTILE2; P.TEScreen = e->TEScreen; P.TPCSize = e->TPCSize; P.TPCStride = e->TPCStride;
    P.MaxRTs = e->MaxRTs;
    KccbLock();
    __try {
        ProbeForWrite((PVOID)(ULONG_PTR)e->PMStatesCpu, GPU_NUM_RTDATAS * GPU_RSTATE_SIZE, sizeof(ULONG));
        ok = GpuHwrtInit(&g_Fw, &P, (volatile IMG_UINT8 *)(ULONG_PTR)e->PMStatesCpu, &L, &G, addr, off3);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = FALSE;
        Log("MwGpuKmd: PM state buffer %llx not writable\n", e->PMStatesCpu);
    }
    KccbUnlock();
    if (!ok) return STATUS_INVALID_PARAMETER;
    e->FwAddr[0] = addr[0];
    e->FwAddr[1] = addr[1];
    RtlCopyMemory(g_Hwrt[k].FwAddr, addr, sizeof(addr));
    RtlCopyMemory(g_Hwrt[k].Off3, off3, sizeof(off3));
    g_Hwrt[k].Owner = Owner;
    g_Hwrt[k].Gen = (ULONG)g_FwGen;
    {
        ULONG j;
        for (j = 0; j < ARRAY_SIZE(g_Fl); j++)
            if (g_Fl[j].F.Fw && g_Fl[j].Owner == Owner && g_Fl[j].F.FwAddr == e->GlobalFwAddr) g_Fl[j].Global = TRUE;
    }
    return STATUS_SUCCESS;
}

static VOID FlUnmap(ULONG k)
{
    if (g_Fl[k].Map) MmUnmapLockedPages(g_Fl[k].Map, g_Fl[k].Mdl);
    if (g_Fl[k].Mdl) IoFreeMdl(g_Fl[k].Mdl);
    g_Fl[k].Map = NULL; g_Fl[k].Mdl = NULL; g_Fl[k].Sys = NULL;
}

static BOOLEAN HwrtRelease(ULONG k)
{
    BOOLEAN freed = TRUE;
    if (g_FwRunning && g_Hwrt[k].Gen == (ULONG)g_FwGen && !GpuHwrtFree(&g_Fw, g_Hwrt[k].FwAddr, g_Hwrt[k].Off3)) {
        Log("MwGpuKmd: HWRT data %08x still held by the firmware, memory kept\n", g_Hwrt[k].FwAddr[0]);
        freed = FALSE;
    }
    RtlZeroMemory(&g_Hwrt[k], sizeof(g_Hwrt[k]));
    return freed;
}
static VOID FlRelease(ULONG k)
{
    ULONG j;
    BOOLEAN freed = !g_FwRunning || g_Fl[k].Gen != (ULONG)g_FwGen || GpuFlFree(&g_Fl[k].F, &g_Fw);
    FlUnmap(k);
    if (freed) {
        for (j = 0; j < g_Fl[k].NPb; j++) FwFreeBlock(&g_Pb[g_Fl[k].Pb[j]]);
    } else {
        Log("MwGpuKmd: free list %u still held by the firmware, its pages kept\n", g_Fl[k].F.Id);
    }
    RtlZeroMemory(&g_Fl[k], sizeof(g_Fl[k]));
}

static NTSTATUS EscDestroy(MW_ESC_DESTROY *e, PVOID Owner)
{
    ULONG k, j;
    NTSTATUS s = STATUS_NOT_FOUND;
    CleanLock();
    if (e->Hdr.Op == MW_ESC_DESTROY_HWRT) {
        for (k = 0; k < ARRAY_SIZE(g_Hwrt); k++)
            if (g_Hwrt[k].Owner == Owner)
                for (j = 0; j < GPU_NUM_RTDATAS; j++)
                    if (g_Hwrt[k].FwAddr[j] == e->FwAddr) { HwrtRelease(k); s = STATUS_SUCCESS; goto done; }
    } else {
        for (k = 0; k < ARRAY_SIZE(g_Fl); k++)
            if (g_Fl[k].Owner == Owner && g_Fl[k].F.Fw && g_Fl[k].F.FwAddr == e->FwAddr) { FlRelease(k); s = STATUS_SUCCESS; break; }
    }
done:
    CleanUnlock();
    return s;
}

VOID MwHwProcessCleanup(PVOID Process)
{
    ULONG k, nh = 0, nf = 0;
    if (!Process) return;
    CleanLock();
    {
        BOOLEAN held = FALSE;
        for (k = 0; k < ARRAY_SIZE(g_Hwrt); k++) {
            ULONG t;
            if (g_Hwrt[k].Owner != Process) continue;
            nh++;
            for (t = 0; t < 20; t++) {
                if (!g_FwRunning || g_Hwrt[k].Gen != (ULONG)g_FwGen ||
                    GpuHwrtFree(&g_Fw, g_Hwrt[k].FwAddr, g_Hwrt[k].Off3)) break;
                KccbUnlock();
                { LARGE_INTEGER d; d.QuadPart = -10LL * 10000; KeDelayExecutionThread(KernelMode, FALSE, &d); }
                KccbLock();
            }
            if (t == 20) { held = TRUE; Log("MwGpuKmd: HWRT data %08x still held after 200 ms: its free lists kept\n", g_Hwrt[k].FwAddr[0]); }
            else if (t) Log("MwGpuKmd: HWRT data %08x cleaned up after %u retries\n", g_Hwrt[k].FwAddr[0], t);
            RtlZeroMemory(&g_Hwrt[k], sizeof(g_Hwrt[k]));
        }
        if (held) {
            for (k = 0; k < ARRAY_SIZE(g_Fl); k++)
                if (g_Fl[k].Owner == Process) { FlUnmap(k); RtlZeroMemory(&g_Fl[k], sizeof(g_Fl[k])); nf++; }
        } else {
            for (k = 0; k < ARRAY_SIZE(g_Fl); k++) if (g_Fl[k].Owner == Process && !g_Fl[k].Global) { FlRelease(k); nf++; }
            for (k = 0; k < ARRAY_SIZE(g_Fl); k++) if (g_Fl[k].Owner == Process) { FlRelease(k); nf++; }
        }
    }
    CleanUnlock();
    { static volatile LONG n; if ((nh || nf) && InterlockedIncrement(&n) <= 20)
          Log("MwGpuKmd: last context of a process gone: %u HWRT data, %u free lists cleaned up\n", nh, nf); }
}

BOOLEAN MwHwProcessGone(PVOID Process)
{
    ULONG k, nh = 0, nf = 0;
    if (!Process) return FALSE;
    CleanLock();
    for (k = 0; k < ARRAY_SIZE(g_Hwrt); k++)
        if (g_Hwrt[k].Owner == Process) { RtlZeroMemory(&g_Hwrt[k], sizeof(g_Hwrt[k])); nh++; }
    for (k = 0; k < ARRAY_SIZE(g_Fl); k++)
        if (g_Fl[k].Owner == Process) { FlUnmap(k); RtlZeroMemory(&g_Fl[k], sizeof(g_Fl[k])); nf++; }
    CleanUnlock();
    if (nh || nf) Log("MwGpuKmd: process gone with %u HWRT data and %u free lists: kept, no firmware cleanup\n", nh, nf);
    return nh || nf;
}

NTSTATUS MwHwEscape(VOID *Data, ULONG Size, PVOID Process)
{
    MW_ESCAPE_HDR *h = (MW_ESCAPE_HDR *)Data;
    NTSTATUS s;
    if (Size < sizeof(*h) || h->Magic != MW_ESCAPE_MAGIC) return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    if (h->Op == MW_ESC_READ_SCREEN) {
        MW_ESC_SCREEN *e = (MW_ESC_SCREEN *)Data;
        ULONG w = 0, hh = 0, f = 0, r = 0;
        if (Size < sizeof(*e)) { h->Status = STATUS_BUFFER_TOO_SMALL; return STATUS_SUCCESS; }
        s = MwDisplayReadScreen(e->Va, e->Size, e->Pitch, &w, &hh, &f, &r);
        e->Width = w; e->Height = hh; e->Frames = f; e->Rotation = r;
        h->Status = s;
        { static volatile LONG n; if (s != STATUS_SUCCESS || InterlockedIncrement(&n) <= 3)
              Log("MwGpuKmd: read screen %ux%u (frame %u) -> %x\n", w, hh, f, s); }
        return STATUS_SUCCESS;
    }
    if (h->Op == MW_ESC_VA_INFO) {
        MW_ESC_VAINFO *e = (MW_ESC_VAINFO *)Data;
        if (Size < sizeof(*e)) { h->Status = STATUS_BUFFER_TOO_SMALL; return STATUS_SUCCESS; }
        e->Pa = (ULONG64)MmGetPhysicalAddress((PVOID)(ULONG_PTR)e->Va).QuadPart;
        Log("MwGpuKmd: CPU address %llx -> physical %llx\n", e->Va, e->Pa);
        h->Status = STATUS_SUCCESS;
        return STATUS_SUCCESS;
    }
    if (h->Op == MW_ESC_TEST) {
        MW_ESC_TESTSW *e = (MW_ESC_TESTSW *)Data;
        if (Size < sizeof(*e)) { h->Status = STATUS_BUFFER_TOO_SMALL; return STATUS_SUCCESS; }
        if (e->Set) InterlockedExchange(&g_MwFlags, (LONG)e->Flags);
        e->Flags = (ULONG)g_MwFlags;
        e->Starts = (ULONG)g_FwGen;
        h->Status = STATUS_SUCCESS;
        return STATUS_SUCCESS;
    }
    if (h->Op == MW_ESC_STATS) {
        MW_ESC_STATISTICS *e = (MW_ESC_STATISTICS *)Data;
        LARGE_INTEGER f;
        ULONG i;
        if (Size < sizeof(*e)) { h->Status = STATUS_BUFFER_TOO_SMALL; return STATUS_SUCCESS; }
        KeQueryPerformanceCounter(&f);
        e->Freq = (ULONG64)f.QuadPart;
        for (i = 0; i < MW_STAT_COUNT; i++) e->V[i] = (ULONG64)g_MwStats[i];
        h->Status = STATUS_SUCCESS;
        return STATUS_SUCCESS;
    }
    if (h->Op == MW_ESC_READ_LOG) {
        MW_ESC_LOG *e = (MW_ESC_LOG *)Data;
        PUCHAR tmp;
        ULONG len, pos = 0, wr = 0;
        ULONG64 total = 0;
        if (Size < sizeof(*e)) { h->Status = STATUS_BUFFER_TOO_SMALL; return STATUS_SUCCESS; }
        tmp = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, 0x40000, TAG);
        if (!tmp) { h->Status = STATUS_NO_MEMORY; return STATUS_SUCCESS; }
        len = MwLogRead(tmp, 0x40000, &pos, &wr, &total);
        s = len ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
        if (len && e->Size < len) s = STATUS_BUFFER_TOO_SMALL;
        if (s == STATUS_SUCCESS) {
            __try {
                ProbeForWrite((PVOID)(ULONG_PTR)e->Va, len, 1);
                RtlCopyMemory((PVOID)(ULONG_PTR)e->Va, tmp, len);
            } __except (EXCEPTION_EXECUTE_HANDLER) { s = GetExceptionCode(); }
        }
        ExFreePoolWithTag(tmp, TAG);
        e->Len = len; e->Pos = pos; e->Wrapped = wr; e->Total = total;
        h->Status = s;
        return STATUS_SUCCESS;
    }
    if (!Process) return STATUS_INVALID_PARAMETER;
    switch (h->Op) {
    case MW_ESC_CREATE_FREELIST: s = Size >= sizeof(MW_ESC_FREELIST) ? EscFreeList((MW_ESC_FREELIST *)Data, Process) : STATUS_BUFFER_TOO_SMALL; break;
    case MW_ESC_CREATE_HWRT:     s = Size >= sizeof(MW_ESC_HWRT) ? EscHwrt((MW_ESC_HWRT *)Data, Process) : STATUS_BUFFER_TOO_SMALL; break;
    case MW_ESC_DESTROY_FREELIST:
    case MW_ESC_DESTROY_HWRT:    s = Size >= sizeof(MW_ESC_DESTROY) ? EscDestroy((MW_ESC_DESTROY *)Data, Process) : STATUS_BUFFER_TOO_SMALL; break;
    case MW_ESC_CACHE_OP:        s = Size >= sizeof(MW_ESC_CACHE) ? EscCache((MW_ESC_CACHE *)Data) : STATUS_BUFFER_TOO_SMALL; break;
    default:                     s = STATUS_NOT_SUPPORTED; break;
    }
    h->Status = s;
    { static volatile LONG n; if (s != STATUS_SUCCESS && !(h->Op == MW_ESC_DESTROY_HWRT && s == STATUS_NOT_FOUND))
          Log("MwGpuKmd: escape %u -> %x\n", h->Op, s);
      else if (InterlockedIncrement(&n) <= 40) Log("MwGpuKmd: escape %u -> %x\n", h->Op, s); }
    return STATUS_SUCCESS;
}

typedef struct {
    GPU_RENDERCTX R;
    MW_MEMCTX     *Mem;
    ULONG         Gen;
    BOOLEAN       Made;
} MW_RENDERCTX;

static VOID DumpJobCtx(const char *What, GPU_JOBCTX *J)
{
    RGXFWIF_FWCOMMONCONTEXT *f = J->Ctx;
    if (!J->Ctx || !J->CcbCtl) { Log("MwGpuKmd:     %s: not made\n", What); return; }
    Log("MwGpuKmd:     %s %08x: CCB write %x read %x dep %x mask %x, sync %u (job %u); DM %u, CCB %08x ctl %08x, "
        "mem %08x, id %u\n", What, J->CtxAddr, J->CcbCtl->ui32WriteOffset, J->CcbCtl->ui32ReadOffset,
        J->CcbCtl->ui32DepOffset, J->CcbCtl->ui32WrapMask, J->Sync ? *J->Sync : 0u, J->SyncValue, f->eDM,
        f->psCCB.ui32Addr, f->psCCBCtl.ui32Addr, f->psFWMemContext.ui32Addr, f->ui32ServerCommonContextID);
}

VOID MwHwRewake(PVOID Ctx, ULONG Type, ULONG Fence, ULONG Try)
{
    MW_CMPCTX *c = (MW_CMPCTX *)Ctx;
    RGXFWIF_KCCB_CMD n, k;
    ULONG r0, w0, sync0, ok1, ok2, ev;
    static volatile LONG nTrace, nLog;
    if (Type != MW_CTX_TRANSFER || !c || !c->Fw || !g_FwRunning || c->Gen != (ULONG)g_FwGen) return;
    KccbLock();
    r0 = c->Job.CcbCtl->ui32ReadOffset; w0 = c->Job.CcbCtl->ui32WriteOffset; sync0 = *c->Job.Sync;
    ev = Rgx(RGX_CR_EVENT_STATUS);
    RtlZeroMemory(&n, sizeof(n));
    n.eCmdType = RGXFWIF_KCCB_CMD_NOTIFY_WRITE_OFFSET_UPDATE;
    n.uCmdData.sWriteOffsetUpdateData.psContext.ui32Addr = c->Job.CtxAddr;
    ok1 = GpuFwSendCmd(&g_Fw, &n) != ~0u;
    RtlZeroMemory(&k, sizeof(k));
    k.eCmdType = RGXFWIF_KCCB_CMD_KICK;
    k.uCmdData.sCmdKickData.psContext.ui32Addr  = c->Job.CtxAddr;
    k.uCmdData.sCmdKickData.ui32CWoffUpdate     = c->Job.Woff;
    k.uCmdData.sCmdKickData.ui32CWrapMaskUpdate = c->Job.CcbSize - 1;
    ok2 = GpuFwSendCmd(&g_Fw, &k) != ~0u;
    KccbUnlock();
    { LONG l = InterlockedIncrement(&nLog); if (l > 100 && l % 100) return; }
    KeStallExecutionProcessor(1000);
    Log("MwGpuKmd: rewake %u of transfer fence %u, context %08x: notify %u kick %u; CCB read %x -> %x (write %x), "
        "sync %u -> %u (job %u), GPU events %08x\n", Try, Fence, c->Job.CtxAddr, ok1, ok2, r0, c->Job.CcbCtl->ui32ReadOffset, w0, sync0,
        *c->Job.Sync, c->Job.SyncValue, ev);
    if (InterlockedIncrement(&nTrace) <= 4) MwHwDumpTrace();
}

VOID MwHwDumpCtx(PVOID Ctx, ULONG Type)
{
    if (!Ctx) return;
    if (Type == MW_CTX_RENDER) {
        MW_RENDERCTX *r = (MW_RENDERCTX *)Ctx;
        if (!r->Made) return;
        DumpJobCtx("TA", &r->R.Ta);
        DumpJobCtx("3D", &r->R.D3);
    } else {
        DumpJobCtx(Type == MW_CTX_TRANSFER ? "TDM" : "CDM", &((MW_CMPCTX *)Ctx)->Job);
    }
}

VOID MwHwRenderCtxFree(PVOID Ctx)
{
    MW_RENDERCTX *c = (MW_RENDERCTX *)Ctx;
    if (!c) return;
    if (c->Made && g_FwRunning && c->Gen == (ULONG)g_FwGen) {
        CleanLock();
        if (!GpuRenderCtxFree(&c->R, &g_Fw)) Log("MwGpuKmd: render context still held by the firmware, memory kept\n");
        CleanUnlock();
    }
    ExFreePoolWithTag(c, TAG);
}

BOOLEAN MwHwKickRender(PVOID *pCtx, PVOID MemCtx, const VOID *Static, ULONG StaticSize, VOID *Job, ULONG JobSize,
                       volatile ULONG **pSync, ULONG *pJob)
{
    MW_MEMCTX *m = (MW_MEMCTX *)MemCtx;
    MW_RENDERCTX *c = (MW_RENDERCTX *)*pCtx;
    MW_RENDER_JOB *j = (MW_RENDER_JOB *)Job;
    PUCHAR cmds = (PUCHAR)(j + 1);
    BOOLEAN ok;

    if (!g_FwRunning) return FALSE;
    MemCtxRenew(m);
    if (!m || !m->FwCtx || m->Gen != (ULONG)g_FwGen) { Log("MwGpuKmd: render kick without a GPU address space\n"); return FALSE; }
    if (JobSize < sizeof(*j) || (ULONG64)sizeof(*j) + j->TaSize + j->D3Size + j->PrSize > JobSize ||
        j->TaSize == 0 || j->D3Size == 0 || j->HwrtFwAddr == 0) return FALSE;
    KccbLock();
    {
        ULONG k, r;
        BOOLEAN known = FALSE;
        for (k = 0; k < ARRAY_SIZE(g_Hwrt) && !known; k++)
            if (g_Hwrt[k].Owner && g_Hwrt[k].Gen == (ULONG)g_FwGen)
                for (r = 0; r < GPU_NUM_RTDATAS; r++) if (g_Hwrt[k].FwAddr[r] == j->HwrtFwAddr) known = TRUE;
        if (!known) {
            static volatile LONG n;
            if (InterlockedIncrement(&n) <= 8) Log("MwGpuKmd: render kick with unknown HWRT data %08x, dropped\n", j->HwrtFwAddr);
            KccbUnlock();
            return FALSE;
        }
    }
    if (!c) {
        c = (MW_RENDERCTX *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*c), TAG);
        if (!c) { KccbUnlock(); return FALSE; }
        *pCtx = c;
    }
    if (!c->Made || c->Gen != (ULONG)g_FwGen || c->Mem != m) {
        if (!GpuRenderCtxInit(&c->R, &g_Fw, m->FwCtxAddr, Static, StaticSize, (IMG_UINT32)InterlockedAdd(&g_CtxIds, 2) - 1)) {
            Log("MwGpuKmd: render context setup failed\n");
            c->Made = FALSE;
            KccbUnlock();
            return FALSE;
        }
        c->Made = TRUE; c->Mem = m; c->Gen = (ULONG)g_FwGen;
        Log("MwGpuKmd: render context: TA %08x, 3D %08x, memory context %08x\n", c->R.Ta.CtxAddr, c->R.D3.CtxAddr, m->FwCtxAddr);
    }
    ok = GpuRenderKick(&c->R, &g_Fw, j->HwrtFwAddr, cmds, j->TaSize, cmds + j->TaSize, j->D3Size,
                       j->PrSize ? cmds + j->TaSize + j->D3Size : NULL, j->PrSize, 0);
    *pSync = c->R.D3.Sync;
    if (pJob) *pJob = c->R.D3.SyncValue;
    KccbUnlock();
    return ok;
}

BOOLEAN MwHwKickNullAsync(volatile ULONG **pSync, ULONG *pJob)
{
    BOOLEAN ok;
    if (!g_FwRunning || !g_Job.Ctx) return FALSE;
    KccbLock();
    ok = GpuJobKick(&g_Job, &g_Fw, RGXFWIF_CCB_CMD_TYPE_NULL, NULL, 0, 0);
    *pSync = g_Job.Sync;
    *pJob = g_Job.SyncValue;
    KccbUnlock();
    return ok;
}

VOID MwHwSlcFlush(VOID)
{
    if (!g_FwRunning) return;
    KccbLock();
    GpuReplaySlcFlush(&g_Fw);
    KccbUnlock();
}

VOID MwHwDumpTrace(VOID)
{
    if (g_FwRunning) GpuFwDumpTrace(&g_Fw, 60);
}
