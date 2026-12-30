// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
NTSTATUS MwHwStart(VOID);
VOID     MwHwStop(VOID);
BOOLEAN  MwHwRestart(VOID);
BOOLEAN  MwHwInterrupt(BOOLEAN *QueueDpc);
VOID     MwHwDpc(VOID);
BOOLEAN  MwHwFirmwareRunning(VOID);
ULONG64  MwHwMmuEntry(ULONG Level, BOOLEAN Valid, BOOLEAN ReadOnly, BOOLEAN CacheCoherent, ULONG64 Pa);
ULONG64  MwHwMmuEntryPa(ULONG Level, ULONG64 Entry);
BOOLEAN  MwHwMmuFlush(PVOID *MemCtx, ULONG64 PcPa);
ULONG64  MwHwMemCtxPc(PVOID MemCtx);
BOOLEAN MwHwMmuFlushLater(PVOID Handle, ULONG64 PcPa);
VOID     MwHwMemCtxFree(PVOID MemCtx);
BOOLEAN  MwHwKickNull(ULONG TimeoutMs, ULONG *pJob);
BOOLEAN  MwHwKickNullAsync(volatile ULONG **pSync, ULONG *pJob);
VOID     MwHwSlcFlush(VOID);
VOID     MwHwDumpTrace(VOID);
VOID     MwHwProcessRequests(VOID);
ULONG64  MwHwClockHz(VOID);
extern volatile LONG64 g_MwStats[16];
extern ULONG           g_MwClkMaxMhz;
extern volatile LONG   g_MwFlags;
extern volatile LONG g_MwAt; extern volatile ULONG64 g_MwAtTime; extern PVOID volatile g_MwWorker;
#define MW_WORKER_PRIORITY (LOW_REALTIME_PRIORITY + 1)
#define MW_AT() (g_MwAtTime = KeQueryInterruptTime(), g_MwAt = __LINE__)
VOID     MwHwLogWorker(VOID);
VOID     MwHwCleanRange(VOID *Va, SIZE_T Len);
ULONG    MwHwMemType(VOID *Va);
VOID     MwHwNoteProcess(PVOID MemCtx);
VOID     MwMmuFault(ULONG64 Pc, ULONG64 Va);
#define MwStatAdd(i, v) InterlockedAdd64(&g_MwStats[i], (LONG64)(v))
ULONG    MwHwGpuTempDeci(VOID);
BOOLEAN  MwHwKickUser(PVOID *Ctx, ULONG Type, PVOID MemCtx, const VOID *Static, ULONG StaticSize, const VOID *Cmd,
                      ULONG CmdSize, PVOID After, volatile ULONG **pSync, ULONG *pJob);
VOID     MwHwComputeCtxFree(PVOID Ctx);
VOID     MwHwDumpCtx(PVOID Ctx, ULONG Type);
NTSTATUS MwDisplayFlipWait(ULONG64 Va, ULONG64 Value);
NTSTATUS MwDisplayReadScreen(ULONG64 Va, ULONG64 Size, ULONG Pitch, ULONG *Width, ULONG *Height, ULONG *Frames,
                             ULONG *Rotation);
VOID     MwHwCheckAlive(VOID);
VOID     MwHwRewake(PVOID Ctx, ULONG Type, ULONG Fence, ULONG Try);
BOOLEAN  MwHwKickRender(PVOID *Ctx, PVOID MemCtx, const VOID *Static, ULONG StaticSize, VOID *Job, ULONG JobSize,
                        PVOID After , volatile ULONG **pSync, ULONG *pJob);
VOID     MwHwRenderCtxFree(PVOID Ctx);
NTSTATUS MwHwEscape(VOID *Data, ULONG Size, PVOID Process);
VOID     MwHwProcessCleanup(PVOID Process);
BOOLEAN  MwHwProcessGone(PVOID Process);
#ifdef __cplusplus
}
#endif
