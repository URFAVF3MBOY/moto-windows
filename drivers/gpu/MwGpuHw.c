/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <ntddk.h>
#include <ntstrsafe.h>
#include "MwLog.h"
#include "MwGpuHw.h"
#include "MwUapi.h"
#include "MwVideo.h"

#ifndef ARM64_DC_CIVAC
#define ARM64_DC_CIVAC  0x1bf1
#endif
#ifndef ARM64_AT_S1E1R
#define ARM64_AT_S1E1R  0x03c0
#endif
#ifndef ARM64_PAR_EL1
#define ARM64_PAR_EL1   0x43a0
#endif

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
    { 0x1C804000, 0x1000,   NULL },
    { 0x1C00F000, 0x1000,   NULL },
    { 0x10238000, 0x1000,   NULL },
    { 0x14002000, 0x1000,   NULL },
    { 0x14004000, 0x1000,   NULL },
    { 0x14006000, 0x1000,   NULL },
    { 0x14017000, 0x1000,   NULL },
    { 0x14021000, 0x1000,   NULL },
    { 0x14022000, 0x1000,   NULL },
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
    Log("gpu: no mapping for %llx\n", pa);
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
#define GPU_FW_TRACE_START ((g_MwFlags & MW_TEST_TRACE) ? GPU_FW_TRACE_GROUPS : (RGXFWIF_LOG_TYPE_TRACE | RGXFWIF_LOG_TYPE_GROUP_HWR))
#include "..\gpu-probe\GpuFw.c"
#include "..\gpu-probe\GpuMem.c"
static BOOLEAN KccbYield(VOID);
#include "..\gpu-probe\GpuJob.c"
#include "..\gpu-probe\GpuReplay.c"
#include "..\gpu-probe\GpuRender.c"
#pragma warning(pop)

static GPU_FW  g_Fw;
static PUCHAR  g_FwImage;
static ULONG   g_FwImageLen;
static volatile LONG g_Powered;
static volatile LONG g_FwRunning;
static ULONG64 g_Bvnc;
static GPU_MEMCTX g_JobMem;
static GPU_JOBCTX g_Job;
static MDL *g_PbMdl[2048];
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
    IMG_UINT32   Local, Global;
    PVOID        Owner;
    ULONG        Gen;
} g_Hwrt[1024];
static volatile LONG g_GrowReq[8];
static RGXFWIF_FWCCB_CMD_FREELISTS_RECONSTRUCTION_DATA g_RecReq[4];
static volatile LONG g_RecFull[4];
static volatile LONG64 g_FaultPc, g_FaultVa;
static VOID KccbLock(VOID);
static VOID KccbUnlock(VOID);
static VOID ClkStart(VOID);
static VOID ClkStop(VOID);
static volatile LONG g_ClkIdx;
static GPU_REPLAY g_Rp;
static volatile LONG g_Irqs, g_IrqsOurs;
volatile LONG64 g_MwStats[16];
volatile LONG g_MwFlags = 0x440;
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

static VOID FwFreeBlock(GPU_BLOCK *b);

static BOOLEAN FwAllocPbPages(GPU_BLOCK *b, ULONG size)
{
    PHYSICAL_ADDRESS lo, hi, skip;
    PVOID va;
    PMDL mdl;
    lo.QuadPart = 0;
    hi.QuadPart = 0xFFFFFFFFFLL;
    skip.QuadPart = 0;
    mdl = MmAllocatePagesForMdlEx(lo, hi, skip, size, MmWriteCombined, MM_ALLOCATE_FULLY_REQUIRED);
    if (!mdl) return FALSE;
    va = MmGetMdlByteCount(mdl) == size ?
         MmMapLockedPagesSpecifyCache(mdl, KernelMode, MmWriteCombined, NULL, FALSE, (MM_PAGE_PRIORITY)(NormalPagePriority | MdlMappingNoExecute)) : NULL;
    if (!va) { MmFreePagesFromMdl(mdl); ExFreePool(mdl); return FALSE; }
    MwHwCleanRange(va, size);
    MmUnmapLockedPages(va, mdl);
    g_PbMdl[b - g_Pb] = mdl;
    b->Va = (IMG_UINT8 *)mdl;
    b->Pa = (IMG_UINT64)(ULONG_PTR)MmGetMdlPfnArray(mdl);
    b->Size = size;
    return TRUE;
}

static BOOLEAN FwAllocPb(GPU_BLOCK *b, ULONG size)
{
    PHYSICAL_ADDRESS lo, hi, bound;
    if (g_MwFlags & 0x8000) return FwAllocPbPages(b, size);
    if (FwAllocBlock(b, size)) return TRUE;
    lo.QuadPart = 0x100000000LL;
    hi.QuadPart = 0xFFFFFFFFFLL;
    bound.QuadPart = 0;
    b->Va = (IMG_UINT8 *)MmAllocateContiguousMemorySpecifyCache(size, lo, hi, bound, MmWriteCombined);
    if (!b->Va) {
        if (!FwAllocPbPages(b, size)) return FALSE;
        Log("gpu: parameter buffer of %u KiB made of single pages\n", size >> 10);
        return TRUE;
    }
    b->Pa = (IMG_UINT64)MmGetPhysicalAddress(b->Va).QuadPart;
    b->Size = size;
    Log("gpu: parameter buffer of %u KiB above 4 GiB at %llx\n", size >> 10, b->Pa);
    return TRUE;
}

static VOID FwFreeBlock(GPU_BLOCK *b)
{
    if (b >= g_Pb && b < g_Pb + ARRAY_SIZE(g_Pb) && g_PbMdl[b - g_Pb]) {
        PMDL mdl = g_PbMdl[b - g_Pb];
        g_PbMdl[b - g_Pb] = NULL;
        MmFreePagesFromMdl(mdl);
        ExFreePool(mdl);
    } else if (b->Va) MmFreeContiguousMemorySpecifyCache(b->Va, b->Size, MmWriteCombined);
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
        Log("gpu: replay %u: file %u bytes, %u KiB of GPU memory\n", n + 1, len, need >> 10);
        if (need != 0 && (g_Rp.Data.Va == NULL || g_Rp.Data.Size < need)) {
            FwFreeBlock(&g_Rp.Data);
            if (!FwAllocBlock(&g_Rp.Data, (need + 0xFFF) & ~0xFFFu)) need = 0;
        }
        if (need != 0 && (g_Rp.Mem.Tables.Va != NULL || FwAllocBlock(&g_Rp.Mem.Tables, GPU_RP_TABLES))) {
            Log("gpu: replay %u %s\n", n + 1, GpuReplayRun(&g_Rp, &g_Fw, img, len, 2 + n) ? "MATCHES" : "does not match");
        } else {
            Log("gpu: replay: bad file or no memory\n");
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
    if (!NT_SUCCESS(s)) { Log("gpu: no rgx.fw (%x), firmware not started\n", s); return FALSE; }
    s = ZwQueryInformationFile(h, &io, &info, sizeof(info), FileStandardInformation);
    if (NT_SUCCESS(s) && (info.EndOfFile.QuadPart < 0x2000 || info.EndOfFile.QuadPart > 0x100000)) s = STATUS_INVALID_IMAGE_FORMAT;
    if (NT_SUCCESS(s)) {
        g_FwImageLen = (ULONG)info.EndOfFile.QuadPart;
        g_FwImage = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, g_FwImageLen, TAG);
        s = g_FwImage ? ZwReadFile(h, NULL, NULL, NULL, &io, g_FwImage, g_FwImageLen, NULL, NULL) : STATUS_NO_MEMORY;
        if (NT_SUCCESS(s) && io.Information != g_FwImageLen) s = STATUS_END_OF_FILE;
    }
    ZwClose(h);
    if (!NT_SUCCESS(s)) { Log("gpu: reading rgx.fw failed (%x)\n", s); FwFree(); return FALSE; }
    if (!FwAllocBlock(&g_Fw.Main, GPU_FW_MAIN_SIZE) || !FwAllocBlock(&g_Fw.Cfg, GPU_FW_CFG_SIZE) ||
        !FwAllocBlock(&g_Fw.Pt, GPU_FW_PT_SIZE)) {
        Log("gpu: can't allocate firmware memory\n");
        FwFree();
        return FALSE;
    }
    Log("gpu: rgx.fw %u bytes; firmware memory main %llx config %llx tables %llx\n", g_FwImageLen, g_Fw.Main.Pa,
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
        if (!g_Win[i].Va) { Log("gpu: can't map %llx\n", g_Win[i].Pa); return FALSE; }
    }
    return TRUE;
}

static __declspec(align(64)) volatile UINT32 g_Recipe[112];
static volatile UINT32 *RecipeGet(VOID)
{
    MwHwCleanRange((VOID *)g_Recipe, sizeof(g_Recipe));
    return g_Recipe;
}

NTSTATUS MwHwStart(VOID)
{
    ULONG lo, hi, i;

    if (g_Powered) return STATUS_SUCCESS;
    if (!MapWindows()) return STATUS_INSUFFICIENT_RESOURCES;
    GpuLogState("start, as found");
    InterlockedExchange(&g_ClkIdx, 0);
    if (!GpuPowerOn(390)) {
        GpuLogState("power-on failed");
        GpuPowerOff();
        return STATUS_DEVICE_NOT_CONNECTED;
    }
    if (!GpuMtcmos(GPU_SPM_MFG2, "MFG2", FALSE, TRUE)) Log("gpu: MFG2 didn't come up, MFG1 only\n");
    lo = Rgx(RGX_CR_CORE_ID);
    hi = Rgx(RGX_CR_CORE_ID + 4);
    g_Bvnc = ((ULONG64)hi << 32) | lo;
    Log("gpu: GPU on, BVNC %u.%u.%u.%u\n", hi >> 16, hi & 0xFFFF, lo >> 16, lo & 0xFFFF);
    if ((hi >> 16) != 35 || (lo >> 16) != 408) {
        Log("gpu: unexpected core id, powering off\n");
        GpuPowerOff();
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    InterlockedExchange(&g_Powered, 1);
    ClkStart();

    mGpuFwRecipe = RecipeGet;
    Log("gpu: resume steps at %llx\n", (ULONG64)MmGetPhysicalAddress((PVOID)g_Recipe).QuadPart);
    mGpuFwYield = NULL;
    if (FwLoad()) {
        for (i = 0; i < 2 && !g_FwRunning; i++) {
            if (!GpuFwPrepare(&g_Fw, g_FwImage, g_FwImageLen)) { Log("gpu: firmware image preparation failed\n"); break; }
            if (GpuFwStart(&g_Fw, 1000, i == 1)) { InterlockedIncrement(&g_FwGen); InterlockedExchange(&g_FwRunning, 1); }
            Log("gpu: firmware %s\n", g_FwRunning ? "STARTED" : "did not start");
            if (!g_FwRunning) GpuFwStop();
        }
        if (g_FwRunning) {
            GpuStall(5000);
            GpuFwHealthCheck(&g_Fw);
            if ((g_JobMem.Tables.Va != NULL || FwAllocBlock(&g_JobMem.Tables, GPU_MEMCTX_TABLES)) &&
                GpuMemCtxInit(&g_JobMem, &g_Fw) && GpuJobCtxInit(&g_Job, &g_Fw, g_JobMem.FwCtxAddr, RGXFWIF_DM_GP)) {
                Log("gpu: job context at %08x, CCB at %08x, sync at %08x\n", g_Job.CtxAddr,
                    g_Job.Ctx->psCCB.ui32Addr, g_Job.SyncAddr);
                for (i = 0; i < 2; i++) Log("gpu: self-test job %u %s\n", i + 1, GpuJobKickNull(&g_Job, &g_Fw, 100) ? "DONE" : "FAILED");
            } else {
                Log("gpu: job context setup failed\n");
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
    ClkStop();
    if (!g_Powered) return;
    Log("gpu: GPU stop, interrupts %u (ours %u), firmware messages %u\n", g_Irqs, g_IrqsOurs, g_Fw.FwccbMsgs);
    if (g_FwRunning) {
        GpuFwLogBoot(&g_Fw, "stop");
        GpuFwPowerOffReq(&g_Fw);
        GpuFwDumpTrace(&g_Fw, 30);
        InterlockedExchange(&g_FwRunning, 0);
        GpuFwStop();
    }
    KccbLock();
    InterlockedExchange(&g_Powered, 0);
    GpuPowerOff();
    KccbUnlock();
    GpuLogState("after off");
}

BOOLEAN MwHwRestart(VOID)
{
    ULONG64 t0 = KeQueryInterruptTime();
    if (!g_Powered) return FALSE;
    KccbLock();
    Log("gpu: GPU restart (firmware %s)\n", g_FwRunning ? "running" : "not running");
    if (g_FwRunning) GpuFwDumpTrace(&g_Fw, g_Fw.Dead ? 150 : 20);
    InterlockedExchange(&g_FwRunning, 0);
    GpuFwStop();
    InterlockedExchange(&g_Powered, 0);
    GpuPowerOff();
    KccbUnlock();
    MwHwStart();
    Log("gpu: GPU restart done in %llu ms, firmware %s\n", (KeQueryInterruptTime() - t0) / 10000,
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

VOID MwHwCleanRange(VOID *Va, SIZE_T Len)
{
    ULONG_PTR a = (ULONG_PTR)Va & ~(ULONG_PTR)63, e = (ULONG_PTR)Va + Len;
    __dsb(_ARM64_BARRIER_SY);
    for (; a < e; a += 64) __sys(ARM64_DC_CIVAC, (__int64)a);
    __dsb(_ARM64_BARRIER_SY);
}

ULONG MwHwMemType(VOID *Va)
{
    KIRQL irql;
    ULONG64 par;
    KeRaiseIrql(HIGH_LEVEL, &irql);
    __sys(ARM64_AT_S1E1R, (__int64)(ULONG_PTR)Va);
    __isb(_ARM64_BARRIER_SY);
    par = (ULONG64)_ReadStatusReg(ARM64_PAR_EL1);
    KeLowerIrql(irql);
    return (par & 1) ? 0x100 : (ULONG)(par >> 56);
}

static struct { ULONG Id, Job; ULONG64 Time; } g_Sent[512];
static ULONG g_SentNext;
static VOID SentNote(const GPU_JOBCTX *j)
{
    ULONG i = g_SentNext++ % ARRAY_SIZE(g_Sent);
    g_Sent[i].Id = j->Ctx ? j->Ctx->ui32ServerCommonContextID : 0;
    g_Sent[i].Job = j->SyncValue;
    g_Sent[i].Time = KeQueryInterruptTime();
}
static VOID SentLog(ULONG Id)
{
    ULONG64 now = KeQueryInterruptTime();
    ULONG i, n, next = g_SentNext;
    for (i = 1, n = 0; i <= ARRAY_SIZE(g_Sent) && n < 4; i++) {
        ULONG k = (next - i) % ARRAY_SIZE(g_Sent);
        if (g_Sent[k].Id != Id || !g_Sent[k].Time) continue;
        Log("gpu:   context %u: job %u sent %llu ms ago\n", Id, g_Sent[k].Job, (now - g_Sent[k].Time) / 10000);
        n++;
    }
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
            Log("gpu: firmware asks to grow free list %u\n", id);
        } else if (Cmd->eCmdType == RGXFWIF_FWCCB_CMD_CONTEXT_RESET_NOTIFICATION) {
            CONST RGXFWIF_FWCCB_CMD_CONTEXT_RESET_DATA *r = &Cmd->uCmdData.sCmdContextResetNotification;
            Log("gpu: firmware reset context %u (DM %u): reason %u, job %u, flags %x, PC %llx, fault address %llx\n",
                r->ui32ServerCommonContextID, (ULONG)r->eDM, (ULONG)r->eResetReason, r->ui32ResetJobRef, r->ui32Flags,
                r->ui64PCAddress, r->sFaultAddress.uiAddr);
            SentLog(r->ui32ServerCommonContextID);
            if (r->ui32Flags & RGXFWIF_FWCCB_CMD_CONTEXT_RESET_FLAG_PF) {
                InterlockedExchange64(&g_FaultVa, (LONG64)r->sFaultAddress.uiAddr);
                InterlockedExchange64(&g_FaultPc, (LONG64)r->ui64PCAddress);
            }
        } else if (Cmd->eCmdType == RGXFWIF_FWCCB_CMD_FREELISTS_RECONSTRUCTION) {
            for (k = 0; k < ARRAY_SIZE(g_RecReq); k++)
                if (!g_RecFull[k]) {
                    g_RecReq[k] = Cmd->uCmdData.sCmdFreeListsReconstruction;
                    InterlockedExchange(&g_RecFull[k], 1);
                    break;
                }
            Log("gpu: firmware asks to rebuild %u free lists%s\n",
                Cmd->uCmdData.sCmdFreeListsReconstruction.ui32FreelistsCount, k == ARRAY_SIZE(g_RecReq) ? ": NO ROOM" : "");
        } else {
            Log("gpu: firmware message %x\n", (ULONG)Cmd->eCmdType);
        }
        Ctl->ui32ReadOffset = (Ctl->ui32ReadOffset + 1) & Ctl->ui32WrapMask;
        n++;
    }
    GPU_BARRIER();
    g_Fw.FwccbMsgs += n;
}

static BOOLEAN FlRebuild(ULONG i)
{
    IMG_UINT64 pa[ARRAY_SIZE(g_Fl[0].Pb)];
    ULONG j;
    if (!g_Fl[i].Sys || g_Fl[i].NPb > ARRAY_SIZE(pa)) return FALSE;
    for (j = 0; j < g_Fl[i].NPb; j++) {
        if (!g_Pb[g_Fl[i].Pb[j]].Va) return FALSE;
        pa[j] = g_Pb[g_Fl[i].Pb[j]].Pa;
    }
    if (!GpuFlRebuild(&g_Fl[i].F, (volatile IMG_UINT8 *)g_Fl[i].Sys, pa, g_Fl[i].NPb)) return FALSE;
    MwHwCleanRange(g_Fl[i].Sys, GPU_FL_STATE_SIZE + (SIZE_T)g_Fl[i].F.MaxPages * 4);
    return TRUE;
}

static VOID FlReconstruct(const RGXFWIF_FWCCB_CMD_FREELISTS_RECONSTRUCTION_DATA *Req)
{
    static UCHAR mark[ARRAY_SIZE(g_Fl)];
    RGXFWIF_KCCB_CMD Cmd;
    ULONG n = min(Req->ui32FreelistsCount, RGXFWIF_MAX_FREELISTS_TO_RECONSTRUCT), i, j, h, pass, done = 0, bad = 0, ok = 0;
    RtlZeroMemory(&Cmd, sizeof(Cmd));
    Cmd.eCmdType = RGXFWIF_KCCB_CMD_FREELISTS_RECONSTRUCTION_UPDATE;
    Cmd.uCmdData.sFreeListsReconstructionData.ui32FreelistsCount = n;
    KccbLock();
    RtlZeroMemory(mark, sizeof(mark));
    for (i = 0; i < ARRAY_SIZE(g_Fl); i++)
        if (g_Fl[i].F.Fw && g_Fl[i].Gen == (ULONG)g_FwGen)
            for (j = 0; j < n; j++) if (g_Fl[i].F.Id == Req->aui32FreelistIDs[j]) mark[i] = 1;
    for (pass = 0; pass < 2; pass++)
        for (h = 0; h < ARRAY_SIZE(g_Hwrt); h++) {
            ULONG l = ~0u, g = ~0u;
            if (!g_Hwrt[h].Owner || g_Hwrt[h].Gen != (ULONG)g_FwGen) continue;
            for (i = 0; i < ARRAY_SIZE(g_Fl); i++) {
                if (!g_Fl[i].F.Fw || g_Fl[i].Gen != (ULONG)g_FwGen) continue;
                if (g_Fl[i].F.FwAddr == g_Hwrt[h].Local) l = i;
                if (g_Fl[i].F.FwAddr == g_Hwrt[h].Global) g = i;
            }
            if (l == ~0u || g == ~0u) continue;
            if (pass == 0 && mark[l]) mark[g] = 1;
            if (pass == 1 && mark[g]) mark[l] = 1;
        }
    for (i = 0; i < ARRAY_SIZE(g_Fl); i++) {
        if (!mark[i]) continue;
        if (!FlRebuild(i)) { bad++; mark[i] = 0; continue; }
        done++;
        for (h = 0; h < ARRAY_SIZE(g_Hwrt); h++)
            if (g_Hwrt[h].Owner && g_Hwrt[h].Gen == (ULONG)g_FwGen && g_Hwrt[h].Local == g_Fl[i].F.FwAddr)
                for (j = 0; j < GPU_NUM_RTDATAS; j++) {
                    volatile RGXFWIF_HWRTDATA *d = (volatile RGXFWIF_HWRTDATA *)(g_Fw.Main.Va + g_Hwrt[h].Off3[1 + j]);
                    d->eState = RGXFWIF_RTDATA_STATE_HWR;
                    d->ui32HWRTDataFlags &= ~HWRTDATA_HAS_LAST_TA;
                }
    }
    for (j = 0; j < n; j++) {
        IMG_UINT32 id = Req->aui32FreelistIDs[j];
        for (i = 0; i < ARRAY_SIZE(g_Fl); i++) if (mark[i] && g_Fl[i].F.Id == id) break;
        if (i == ARRAY_SIZE(g_Fl)) id |= RGXFWIF_FREELISTS_RECONSTRUCTION_FAILED_FLAG; else ok++;
        Cmd.uCmdData.sFreeListsReconstructionData.aui32FreelistIDs[j] = id;
    }
    GPU_BARRIER();
    if (GpuFwSendCmd(&g_Fw, &Cmd) == ~0u) Log("gpu: free list rebuild answer: kernel CCB full\n");
    KccbUnlock();
    Log("gpu: free lists rebuilt after a fault: %u of %u asked for, %u in all, %u failed\n", ok, n, done, bad);
}

typedef struct {
    RGXFWIF_FWMEMCONTEXT *FwCtx;
    ULONG   FwCtxAddr;
    ULONG   FwOff;
    ULONG   Gen;
    ULONG64 Pc;
} MW_MEMCTX;

NTKERNELAPI PCHAR PsGetProcessImageFileName(PEPROCESS Process);
NTKERNELAPI PACCESS_TOKEN PsReferencePrimaryToken(PEPROCESS Process);
NTKERNELAPI VOID PsDereferencePrimaryToken(PACCESS_TOKEN Token);
NTKERNELAPI BOOLEAN SeTokenIsAdmin(PACCESS_TOKEN Token);
static struct { ULONG64 Pc, Used; ULONG Pid, Faults; CHAR Name[16]; } g_FaultProc[64];
static KSPIN_LOCK g_FaultProcLock;

VOID MwHwNoteProcess(PVOID MemCtx)
{
    MW_MEMCTX *m = (MW_MEMCTX *)MemCtx;
    ULONG pid = HandleToULong(PsGetCurrentProcessId()), i, k = 0;
    KIRQL irql;
    if (!m || !m->Pc) return;
    KeAcquireSpinLock(&g_FaultProcLock, &irql);
    for (i = 0; i < ARRAY_SIZE(g_FaultProc); i++) {
        if (g_FaultProc[i].Pc == m->Pc) { k = i; break; }
        if (g_FaultProc[i].Used < g_FaultProc[k].Used) k = i;
    }
    if (g_FaultProc[k].Pc != m->Pc || g_FaultProc[k].Pid != pid) {
        RtlZeroMemory(&g_FaultProc[k], sizeof(g_FaultProc[k]));
        g_FaultProc[k].Pc = m->Pc;
        g_FaultProc[k].Pid = pid;
        RtlCopyMemory(g_FaultProc[k].Name, PsGetProcessImageFileName(PsGetCurrentProcess()), 15);
    }
    g_FaultProc[k].Used = KeQueryInterruptTime();
    KeReleaseSpinLock(&g_FaultProcLock, irql);
}

static VOID FaultCount(ULONG64 Pc, ULONG64 Va)
{
    static ULONG total;
    CHAR name[16] = "?";
    ULONG pid = 0, n = 0, i;
    KIRQL irql;
    LARGE_INTEGER t;
    TIME_FIELDS f;
    WCHAR w[128];
    KeAcquireSpinLock(&g_FaultProcLock, &irql);
    for (i = 0; i < ARRAY_SIZE(g_FaultProc); i++)
        if (g_FaultProc[i].Pc == Pc) {
            n = ++g_FaultProc[i].Faults;
            pid = g_FaultProc[i].Pid;
            RtlCopyMemory(name, g_FaultProc[i].Name, sizeof(name));
            break;
        }
    KeReleaseSpinLock(&g_FaultProcLock, irql);
    KeQuerySystemTime(&t);
    ExSystemTimeToLocalTime(&t, &t);
    RtlTimeToTimeFields(&t, &f);
    total++;
    Log("gpu: a job of %s (process %u) was lost to that fault at %02d:%02d:%02d: its %u., %u in all\n", name, pid,
        f.Hour, f.Minute, f.Second, n, total);
    if (NT_SUCCESS(RtlStringCbPrintfW(w, sizeof(w), L"%u, last %02d-%02d %02d:%02d:%02d %S (%u) at %llx", total, f.Month, f.Day,
                                      f.Hour, f.Minute, f.Second, name, pid, Va)))
        RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"gpu", L"Faults", REG_SZ, w, (ULONG)((wcslen(w) + 1) * sizeof(WCHAR)));
}

static NTSTATUS EscFaults(MW_ESC_FAULTCOUNT *e)
{
    ULONG pid = e->TestPid ? e->TestPid : HandleToULong(PsGetCurrentProcessId()), i, n = 0;
    ULONG64 pc = 0;
    KIRQL irql;
    if (e->TestPid) {
        PACCESS_TOKEN tok = PsReferencePrimaryToken(PsGetCurrentProcess());
        BOOLEAN admin = SeTokenIsAdmin(tok);
        PsDereferencePrimaryToken(tok);
        if (!admin) return STATUS_ACCESS_DENIED;
    }
    KeAcquireSpinLock(&g_FaultProcLock, &irql);
    for (i = 0; i < ARRAY_SIZE(g_FaultProc); i++)
        if (g_FaultProc[i].Pc && g_FaultProc[i].Pid == pid) { n += g_FaultProc[i].Faults; pc = g_FaultProc[i].Pc; }
    KeReleaseSpinLock(&g_FaultProcLock, irql);
    e->Count = n;
    if (e->TestPid) {
        if (!pc) return STATUS_NOT_FOUND;
        Log("gpu: test: a fault noted for process %u\n", pid);
        InterlockedExchange64(&g_FaultVa, 0x7E57000);
        InterlockedExchange64(&g_FaultPc, (LONG64)pc);
    }
    return STATUS_SUCCESS;
}

VOID MwHwProcessRequests(VOID)
{
    ULONG k, i;
    LONG64 pc = InterlockedExchange64(&g_FaultPc, 0);
    if (pc) {
        MwMmuFault((ULONG64)pc, (ULONG64)g_FaultVa);
        FaultCount((ULONG64)pc, (ULONG64)g_FaultVa);
    }
    for (k = 0; k < ARRAY_SIZE(g_RecReq); k++)
        if (g_RecFull[k]) {
            if (g_FwRunning) FlReconstruct(&g_RecReq[k]);
            InterlockedExchange(&g_RecFull[k], 0);
        }
    for (k = 0; k < ARRAY_SIZE(g_GrowReq); k++) {
        LONG id = InterlockedExchange(&g_GrowReq[k], 0);
        GPU_BLOCK *pb = NULL;
        RGXFWIF_KCCB_CMD Cmd;
        IMG_UINT32 delta = 0, newPages = 0, ready = 0;
        if (id == 0 || !g_FwRunning) continue;
        for (i = 0; i < ARRAY_SIZE(g_Fl); i++) if (g_Fl[i].F.Fw && g_Fl[i].F.Id == (ULONG)id && g_Fl[i].Gen == (ULONG)g_FwGen) break;
        if (i == ARRAY_SIZE(g_Fl)) { Log("gpu: grow: unknown free list %u\n", id); continue; }
        if (g_Fl[i].Sys && g_Fl[i].F.P.GrowPages) {
            ULONG j;
            if (g_Fl[i].NPb < ARRAY_SIZE(g_Fl[i].Pb))
                for (j = 0; j < ARRAY_SIZE(g_Pb); j++) if (!g_Pb[j].Va) { pb = &g_Pb[j]; break; }
            if (pb && !FwAllocPb(pb, g_Fl[i].F.P.GrowPages << GPU_PM_PAGE_SHIFT)) pb = NULL;
        }
        KccbLock();
        delta = GpuFlGrow(&g_Fl[i].F, pb ? (volatile IMG_UINT8 *)g_Fl[i].Sys : NULL, pb ? pb->Pa : 0,
                          pb ? g_Fl[i].F.P.GrowPages : 0, &newPages, &ready);
        if (delta) MwHwCleanRange(g_Fl[i].Sys, GPU_FL_STATE_SIZE + (SIZE_T)g_Fl[i].F.MaxPages * 4);
        if (pb && delta && g_Fl[i].NPb < ARRAY_SIZE(g_Fl[i].Pb)) g_Fl[i].Pb[g_Fl[i].NPb++] = (USHORT)(pb - g_Pb);
        RtlZeroMemory(&Cmd, sizeof(Cmd));
        Cmd.eCmdType = RGXFWIF_KCCB_CMD_FREELIST_GROW_UPDATE;
        Cmd.uCmdData.sFreeListGSData.sFreeListFWDevVAddr.ui32Addr = g_Fl[i].F.FwAddr;
        Cmd.uCmdData.sFreeListGSData.ui32DeltaPages = delta;
        Cmd.uCmdData.sFreeListGSData.ui32NewPages = newPages;
        Cmd.uCmdData.sFreeListGSData.ui32ReadyPages = ready;
        GpuFwSendCmd(&g_Fw, &Cmd);
        KccbUnlock();
        Log("gpu: free list %u grown by %u pages: %u pages, %u ready\n", id, delta, newPages, ready);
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

static FAST_MUTEX    g_KccbLock;
static FAST_MUTEX    g_CleanLock;
static volatile LONG g_KccbLockInit;
static PVOID volatile g_LockOwner;
static volatile ULONG64 g_LockTime;
volatile LONG g_MwAt;
volatile ULONG64 g_MwAtTime;
PVOID volatile g_MwWorker;

static VOID LockInit(VOID)
{
    if (InterlockedCompareExchange(&g_KccbLockInit, 1, 0) == 0) { ExInitializeFastMutex(&g_KccbLock); ExInitializeFastMutex(&g_CleanLock); InterlockedExchange(&g_KccbLockInit, 2); }
    while (g_KccbLockInit != 2) YieldProcessor();
}
static KPRIORITY g_LockOldPri;
static VOID KccbLock(VOID)
{
    KPRIORITY old = KeQueryPriorityThread(KeGetCurrentThread());
    BOOLEAN raise = !(g_MwFlags & 8) && old < MW_WORKER_PRIORITY;
    LockInit();
    if (raise) old = KeSetPriorityThread(KeGetCurrentThread(), MW_WORKER_PRIORITY);
    ExAcquireFastMutex(&g_KccbLock);
    g_LockOldPri = raise ? old : 0;
    g_LockOwner = KeGetCurrentThread(); g_LockTime = KeQueryInterruptTime();
}
static VOID KccbUnlock(VOID)
{
    KPRIORITY old = g_LockOldPri;
    g_LockOwner = NULL;
    ExReleaseFastMutex(&g_KccbLock);
    if (old) KeSetPriorityThread(KeGetCurrentThread(), old);
}
VOID MwHwLogWorker(VOID)
{
    ULONG64 now = KeQueryInterruptTime();
    PVOID o = g_LockOwner;
    Log("gpu: worker thread %p at line %d for %llu ms; command lock held by %p (%llu ms)\n", g_MwWorker, g_MwAt,
        (now - g_MwAtTime) / 10000, o, o ? (now - g_LockTime) / 10000 : 0);
}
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
        CleanLock();
        if (GpuFwJobsIdle() && GpuFwMmuInvalidate(&g_Fw, RGXFWIF_MMUCACHEDATA_FLAGS_PT | RGXFWIF_MMUCACHEDATA_FLAGS_PD |
                               RGXFWIF_MMUCACHEDATA_FLAGS_PC | RGXFWIF_MMUCACHEDATA_FLAGS_CTX_ALL))
        {
            GpuFwFree(&g_Fw, c->FwOff, sizeof(RGXFWIF_FWMEMCONTEXT));
            if (!GpuReplaySlcFlush(&g_Fw)) Log("gpu: SLC flush for a gone memory context failed\n");
        }
        else
            Log("gpu: MMU invalidate failed, memory context %08x kept\n", c->FwCtxAddr);
        CleanUnlock();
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

static volatile LONG g_MmuPending;
ULONG64 MwHwMemCtxPc(PVOID Handle) { return Handle ? ((MW_MEMCTX *)Handle)->Pc : 0; }
BOOLEAN MwHwMmuFlushLater(PVOID Handle, ULONG64 PcPa)
{
    MW_MEMCTX *c = (MW_MEMCTX *)Handle;
    if (!g_FwRunning || !c || !c->FwCtx || c->Gen != (ULONG)g_FwGen || c->Pc != PcPa) return FALSE;
    GPU_BARRIER();
    InterlockedExchange(&g_MmuPending, 1);
    return TRUE;
}
static VOID MmuBeforeKick(VOID)
{
    RGXFWIF_KCCB_CMD Cmd;
    if (!InterlockedExchange(&g_MmuPending, 0)) return;
    RtlZeroMemory(&Cmd, sizeof(Cmd));
    Cmd.eCmdType = RGXFWIF_KCCB_CMD_MMUCACHE;
    Cmd.uCmdData.sMMUCacheData.ui32CacheFlags = RGXFWIF_MMUCACHEDATA_FLAGS_PT | RGXFWIF_MMUCACHEDATA_FLAGS_PD |
                                                RGXFWIF_MMUCACHEDATA_FLAGS_PC | RGXFWIF_MMUCACHEDATA_FLAGS_CTX_ALL;
    Cmd.uCmdData.sMMUCacheData.sMMUCacheSync.ui32Addr = g_Fw.MmuSyncAddr;
    Cmd.uCmdData.sMMUCacheData.ui32MMUCacheSyncUpdateValue = g_Fw.MmuSyncNext++;
    if (GpuFwSendCmd(&g_Fw, &Cmd) == ~0u) {
        InterlockedExchange(&g_MmuPending, 1);
        Log("gpu: MMU invalidate before a kick: kernel CCB full\n");
    }
}

BOOLEAN MwHwMmuFlush(PVOID *Handle, ULONG64 PcPa)
{
    MW_MEMCTX *c = (MW_MEMCTX *)*Handle;
    BOOLEAN ok, clean;
    IMG_UINT32 Off;

    if (!g_FwRunning) return FALSE;
    if (KeGetCurrentIrql() > APC_LEVEL) { Log("gpu: MMU flush at IRQL %u skipped\n", KeGetCurrentIrql()); return FALSE; }
    clean = !c || c->FwCtx == NULL || c->Gen != (ULONG)g_FwGen || c->Pc != PcPa;
    if (clean) CleanLock(); else KccbLock();
    if (clean && !GpuFwJobsIdle()) { CleanUnlock(); return FALSE; }
    c = (MW_MEMCTX *)*Handle;
    if (!c) {
        c = (MW_MEMCTX *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*c), TAG);
        if (!c) { if (clean) CleanUnlock(); else KccbUnlock(); return FALSE; }
        *Handle = c;
    }
    if (c->FwCtx == NULL || c->Gen != (ULONG)g_FwGen) {
        if ((Off = GpuFwAlloc(&g_Fw, sizeof(RGXFWIF_FWMEMCONTEXT), 64, (void **)&c->FwCtx)) == 0) {
            Log("gpu: no firmware heap left for a memory context\n");
            c->FwCtx = NULL;
            if (clean) CleanUnlock(); else KccbUnlock();
            return FALSE;
        }
        c->FwCtxAddr = GpuFwAddrUc(Off);
        c->FwOff = Off;
        c->Gen = (ULONG)g_FwGen;
        c->FwCtx->uiPageCatBaseRegID = RGXFW_BIF_INVALID_PCREG;
        c->FwCtx->ui64FBCStateIDMask = 0;
        c->FwCtx->ui32FwMemCtxFlags  = 0;
        c->Pc = 0;
        Log("gpu: firmware memory context at %08x\n", c->FwCtxAddr);
        if (!GpuReplaySlcFlush(&g_Fw)) Log("gpu: SLC flush for a new memory context failed\n");
    }
    if (c->Pc != PcPa) {
        c->FwCtx->sPCDevPAddr.uiAddr = PcPa;
        c->Pc = PcPa;
    }
    GPU_BARRIER();
    ok = GpuFwMmuInvalidate(&g_Fw, RGXFWIF_MMUCACHEDATA_FLAGS_PT | RGXFWIF_MMUCACHEDATA_FLAGS_PD |
                            RGXFWIF_MMUCACHEDATA_FLAGS_PC | RGXFWIF_MMUCACHEDATA_FLAGS_CTX_ALL |
                            RGXFWIF_MMUCACHEDATA_FLAGS_INTERRUPT);
    if (clean) CleanUnlock(); else KccbUnlock();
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

static const struct { USHORT Mhz; UCHAR Vosel; } g_Opp[] = {
    { 390, 0x5C }, { 480, 0x66 }, { 570, 0x67 }, { 660, 0x68 }, { 720, 0x68 },
};
#define CLK_TICK_MS      250
#define CLK_HOT          800
#define CLK_TOO_HOT      850
#define CLK_COOL         770
static volatile LONG g_ClkMax, g_ClkFixed, g_ClkLimit, g_ClkBusy, g_ClkSwitches, g_ClkHeatDowns, g_ClkRefused;
static volatile LONG g_ClkHeatAdd;
#define CLK_DEFAULT_MHZ  660
ULONG g_MwClkMaxMhz = CLK_DEFAULT_MHZ;
#define BURST_PAUSE      1000000
#define BURST_LEN        10000000
static volatile LONG64 g_LastKick, g_BurstUntil;
static KEVENT g_ClkWake;
static PETHREAD g_ClkThread;
static VOID ClkKick(VOID);
static LONG ClkAllow(ULONG Mhz);
static volatile LONG g_ClkVosel = -1;
#define ECO_TICKS        6
#define ECO_ROOM         78
#define ECO_FULL         90
static VOID EcoStep(LONG Busy, LONG64 Flips, ULONG64 Now);
static volatile LONG g_EcoCap = ARRAY_SIZE(g_Opp) - 1, g_EcoUp;
static volatile LONG g_ClkExit;

ULONG64 MwHwClockHz(VOID) { return g_Powered ? g_Opp[g_ClkIdx].Mhz * 1000000ull : 0; }

#define PMIF2(off)       (0x1C804880ull + (off))
static BOOLEAN ClkPmifWait(ULONG State)
{
    ULONG i;
    for (i = 0; i < 1000; i++) {
        if (((GpuRd32(PMIF2(0x28)) >> 1) & 7) == State) return TRUE;
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}
static LONG ClkPmicRead(ULONG Addr)
{
    LONG v;
    if (!ClkPmifWait(0)) return -1;
    GpuWr32(PMIF2(0), (3u << 30) | (4u << 24) | Addr);
    if (!ClkPmifWait(6)) return -1;
    v = (LONG)(GpuRd32(PMIF2(0x14)) & 0xFF);
    GpuWr32(PMIF2(0x24), 1);
    return v;
}
static VOID ClkReadVolt(VOID)
{
    LONG v = -1, v2, i;
    KccbLock();
    for (i = 0; i < 4; i++) {
        v = ClkPmicRead(MT6363_VBUCK5_VOSEL); v2 = ClkPmicRead(MT6363_VBUCK5_VOSEL);
        if (v >= 0 && v == v2) break;
        v = -1;
    }
    KccbUnlock();
    InterlockedExchange(&g_ClkVosel, v);
}
static BOOLEAN ClkGo(LONG Idx)
{
    BOOLEAN ok = FALSE;
    LONG from;
    KccbLock();
    from = g_ClkIdx;
    if (g_Powered && Idx != from && (Idx < from || g_ClkVosel >= g_Opp[Idx].Vosel)) {
        ULONG mhz = g_Opp[Idx].Mhz, pcw = (ULONG)((((ULONG64)mhz << 2) << 14) / 26);
        GpuWr32(GPU_CLK_CFG, GpuRd32(GPU_CLK_CFG) & ~(1u << 4));
        GpuWr32(GPU_MFGPLL + 0x0C, (1u << 31) | (2u << 24) | (pcw & 0x3FFFFF));
        KeStallExecutionProcessor(30);
        GpuWr32(GPU_CLK_CFG, GpuRd32(GPU_CLK_CFG) | (1u << 4));
        InterlockedExchange(&g_ClkIdx, Idx);
        if (g_FwRunning) {
            RGXFWIF_KCCB_CMD c;
            RtlZeroMemory(&c, sizeof(c));
            c.eCmdType = RGXFWIF_KCCB_CMD_CORECLKSPEEDCHANGE;
            c.uCmdData.sCoreClkSpeedChangeData.ui32NewClockSpeed = mhz * 1000000u;
            g_Fw.RuntimeCfg->ui32CoreClockSpeed = mhz * 1000000u;
            GPU_BARRIER();
            GpuFwSendCmd(&g_Fw, &c);
        }
        ok = TRUE;
        { LONG n = InterlockedIncrement(&g_ClkSwitches);
          if (n <= 20 || n % 100 == 0) Log("gpu: clock: %u -> %u MHz (PLL %u), GPU %u.%u C, busy %d%%\n", g_Opp[from].Mhz, mhz,
                                          GpuPllMhz(), MwHwGpuTempDeci() / 10, MwHwGpuTempDeci() % 10, g_ClkBusy); }
    }
    KccbUnlock();
    return ok;
}
static VOID ClkKick(VOID)
{
    LONG64 now = (LONG64)KeQueryInterruptTime(), was = InterlockedExchange64(&g_LastKick, now);
    if (now - was < BURST_PAUSE) return;
    InterlockedExchange64(&g_BurstUntil, now + BURST_LEN);
    if (g_ClkThread && g_ClkIdx < g_ClkLimit) KeSetEvent(&g_ClkWake, 0, FALSE);
}
static VOID EcoStep(LONG Busy, LONG64 Flips, ULONG64 Now)
{
    static LONG   low = 8, ticks, sum, tryFrom = -1, good;
    static LONG64 flips0;
    static ULONG64 notBefore, wait = 100000000ull;
    const LONG top = ARRAY_SIZE(g_Opp) - 1, idx = g_ClkIdx;
    LONG avg, pics;
    if (Busy < 20 && low < 8 && !g_ClkFixed) { low++; ticks = 0; return; }
    if (Busy < 20 || g_ClkFixed || !g_ClkLimit) {
        low = 8; ticks = 0; sum = 0; tryFrom = -1; good = 0;
        if (g_EcoCap != top) InterlockedExchange(&g_EcoCap, top);
        wait = 100000000ull;
        return;
    }
    if (low == 8) notBefore = Now + 20000000ull;
    low = 0;
    if (Busy >= ECO_FULL && idx < top && g_EcoCap < top) {
        if (tryFrom >= 0) { notBefore = Now + wait; if (wait < 3200000000ull) wait *= 2; }
        else notBefore = Now + 30000000ull;
        InterlockedExchange(&g_EcoCap, top);
        ticks = 0; sum = 0; tryFrom = -1; good = 0;
        return;
    }
    if (!ticks) { flips0 = Flips; sum = 0; }
    else sum += Busy;
    if (++ticks <= ECO_TICKS) return;
    avg = sum / ECO_TICKS; pics = (LONG)(Flips - flips0); ticks = 0;
    if (good && pics * 100 < good * 93) {
        if (tryFrom >= 0) {
            InterlockedExchange(&g_EcoCap, tryFrom);
            notBefore = Now + wait; if (wait < 3200000000ull) wait *= 2;
        } else InterlockedExchange(&g_EcoCap, top);
        InterlockedExchange(&g_EcoUp, 1);
        tryFrom = -1; good = 0;
        return;
    }
    tryFrom = -1;
    if (pics > good) good = pics;
    if (idx > 0 && Now >= notBefore && avg * g_Opp[idx].Mhz <= ECO_ROOM * g_Opp[idx - 1].Mhz) {
        tryFrom = idx; good = pics;
        InterlockedExchange(&g_EcoCap, idx - 1);
    }
}
static VOID ClkThread(PVOID Ctx)
{
    LONG64 was = 0;
    ULONG64 wasT = 0, hotT = 0, coolT = 0, idleT = 0, tempT = 0;
    ULONG lastTemp = 0;
    UNREFERENCED_PARAMETER(Ctx);
    InterlockedCompareExchange(&g_ClkMax, ClkAllow(g_MwClkMaxMhz), 0);
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    while (!g_ClkExit) {
        LARGE_INTEGER t;
        LONG max = g_ClkMax, want, busy, idx = g_ClkIdx;
        LONG64 a = g_MwStats[MW_STAT_JOB_TIME], b = g_MwStats[MW_STAT_JOB_TIME + 1], sum = max(a, 0) + max(b, 0);
        LARGE_INTEGER f;
        ULONG64 q = (ULONG64)KeQueryPerformanceCounter(&f).QuadPart, now = KeQueryInterruptTime();
        ULONG temp = max ? MwHwGpuTempDeci() : 0;
        if (temp) { lastTemp = temp; tempT = now; }
        else if (max && now - tempT < 20000000ull) temp = lastTemp;
        if (temp) temp += (ULONG)g_ClkHeatAdd;
        busy = wasT && q > wasT ? (LONG)((sum - was) * 100 / (LONG64)(q - wasT)) : 0;
        was = sum; wasT = q;
        InterlockedExchange(&g_ClkBusy, busy);
        if (!max || !temp || temp >= CLK_TOO_HOT) {
            if (max && g_ClkLimit) InterlockedIncrement(&g_ClkHeatDowns);
            g_ClkLimit = 0; coolT = now;
        } else if (temp >= CLK_HOT) {
            coolT = now;
            if (g_ClkLimit > 0 && now - hotT > 10000000ull) { g_ClkLimit--; hotT = now; InterlockedIncrement(&g_ClkHeatDowns); }
        } else if (temp <= CLK_COOL) {
            if (g_ClkLimit < max && now - coolT > 40000000ull) { g_ClkLimit++; coolT = now; }
        } else coolT = now;
        if (g_ClkLimit > max) g_ClkLimit = max;
        if (busy >= 20) idleT = now;
        if (g_MwFlags & 0x10000) EcoStep(busy, g_MwStats[MW_STAT_FLIPS], now);
        else g_EcoCap = ARRAY_SIZE(g_Opp) - 1;
        want = g_ClkFixed || busy >= 45 || (LONG64)now < g_BurstUntil || InterlockedExchange(&g_EcoUp, 0) ? g_ClkLimit : now - idleT > 20000000ull ? 0 : min(idx, g_ClkLimit);
        if (!g_ClkFixed && want > g_EcoCap) want = g_EcoCap;
        if (want != idx && g_Powered) ClkGo(want);
        t.QuadPart = -10000ll * CLK_TICK_MS;
        KeWaitForSingleObject(&g_ClkWake, Executive, KernelMode, FALSE, g_ClkMax || g_ClkIdx ? &t : NULL);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}
static VOID ClkStart(VOID)
{
    HANDLE h;
    if (g_ClkThread) return;
    KeInitializeEvent(&g_ClkWake, SynchronizationEvent, FALSE);
    g_ClkExit = 0;
    if (!NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, ClkThread, NULL))) return;
    ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&g_ClkThread, NULL);
    ZwClose(h);
}
static VOID ClkStop(VOID)
{
    if (!g_ClkThread) return;
    InterlockedExchange(&g_ClkExit, 1);
    KeSetEvent(&g_ClkWake, 0, FALSE);
    KeWaitForSingleObject(g_ClkThread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(g_ClkThread);
    g_ClkThread = NULL;
    if (g_ClkIdx) ClkGo(0);
}
#define DVFSRC_PA        0x1C00F000ull
static NTSTATUS DramEscape(MW_ESC_DRAMCTL *e)
{
    static const ULONG64 pages[] = { DVFSRC_PA, 0x10238000ull, GPU_SPM,
        0x14002000ull, 0x14004000ull, 0x14006000ull, 0x14017000ull,
        0x14021000ull, 0x14022000ull };
    ULONG i;
    if (e->Count > MW_DRAM_REGS || e->Level > 7) return STATUS_INVALID_PARAMETER;
    for (i = 0; i < e->Count; i++) {
        ULONG pg = e->Off[i] >> 16, off = e->Off[i] & 0xFFFC;
        if (pg >= ARRAY_SIZE(pages) || off >= PAGE_SIZE) return STATUS_INVALID_PARAMETER;
        e->Regs[i] = GpuRd32(pages[pg] + off);
    }
    if (e->Set) {
        ULONG v, now;
        KccbLock();
        v = GpuRd32(DVFSRC_PA + 0x18);
        GpuWr32(DVFSRC_PA + 0x18, (v & ~(0xFu << 12)) | (e->Level << 12));
        KeStallExecutionProcessor(500);
        now = GpuRd32(DVFSRC_PA + 0x18);
        Log("gpu: DRAM: level %u asked for, SW_REQ %08x -> %08x, LEVEL %08x\n", e->Level, v, now, GpuRd32(DVFSRC_PA + 0x5F0));
        KccbUnlock();
    }
    return STATUS_SUCCESS;
}
static ULONG ClkMeasure(VOID)
{
    ULONG64 c0 = GPU_MFGPLL + 0x200, c1 = GPU_MFGPLL + 0x204;
    ULONG i, v;
    GpuWr32(c0, GpuRd32(c0) & ~(1u << 15));
    GpuWr32(c0, GpuRd32(c0) | (1u << 15));
    GpuWr32(c0, GpuRd32(c0) & ~7u);
    GpuWr32(c1, (GpuRd32(c1) & 0xFC00FFFFu) | (0x3FFu << 16));
    GpuWr32(c0, GpuRd32(c0) & 0x00FFFFFFu);
    GpuWr32(c0, GpuRd32(c0) | (1u << 12));
    GpuWr32(c0, GpuRd32(c0) | (1u << 4));
    for (i = 0; i < 100 && (GpuRd32(c0) & 0x10); i++) KeStallExecutionProcessor(10);
    v = i < 100 ? GpuRd32(c1) & 0xFFFF : 0;
    GpuWr32(c0, 0x8000);
    return v * 26000 / 1024;
}
static LONG ClkAllow(ULONG Mhz)
{
    LONG i, m = 0;
    ClkReadVolt();
    for (i = 1; i < (LONG)ARRAY_SIZE(g_Opp); i++) {
        if (g_Opp[i].Mhz > Mhz) break;
        if (g_ClkVosel < g_Opp[i].Vosel) { InterlockedIncrement(&g_ClkRefused); break; }
        m = i;
    }
    Log("gpu: clock: up to %u MHz allowed, VGPU VOSEL %x\n", g_Opp[m].Mhz, g_ClkVosel);
    return m;
}
static NTSTATUS ClkEscape(MW_ESC_CLOCKCTL *e)
{
    if (e->Set) {
        LONG m = ClkAllow(e->MaxMhz);
        InterlockedExchange(&g_ClkHeatAdd, (LONG)min(e->Set >> 8, 300u));
        g_ClkFixed = e->Fixed != 0;
        InterlockedExchange(&g_ClkMax, m);
        if (g_ClkThread) KeSetEvent(&g_ClkWake, 0, FALSE);
        Log("gpu: clock: up to %u MHz%s, VGPU VOSEL %x\n", g_Opp[m].Mhz, e->Fixed ? ", fixed" : "", g_ClkVosel);
    }
    e->MaxMhz = g_Opp[g_ClkMax].Mhz; e->Fixed = (ULONG)g_ClkFixed; e->Mhz = g_Opp[g_ClkIdx].Mhz;
    if (g_ClkVosel < 0) ClkReadVolt();
    e->MicroVolt = g_ClkVosel < 0 ? 0 : (ULONG)g_ClkVosel * 6250u;
    e->TempDeci = MwHwGpuTempDeci(); e->LimitMhz = g_Opp[g_ClkLimit].Mhz; e->BusyPercent = (ULONG)g_ClkBusy;
    KccbLock(); e->MeasuredKhz = g_Powered ? ClkMeasure() : 0; KccbUnlock();
    e->Switches = (ULONG)g_ClkSwitches; e->HeatDowns = (ULONG)g_ClkHeatDowns; e->Refused = (ULONG)g_ClkRefused;
    return STATUS_SUCCESS;
}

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
        Log("gpu: LVTS ctrl %08x msr %08x %08x: GPU %d mC\n", s_Lvts[0], raw[0], raw[1], best);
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
typedef struct {
    GPU_RENDERCTX R;
    MW_MEMCTX     *Mem;
    ULONG         Gen;
    BOOLEAN       Made;
    struct { IMG_UINT32 Hwrt; ULONG Value; } Used[16];
    ULONG         NUsed;
} MW_RENDERCTX;

static VOID SlcBeforeKick(VOID)
{
    RGXFWIF_KCCB_CMD Cmd;
    if (!(g_MwFlags & 4)) return;
    RtlZeroMemory(&Cmd, sizeof(Cmd));
    Cmd.eCmdType = RGXFWIF_KCCB_CMD_SLCFLUSHINVAL;
    Cmd.uCmdData.sSLCFlushInvalData.bInval     = IMG_TRUE;
    Cmd.uCmdData.sSLCFlushInvalData.bDMContext = IMG_FALSE;
    if (GpuFwSendCmd(&g_Fw, &Cmd) == ~0u) Log("gpu: SLC flush before a kick: kernel CCB full\n");
}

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
            Log("gpu: context %08x still held by the firmware, memory kept\n", c->Job.CtxAddr);
        }
        CleanUnlock();
    }
    ExFreePoolWithTag(c, TAG);
}

BOOLEAN MwHwKickUser(PVOID *pCtx, ULONG Type, PVOID MemCtx, const VOID *Static, ULONG StaticSize, const VOID *Cmd,
                     ULONG CmdSize, PVOID After, volatile ULONG **pSync, ULONG *pJob)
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
        Log("gpu: kick without a GPU address space (nothing mapped since the firmware started)\n");
        return FALSE;
    }
    if (StaticSize > (cmp ? sizeof(RGXFWIF_STATIC_COMPUTECONTEXT_STATE) : 256u)) return FALSE;
    ClkKick();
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
            Log("gpu: no firmware heap left for a context\n");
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
            } else Log("gpu: no firmware heap for a framework command\n");
        }
        c->Type = Type;
        c->Mem = m;
        c->Gen = (ULONG)g_FwGen;
        GPU_BARRIER();
        Log("gpu: %s context at %08x for memory context %08x (PC %llx)\n", cmp ? "compute" : "transfer",
            c->Job.CtxAddr, m->FwCtxAddr, m->Pc);
    }
    MmuBeforeKick();
    SlcBeforeKick();
    if (!cmp && CmdSize == 0) {
        RGXFWIF_KCCB_CMD n;
        static volatile LONG nn;
        RtlZeroMemory(&n, sizeof(n));
        n.eCmdType = RGXFWIF_KCCB_CMD_NOTIFY_WRITE_OFFSET_UPDATE;
        n.uCmdData.sWriteOffsetUpdateData.psContext.ui32Addr = c->Job.CtxAddr;
        if (GpuFwSendCmd(&g_Fw, &n) == ~0u) Log("gpu: TDM write offset update: kernel CCB full\n");
        else if (InterlockedIncrement(&nn) <= 20) Log("gpu: TDM write offset update for context %08x\n", c->Job.CtxAddr);
    }
    if (After && ((MW_RENDERCTX *)After)->Made && ((MW_RENDERCTX *)After)->Gen == (ULONG)g_FwGen &&
        !GpuJobFence(&c->Job, &((MW_RENDERCTX *)After)->R.D3, NULL)) { KccbUnlock(); return FALSE; }
    ok = GpuJobKick(&c->Job, &g_Fw, cmp ? RGXFWIF_CCB_CMD_TYPE_CDM : CmdSize ? RGXFWIF_CCB_CMD_TYPE_TQ_TDM : RGXFWIF_CCB_CMD_TYPE_NULL,
                    Cmd, CmdSize, 0);
    *pSync = c->Job.Sync;
    if (pJob) *pJob = c->Job.SyncValue;
    if (ok) SentNote(&c->Job);
    KccbUnlock();
    {
        static volatile LONG nCtx;
        if (!cmp && ++c->Kicks <= 2 && (c->Kicks == 2 || InterlockedIncrement(&nCtx) <= 10) && nCtx <= 10) {
            KeStallExecutionProcessor(1000);
            Log("gpu: trace after kick %u of transfer context %08x (CCB write %x read %x)\n", c->Kicks,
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
        {
            static volatile LONG nBig;
            if (len >= 0x100000 && nBig < 24 && InterlockedIncrement(&nBig) <= 24)
                Log("gpu: a program's graphics memory at %llx: type %x\n", (ULONG64)MmGetMdlPfnArray(mdl)[0] << 12, MwHwMemType((PVOID)(ULONG_PTR)va));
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
    if (slot == ARRAY_SIZE(g_Fl)) { Log("gpu: free list table full (%u)\n", (ULONG)ARRAY_SIZE(g_Fl)); return STATUS_NO_MEMORY; }
    for (k = 0; k < ARRAY_SIZE(g_Pb); k++) if (!g_Pb[k].Va) { pb = &g_Pb[k]; break; }
    if (!pb || !FwAllocPb(pb, bytes)) { Log("gpu: no memory for a %u KiB parameter buffer\n", bytes >> 10); return STATUS_NO_MEMORY; }
    KccbLock();
    __try {
        ProbeForWrite((PVOID)(ULONG_PTR)e->StateCpu, (SIZE_T)e->BufSize, sizeof(ULONG));
        ok = GpuFlInit(&F, &g_Fw, &P, (volatile IMG_UINT8 *)(ULONG_PTR)e->StateCpu, pb->Pa,
                       (IMG_UINT32)InterlockedIncrement(&g_FlIds));
        MwHwCleanRange((PVOID)(ULONG_PTR)e->StateCpu, (SIZE_T)(GPU_FL_STATE_SIZE + (ULONG64)P.MaxPages * 4));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = FALSE;
        Log("gpu: free list buffer %llx not writable\n", e->StateCpu);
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
        Log("gpu: free list %u: list buffer %s for grows\n", F.Id, g_Fl[k].Sys ? "mapped" : "NOT mapped");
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
    if (k == ARRAY_SIZE(g_Hwrt)) { Log("gpu: HWRT table full (%u)\n", (ULONG)ARRAY_SIZE(g_Hwrt)); return STATUS_NO_MEMORY; }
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
        Log("gpu: PM state buffer %llx not writable\n", e->PMStatesCpu);
    }
    KccbUnlock();
    if (!ok) return STATUS_INVALID_PARAMETER;
    e->FwAddr[0] = addr[0];
    e->FwAddr[1] = addr[1];
    RtlCopyMemory(g_Hwrt[k].FwAddr, addr, sizeof(addr));
    RtlCopyMemory(g_Hwrt[k].Off3, off3, sizeof(off3));
    g_Hwrt[k].Local = e->LocalFwAddr; g_Hwrt[k].Global = e->GlobalFwAddr;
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
        Log("gpu: HWRT data %08x still held by the firmware, memory kept\n", g_Hwrt[k].FwAddr[0]);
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
        Log("gpu: free list %u still held by the firmware, its pages kept\n", g_Fl[k].F.Id);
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
            if (t == 20) { held = TRUE; Log("gpu: HWRT data %08x still held after 200 ms: its free lists kept\n", g_Hwrt[k].FwAddr[0]); }
            else if (t) Log("gpu: HWRT data %08x cleaned up after %u retries\n", g_Hwrt[k].FwAddr[0], t);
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
          Log("gpu: last context of a process gone: %u HWRT data, %u free lists cleaned up\n", nh, nf); }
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
    if (nh || nf) Log("gpu: process gone with %u HWRT data and %u free lists: kept, no firmware cleanup\n", nh, nf);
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
              Log("gpu: read screen %ux%u (frame %u) -> %x\n", w, hh, f, s); }
        return STATUS_SUCCESS;
    }
    if (h->Op == MW_ESC_VA_INFO) {
        MW_ESC_VAINFO *e = (MW_ESC_VAINFO *)Data;
        if (Size < sizeof(*e)) { h->Status = STATUS_BUFFER_TOO_SMALL; return STATUS_SUCCESS; }
        e->Pa = (ULONG64)MmGetPhysicalAddress((PVOID)(ULONG_PTR)e->Va).QuadPart;
        h->Status = STATUS_SUCCESS;
        return STATUS_SUCCESS;
    }
    if (h->Op == MW_ESC_TEST) {
        MW_ESC_TESTSW *e = (MW_ESC_TESTSW *)Data;
        if (Size < sizeof(*e)) { h->Status = STATUS_BUFFER_TOO_SMALL; return STATUS_SUCCESS; }
        if (e->Set) {
            LONG was = InterlockedExchange(&g_MwFlags, (LONG)(e->Flags & ~0x20u));
            mGpuFwHold = (e->Flags & 0x1000) ? 64 : 2048;
            mGpuFwSettle = (e->Flags >> 13) & 3;
            mGpuFwNoWait = (e->Flags & 0x40000) != 0;
            mGpuFwNoResume = (e->Flags & 0x20000) != 0;
            if (((ULONG)was ^ e->Flags) & MW_TEST_TRACE) {
                KccbLock();
                if (g_FwRunning) {
                    RGXFWIF_KCCB_CMD c;
                    RtlZeroMemory(&c, sizeof(c));
                    c.eCmdType = RGXFWIF_KCCB_CMD_LOGTYPE_UPDATE;
                    g_Fw.TraceBuf->ui32LogType = GPU_FW_TRACE_START;
                    GPU_BARRIER();
                    if (GpuFwSendCmd(&g_Fw, &c) == ~0u) Log("gpu: trace setting: kernel CCB full\n");
                }
                KccbUnlock();
            }
        }
        if (e->Set && (e->Flags & 0x20) && g_FwRunning) GpuFwDumpTrace(&g_Fw, 2400);
        e->Flags = (ULONG)g_MwFlags;
        e->Starts = (ULONG)g_FwGen;
        h->Status = STATUS_SUCCESS;
        return STATUS_SUCCESS;
    }
    if (h->Op == MW_ESC_FAULTS) {
        if (Size < sizeof(MW_ESC_FAULTCOUNT)) { h->Status = STATUS_BUFFER_TOO_SMALL; return STATUS_SUCCESS; }
        h->Status = EscFaults((MW_ESC_FAULTCOUNT *)Data);
        return STATUS_SUCCESS;
    }
    if (h->Op == MW_ESC_CLOCK) {
        if (Size < sizeof(MW_ESC_CLOCKCTL)) { h->Status = STATUS_BUFFER_TOO_SMALL; return STATUS_SUCCESS; }
        h->Status = ClkEscape((MW_ESC_CLOCKCTL *)Data);
        return STATUS_SUCCESS;
    }
    if (h->Op == MW_ESC_VIDEO_OP) {
        if (Size < sizeof(MW_ESC_VIDEO)) { h->Status = STATUS_BUFFER_TOO_SMALL; return STATUS_SUCCESS; }
        h->Status = MwVideoEscape((MW_ESC_VIDEO *)Data);
        return STATUS_SUCCESS;
    }
    if (h->Op == MW_ESC_FLIP_WAIT) {
        if (Size < sizeof(MW_ESC_FLIPWAIT)) { h->Status = STATUS_BUFFER_TOO_SMALL; return STATUS_SUCCESS; }
        h->Status = MwDisplayFlipWait(((MW_ESC_FLIPWAIT *)Data)->Va, ((MW_ESC_FLIPWAIT *)Data)->Value);
        return STATUS_SUCCESS;
    }
    if (h->Op == MW_ESC_DRAM) {
        if (Size < sizeof(MW_ESC_DRAMCTL)) { h->Status = STATUS_BUFFER_TOO_SMALL; return STATUS_SUCCESS; }
        h->Status = DramEscape((MW_ESC_DRAMCTL *)Data);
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
          Log("gpu: escape %u -> %x\n", h->Op, s);
      else if (InterlockedIncrement(&n) <= 40) Log("gpu: escape %u -> %x\n", h->Op, s); }
    return STATUS_SUCCESS;
}

static VOID DumpJobCtx(const char *What, GPU_JOBCTX *J)
{
    RGXFWIF_FWCOMMONCONTEXT *f = J->Ctx;
    if (!J->Ctx || !J->CcbCtl) { Log("gpu:     %s: not made\n", What); return; }
    Log("gpu:     %s %08x: CCB write %x read %x dep %x mask %x, sync %u (job %u); DM %u, CCB %08x ctl %08x, "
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
    SlcBeforeKick();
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
    { LONG l = InterlockedIncrement(&nLog); if (l > 100 && l % 100 && Try < 3) return; }
    KeStallExecutionProcessor(1000);
    Log("gpu: rewake %u of transfer fence %u, context %08x: notify %u kick %u; CCB read %x -> %x (write %x), "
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
        if (!GpuRenderCtxFree(&c->R, &g_Fw)) Log("gpu: render context still held by the firmware, memory kept\n");
        CleanUnlock();
    }
    ExFreePoolWithTag(c, TAG);
}

BOOLEAN MwHwKickRender(PVOID *pCtx, PVOID MemCtx, const VOID *Static, ULONG StaticSize, VOID *Job, ULONG JobSize,
                       PVOID After, volatile ULONG **pSync, ULONG *pJob)
{
    MW_MEMCTX *m = (MW_MEMCTX *)MemCtx;
    MW_RENDERCTX *c = (MW_RENDERCTX *)*pCtx;
    MW_RENDER_JOB *j = (MW_RENDER_JOB *)Job;
    PUCHAR cmds = (PUCHAR)(j + 1);
    BOOLEAN ok;

    if (!g_FwRunning) return FALSE;
    ClkKick();
    MemCtxRenew(m);
    if (!m || !m->FwCtx || m->Gen != (ULONG)g_FwGen) { Log("gpu: render kick without a GPU address space\n"); return FALSE; }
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
            if (InterlockedIncrement(&n) <= 8) Log("gpu: render kick with unknown HWRT data %08x, dropped\n", j->HwrtFwAddr);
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
            Log("gpu: render context setup failed\n");
            c->Made = FALSE;
            KccbUnlock();
            return FALSE;
        }
        RtlZeroMemory(c->Used, sizeof(c->Used));
        c->Made = TRUE; c->Mem = m; c->Gen = (ULONG)g_FwGen;
        Log("gpu: render context: TA %08x, 3D %08x, memory context %08x\n", c->R.Ta.CtxAddr, c->R.D3.CtxAddr, m->FwCtxAddr);
    }
    MmuBeforeKick();
    SlcBeforeKick();
    {
        MW_CMPCTX *x = (MW_CMPCTX *)After;
        BOOLEAN used = FALSE;
        ULONG k;
        for (k = 0; k < ARRAY_SIZE(c->Used); k++)
            if (c->Used[k].Hwrt == j->HwrtFwAddr && (LONG)(*c->R.D3.Sync - c->Used[k].Value) < 0) used = TRUE;
        if (!GpuJobFence(&c->R.Ta, x && x->Fw && x->Gen == (ULONG)g_FwGen ? &x->Job : NULL, used ? &c->R.D3 : NULL)) {
            KccbUnlock();
            return FALSE;
        }
        c->Used[c->NUsed % ARRAY_SIZE(c->Used)].Hwrt = j->HwrtFwAddr;
        c->Used[c->NUsed++ % ARRAY_SIZE(c->Used)].Value = c->R.D3.SyncValue + 1;
    }
    ok = GpuRenderKick(&c->R, &g_Fw, j->HwrtFwAddr, cmds, j->TaSize, cmds + j->TaSize, j->D3Size,
                       j->PrSize ? cmds + j->TaSize + j->D3Size : NULL, j->PrSize, 0);
    *pSync = c->R.D3.Sync;
    if (pJob) *pJob = c->R.D3.SyncValue;
    if (ok) { SentNote(&c->R.D3); SentNote(&c->R.Ta); }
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

VOID MwHwCheckAlive(VOID)
{
    if (!g_FwRunning) return;
    KccbLock();
    if (g_FwRunning) GpuFwStopped(&g_Fw);
    KccbUnlock();
}

VOID MwHwDumpTrace(VOID)
{
    if (!g_FwRunning) return;
    MwHwCheckAlive();
    GpuFwDumpTrace(&g_Fw, 60);
}
