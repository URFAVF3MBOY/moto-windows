#include "CosKmd.h"

#include "CosKmdLogging.h"
#include "CosKmdAdapter.tmh"

#include "CosKmdAdapter.h"
#include "CosKmdSoftAdapter.h"
#include "CosKmdAllocation.h"
#include "CosKmdContext.h"
#include "CosKmdResource.h"
#include "CosKmdProcess.h"
#include "CosKmdDevice.h"
#include "MwGpuHw.h"
#include "MwUapi.h"
#include "MwVideo.h"
#include "MwPresent.h"
#include "MwLog.h"
#include "CosKmdGlobal.h"
#include "CosKmdUtil.h"
#include "CosGpuCommand.h"
#include "CosKmdAcpi.h"
#include "CosKmdUtil.h"

#include "bugcodes.h"

BOOLEAN g_bTriggerPreemption = FALSE;

#define COS_DMA_BUF_STALL_DURATION  -60*1000*1000*10L

BOOLEAN g_bTriggerEngineReset = false;

BOOLEAN g_bTriggerTDR = false;

void * CosKmAdapter::operator new(size_t size)
{
    return ExAllocatePoolWithTag(NonPagedPoolNx, size, 'COSD');
}

void CosKmAdapter::operator delete(void * ptr)
{
    ExFreePool(ptr);
}

CosKmAdapter::CosKmAdapter(IN_CONST_PDEVICE_OBJECT PhysicalDeviceObject, OUT_PPVOID MiniportDeviceContext)
{
    m_magic = kMagic;
    m_pPhysicalDevice = PhysicalDeviceObject;

    m_bReadyToHandleInterrupt = FALSE;

    m_PowerManagementStarted = FALSE;
    m_AdapterPowerDState = PowerDeviceD0;
    m_NumPowerComponents = 0;
    RtlZeroMemory(&m_EnginePowerFState[0], sizeof(m_EnginePowerFState));

    RtlZeroMemory(&m_deviceId, sizeof(m_deviceId));
    m_deviceIdLength = 0;

    m_flags.m_value = 0;

    m_aperturePageTable = NULL;
    m_aperturePageCount = 0;
    MwInitAperture();
    m_vramVa = NULL; m_vramPa = 0; m_vramBytes = 0;
    MwInitVram();

    *MiniportDeviceContext = this;
}

CosKmAdapter::~CosKmAdapter()
{
    if (m_aperturePageTable) ExFreePoolWithTag(m_aperturePageTable, 'COSD');
    m_aperturePageTable = NULL;
    if (m_vramVa) MmFreeContiguousMemory(m_vramVa);
    m_vramVa = NULL;
}

void CosKmAdapter::MwInitVram()
{
    if (!g_MwVram) return;
    PHYSICAL_ADDRESS lo, hi, none;
    lo.QuadPart = 0; hi.QuadPart = 0xFFFFFFFFFLL; none.QuadPart = 0;
    SIZE_T bytes = (SIZE_T)g_MwVram << 20;
    m_vramVa = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(bytes, lo, hi, none, MmWriteCombined);
    if (!m_vramVa) { MwLog("gpu: no %u MB in one piece\n", g_MwVram); return; }
    m_vramPa = (ULONG64)MmGetPhysicalAddress(m_vramVa).QuadPart;
    RtlZeroMemory(m_vramVa, bytes);
    MwHwCleanRange(m_vramVa, bytes);
    m_vramBytes = bytes;
    MwLog("gpu: %u MB of its own at %llx, memory type %x\n", g_MwVram, m_vramPa, MwHwMemType(m_vramVa));
}

struct MW_PAGE_OP {
    ULONG   Magic, Op, Pattern, MdlPage;
    ULONG64 Size;
    struct { UINT Segment; ULONG64 Address; PMDL Mdl; } End[2];
};
#define MW_PAGE_OP_MAGIC 'pgMw'

PUCHAR CosKmAdapter::MwPageOpMap(const MW_PAGE_OP *op, bool dst, SIZE_T done, SIZE_T want, HANDLE context, PMDL *pm, SIZE_T *got)
{
    const auto &e = op->End[dst];
    *pm = NULL; *got = 0;
    if (want > (1u << 20)) want = 1u << 20;
    PFN_NUMBER fixed[(1u << 20) / PAGE_SIZE];
    PPFN_NUMBER pfn = fixed;
    ULONG pages = (ULONG)((want + PAGE_SIZE - 1) >> PAGE_SHIFT);
    if ((e.Address + done) & (PAGE_SIZE - 1)) return NULL;
    if (e.Segment == ~0u) {
        if (!context || !MwVaPages(((CosKmContext *)context)->MwRoot(), e.Address + done, pages, pfn)) return NULL;
    } else if (e.Segment == 0) {
        if (!e.Mdl || op->MdlPage + ((done + want + PAGE_SIZE - 1) >> PAGE_SHIFT) > (MmGetMdlByteCount(e.Mdl) + PAGE_SIZE - 1) >> PAGE_SHIFT) return NULL;
        for (ULONG i = 0; i < pages; i++) pfn[i] = MmGetMdlPfnArray(e.Mdl)[op->MdlPage + (done >> PAGE_SHIFT) + i];
    } else {
        for (ULONG i = 0; i < pages; i++) {
            bool ok;
            ULONG64 pa = MwSegmentToPa(e.Segment, ((e.Address + done) >> PAGE_SHIFT) + i, &ok);
            if (!ok) return NULL;
            pfn[i] = (PFN_NUMBER)(pa >> PAGE_SHIFT);
        }
    }
    PMDL mdl = IoAllocateMdl(NULL, pages << PAGE_SHIFT, FALSE, FALSE, NULL);
    if (!mdl) return NULL;
    RtlCopyMemory(MmGetMdlPfnArray(mdl), pfn, pages * sizeof(PFN_NUMBER));
    mdl->MdlFlags |= MDL_PAGES_LOCKED;
    PUCHAR va = (PUCHAR)MmMapLockedPagesSpecifyCache(mdl, KernelMode, MmCached, NULL, FALSE,
                                                      (MM_PAGE_PRIORITY)(HighPagePriority | MdlMappingNoExecute));
    if (!va) { IoFreeMdl(mdl); return NULL; }
    *pm = mdl; *got = want;
    return va;
}

void CosKmAdapter::MwRunPageOps(COSDMABUFINFO *pInfo, UINT Bytes)
{
    static volatile LONG s_n;
    MW_PAGE_OP *op = (MW_PAGE_OP *)pInfo->m_pDmaBuffer;
    if (!op) return;
    for (UINT at = 0; at + sizeof(*op) <= Bytes && op->Magic == MW_PAGE_OP_MAGIC; at += sizeof(*op), op++) {
        const bool fill = op->Op == DXGK_OPERATION_FILL;
        SIZE_T done = 0;
        LONG n = InterlockedIncrement(&s_n);
        while (done < op->Size) {
            PMDL dm, sm = NULL;
            SIZE_T dn, sn = 0;
            PUCHAR s = NULL, d = MwPageOpMap(op, true, done, (SIZE_T)op->Size - done, pInfo->m_mwContext, &dm, &dn);
            if (d && !fill) {
                s = MwPageOpMap(op, false, done, dn, pInfo->m_mwContext, &sm, &sn);
                if (s && sn < dn) dn = sn;
            }
            if (d && (fill || s)) {
                if (fill) for (SIZE_T i = 0; i < dn / 4; i++) ((ULONG *)d)[i] = op->Pattern;
                else {
                    KeFlushIoBuffers(sm, TRUE, TRUE);
                    RtlCopyMemory(d, s, dn);
                }
                MwHwCleanRange(d, dn);
            }
            if (s) MmUnmapLockedPages(s, sm);
            if (sm) IoFreeMdl(sm);
            if (d) { MmUnmapLockedPages(d, dm); IoFreeMdl(dm); }
            if (!d || (!fill && !s)) {
                m_ErrorHit.m_PagingFailure = 1;
                MwLog("gpu: a move in graphics memory FAILED at %llx of %llx\n", (ULONG64)done, op->Size);
                break;
            }
            done += dn;
        }
        if (n <= 30)
            MwLog("gpu: %s of %llx bytes: seg %x %llx -> seg %x %llx\n", fill ? "fill" : "move", op->Size, op->End[0].Segment,
                  op->End[0].Address, op->End[1].Segment, op->End[1].Address);
        op->Magic = 0;
    }
}

void CosKmAdapter::MwInitAperture()
{
    ULONGLONG ram = 0;
    PPHYSICAL_MEMORY_RANGE r = MmGetPhysicalMemoryRanges();
    if (r) {
        for (PPHYSICAL_MEMORY_RANGE p = r; p->BaseAddress.QuadPart != 0 || p->NumberOfBytes.QuadPart != 0; p++) {
            ram += (ULONGLONG)p->NumberOfBytes.QuadPart;
        }
        ExFreePool(r);
    }
    ULONGLONG pages = (ram / 2) >> PAGE_SHIFT;
    pages &= ~(ULONGLONG)((64u << 20 >> PAGE_SHIFT) - 1);
    if (pages > kApertureMaxPages) pages = kApertureMaxPages;
    if (pages < kApertureMinPages) pages = kApertureMinPages;
    for (; pages >= kApertureMinPages; pages /= 2) {
        m_aperturePageTable = (ULONG *)ExAllocatePool2(POOL_FLAG_NON_PAGED, pages * sizeof(ULONG), 'COSD');
        if (m_aperturePageTable) break;
    }
    m_aperturePageCount = m_aperturePageTable ? (ULONG)pages : 0;
    MwLog("gpu: RAM %llu MB, aperture segment (shared GPU memory) %u MB\n", ram >> 20, m_aperturePageCount >> 8);
}

NTSTATUS
CosKmAdapter::AddAdapter(
    IN_CONST_PDEVICE_OBJECT     PhysicalDeviceObject,
    OUT_PPVOID                  MiniportDeviceContext)
{
    NTSTATUS status;
    WCHAR deviceID[512];
    ULONG dataLen;

    status = IoGetDeviceProperty(PhysicalDeviceObject, DevicePropertyHardwareID, sizeof(deviceID), deviceID, &dataLen);
    if (!NT_SUCCESS(status))
    {
        COS_LOG_ERROR(
            "Failed to get DevicePropertyHardwareID from PDO. (status=%!STATUS!)",
            status);
        return status;
    }

    CosKmAdapter  *pCosKmAdapter = new CosKmdSoftAdapter(PhysicalDeviceObject, MiniportDeviceContext);
    if (!pCosKmAdapter) {
        COS_LOG_LOW_MEMORY("Failed to allocate CosKmdSoftAdapter.");
        return STATUS_NO_MEMORY;
    }

    return STATUS_SUCCESS;
}

void CosKmAdapter::WorkerThread(void * inThis)
{
    CosKmAdapter  *pCosKmAdapter = CosKmAdapter::Cast(inThis);

    pCosKmAdapter->DoWork();
}

void CosKmAdapter::DoWork(void)
{
    bool done = false;
    KEVENT dmaBufStallEvent;

    KeInitializeEvent(&dmaBufStallEvent, SynchronizationEvent, FALSE);
    g_MwWorker = KeGetCurrentThread();
    KPRIORITY priority = 0;

    while (!done)
    {
        KPRIORITY want = (g_MwFlags & 8) ? 8 : MW_WORKER_PRIORITY;
        if (want != priority)
        {
            KeSetPriorityThread(KeGetCurrentThread(), want);
            priority = want;
        }

        PVOID       waitEvents[4];
        NTSTATUS    status;
        LARGE_INTEGER pollTimeout;
        
        waitEvents[0] = &m_workerThreadEvent;
        waitEvents[1] = &m_preemptionEvent;
        waitEvents[2] = &m_resetRequestEvent;
        waitEvents[3] = &m_mwDoneEvent;
        pollTimeout.QuadPart = -10 * 1000 * 5;

        MW_AT();
        status = KeWaitForMultipleObjects(
                    ARRAYSIZE(waitEvents),
                    waitEvents,
                    WaitAny,
                    Executive,
                    KernelMode,
                    FALSE,
                    IsListEmpty(&m_mwPending) ? NULL : &pollTimeout,
                    m_mwWaitBlocks);
        MW_AT();

        if (STATUS_WAIT_3 == status || STATUS_TIMEOUT == status)
        {
            MwRetire(false);
            continue;
        }

        if (STATUS_WAIT_1 == status)
        {

            MwTakePreemptions();
            MwRetire(false);

            continue;
        }
        if (STATUS_WAIT_2 == status)
        {
            MwDumpPending("reset");
            for (LIST_ENTRY *e = m_mwPending.Flink, *next; e != &m_mwPending; e = next)
            {
                next = e->Flink;
                COSDMABUFSUBMISSION *s = CONTAINING_RECORD(e, COSDMABUFSUBMISSION, m_QueueEntry);
                if (m_mwResetNode == MW_ALL_NODES || s->m_mwNode == m_mwResetNode)
                {
                    RemoveEntryList(e);
                    ExInterlockedInsertTailList(&m_dmaBufSubmissionFree, e, &m_dmaBufQueueLock);
                }
            }
            EmptyDmaBufferQueue(m_mwResetNode);
            for (UINT n = 0; n < MW_NUM_NODES; n++)
            {
                if (m_mwResetNode == MW_ALL_NODES || n == m_mwResetNode)
                {
                    InterlockedExchange(&m_mwPreemptRequested[n], 0);
                    m_mwPreemptWaiting[n] = false;
                }
            }
            if (m_mwResetNode == MW_ALL_NODES) MwHwRestart();

            KeSetEvent(&m_resetCompletionEvent, 0, FALSE);

            continue;
        }

        NT_ASSERT(status == STATUS_WAIT_0);

        if (m_workerExit)
        {
            done = true;
            continue;
        }

        for (;;)
        {
            COSDMABUFSUBMISSION *   pDmaBufSubmission = DequeueDmaBuffer(&m_dmaBufQueueLock);
            if (pDmaBufSubmission == NULL)
            {
                break;
            }

            COSDMABUFINFO * pDmaBufInfo = pDmaBufSubmission->m_pDmaBufInfo;

            if (0 != pDmaBufInfo->m_DmaBufStallDuration)
            {
                LARGE_INTEGER   timeout, waitStart, waitEnd;
                ULONG64         waitTicks;

                waitEvents[0] = &dmaBufStallEvent;
                waitEvents[1] = &m_preemptionEvent;

                timeout.QuadPart = pDmaBufInfo->m_DmaBufStallDuration;

                KeQueryTickCount(&waitStart);

                status =  KeWaitForMultipleObjects(
                            2,
                            waitEvents,
                            WaitAny,
                            Executive,
                            KernelMode,
                            FALSE,
                            &timeout,
                            NULL);

                KeQueryTickCount(&waitEnd);

                if (STATUS_WAIT_1 == status)
                {

                    pDmaBufInfo->m_DmaBufState.m_bPreempted = 1;

                    waitTicks = waitEnd.QuadPart - waitStart.QuadPart;
                    if (0 == waitTicks)
                    {
                        waitTicks = 1;
                    }

                    pDmaBufInfo->m_DmaBufStallDuration += waitTicks*KeQueryTimeIncrement();
                    if (pDmaBufInfo->m_DmaBufStallDuration > 0)
                    {
                        pDmaBufInfo->m_DmaBufStallDuration = 0;
                    }

                    ExInterlockedInsertTailList(&m_dmaBufSubmissionFree, &pDmaBufSubmission->m_QueueEntry, &m_dmaBufQueueLock);

                    MwTakePreemptions();
                    MwRetire(false);

                    break;
                }
                else if (STATUS_TIMEOUT == status)
                {
                    pDmaBufInfo->m_DmaBufStallDuration = 0;
                }
                else
                {
                    NT_ASSERT(false);
                }
            }

            MW_AT();
            pDmaBufSubmission->m_mwSync = NULL;
            pDmaBufSubmission->m_mwKickTime = KeQueryInterruptTime();
            pDmaBufSubmission->m_mwKickQpc = KeQueryPerformanceCounter(NULL).QuadPart;
            pDmaBufSubmission->m_mwRewakes = 0;
            pDmaBufSubmission->m_mwXfer = FALSE;
            pDmaBufSubmission->m_mwWhat = pDmaBufInfo->m_DmaBufState.m_bPaging ? "paging" : "CPU";
            if (!pDmaBufInfo->m_DmaBufState.m_bPaging && !pDmaBufInfo->m_DmaBufState.m_bGpuVaCommandBuffer &&
                ((MW_SUBMIT *)pDmaBufInfo)->Magic == MW_PRESENT_MAGIC)
            {
                pDmaBufSubmission->m_mwWhat = "present";
                MwRetire(true);
                MwPresentRun((const MW_PRESENT_OP *)((MW_SUBMIT *)pDmaBufInfo)->Cmd);
                ((MW_SUBMIT *)pDmaBufInfo)->Magic = 0;
            }
            else if (pDmaBufInfo->m_DmaBufState.m_bPaging)
            {
                MwRetire(true);
                MW_AT();

                MwRunPageOps(pDmaBufInfo, pDmaBufSubmission->m_EndOffset - pDmaBufSubmission->m_StartOffset);

            }
#if COS_GPUVA_SUPPORT
            else if (pDmaBufInfo->m_DmaBufState.m_bGpuVaCommandBuffer)
            {
                MW_AT();
                ProcessGpuVaRenderBuffer(pDmaBufSubmission);
                MW_AT();
            }
#else
            else if (pDmaBufInfo->m_DmaBufState.m_bSwCommandBuffer)
            {

                ProcessRenderBuffer(pDmaBufSubmission);
            }
            else
            {
                ProcessHWRenderBuffer(pDmaBufSubmission);
            }
#endif

            for (LIST_ENTRY *e = m_mwPending.Flink; e != &m_mwPending; e = e->Flink)
            {
                COSDMABUFSUBMISSION *s = CONTAINING_RECORD(e, COSDMABUFSUBMISSION, m_QueueEntry);
                if (s->m_mwSync && s->m_mwNode == pDmaBufSubmission->m_mwNode && (LONG)(*s->m_mwSync - s->m_mwValue) < 0)
                {
                    MwStatAdd(MW_STAT_JOBS_BEHIND, 1);
                    break;
                }
            }
            InsertTailList(&m_mwPending, &pDmaBufSubmission->m_QueueEntry);
            if (g_MwFlags & MW_RETIRE_EACH)
            {
                MwRetire(false);
            }
        }
        if (!(g_MwFlags & MW_RETIRE_EACH))
        {
            MwRetire(false);
        }
    }
}

void CosKmAdapter::MwRetire(bool drain)
{
    ULONG64 start = KeQueryInterruptTime();
    MwHwProcessRequests();
    for (;;)
    {
        MwHwProcessRequests();
        bool blocked[MW_NUM_NODES] = { false };
        bool flush = false;
        for (LIST_ENTRY *e = m_mwPending.Flink; e != &m_mwPending; e = e->Flink)
        {
            COSDMABUFSUBMISSION *s = CONTAINING_RECORD(e, COSDMABUFSUBMISSION, m_QueueEntry);
            s->m_mwDone = false;
            UINT n = s->m_mwNode < MW_NUM_NODES ? s->m_mwNode : MW_NODE_3D;
            if (blocked[n])
            {
                continue;
            }
            if (s->m_mwSync && (LONG)(*s->m_mwSync - s->m_mwValue) < 0)
            {
                blocked[n] = true;
                continue;
            }
            s->m_mwDone = true;
            if (s->m_mwSync)
            {
                flush = true;
            }
        }
        if (flush)
        {
            MW_AT();
            LONG64 q = KeQueryPerformanceCounter(NULL).QuadPart;
            MwHwSlcFlush();
            MwStatAdd(MW_STAT_SLC_TIME, KeQueryPerformanceCounter(NULL).QuadPart - q);
        }
        MW_AT();
        for (LIST_ENTRY *e = m_mwPending.Flink, *next; e != &m_mwPending; e = next)
        {
            next = e->Flink;
            COSDMABUFSUBMISSION *s = CONTAINING_RECORD(e, COSDMABUFSUBMISSION, m_QueueEntry);
            if (!s->m_mwDone)
            {
                continue;
            }
            RemoveEntryList(e);
            if (s->m_mwSync)
            {
                UINT sn = s->m_mwXfer ? 1 : 0;
                MwStatAdd(MW_STAT_JOBS + sn, 1);
                MwStatAdd(MW_STAT_JOB_TIME + sn, KeQueryPerformanceCounter(NULL).QuadPart - s->m_mwKickQpc);
            }
            NotifyDmaBufCompletion(s);
            ExInterlockedInsertTailList(&m_dmaBufSubmissionFree, &s->m_QueueEntry, &m_dmaBufQueueLock);
        }
        if (!drain || IsListEmpty(&m_mwPending))
        {
            break;
        }
        if (KeQueryInterruptTime() - start > 20000000ull)
        {
            static LONG nGiveUp;
            if (InterlockedIncrement(&nGiveUp) <= 10)
            {
                MwDumpPending("drain gave up after 2 s (the next paging buffer or present runs with these pending)");
            }
            break;
        }
        MW_AT();
        MwRewakePending();
        LARGE_INTEGER t;
        t.QuadPart = -10 * 1000 * 2;
        KeWaitForSingleObject(&m_mwDoneEvent, Executive, KernelMode, FALSE, &t);
    }
    for (UINT pn = 0; pn < MW_NUM_NODES; pn++)
    {
        if (!m_mwPreemptWaiting[pn])
        {
            continue;
        }
        bool busy = false;
        for (LIST_ENTRY *e = m_mwPending.Flink; e != &m_mwPending && !busy; e = e->Flink)
        {
            busy = CONTAINING_RECORD(e, COSDMABUFSUBMISSION, m_QueueEntry)->m_mwNode == pn;
        }
        if (!busy)
        {
            m_mwPreemptWaiting[pn] = false;
            NotifyPreemptionCompletion(pn);
        }
    }
    if (!IsListEmpty(&m_mwPending))
    {
        COSDMABUFSUBMISSION *s = CONTAINING_RECORD(m_mwPending.Flink, COSDMABUFSUBMISSION, m_QueueEntry);
        static LONG earlyDumps;
        static COSDMABUFSUBMISSION *earlyFor;
        if (s->m_mwKickTime != ~0ull && earlyFor != s && KeQueryInterruptTime() - s->m_mwKickTime > 2500000ull &&
            earlyDumps < 6)
        {
            earlyFor = s;
            earlyDumps++;
            MwDumpPending("oldest job not done after 250 ms");
            MwHwDumpTrace();
        }
        MwRewakePending();
        if (s->m_mwKickTime != ~0ull && KeQueryInterruptTime() - s->m_mwKickTime > 20000000ull)
        {
            MwDumpPending("oldest job not done after 2 s");
            MwHwDumpTrace();
            s->m_mwKickTime = ~0ull;
        }
    }
}

void CosKmAdapter::MwRewakePending()
{
    static const ULONG afterMs[] = { 10, 30, 80, 200, 400, 800, 1400 };
    ULONG64 now = KeQueryInterruptTime();
    static ULONG64 asked;
    if (!IsListEmpty(&m_mwPending) && now - asked > 100000ull)
    {
        COSDMABUFSUBMISSION *first = CONTAINING_RECORD(m_mwPending.Flink, COSDMABUFSUBMISSION, m_QueueEntry);
        if (first->m_mwKickTime != ~0ull && now - first->m_mwKickTime > 100000ull)
        {
            asked = now;
            MwHwCheckAlive();
        }
    }
    for (LIST_ENTRY *e = m_mwPending.Flink; e != &m_mwPending; e = e->Flink)
    {
        COSDMABUFSUBMISSION *s = CONTAINING_RECORD(e, COSDMABUFSUBMISSION, m_QueueEntry);
        CosKmContext *ctx = s->m_pDmaBufInfo ? (CosKmContext *)s->m_pDmaBufInfo->m_mwContext : NULL;
        if (s->m_mwKickTime != ~0ull && s->m_mwSync && (LONG)(*s->m_mwSync - s->m_mwValue) < 0 && ctx &&
            s->m_mwXfer && s->m_mwRewakes < ARRAYSIZE(afterMs) &&
            now - s->m_mwKickTime > afterMs[s->m_mwRewakes] * 10000ull)
        {
            s->m_mwRewakes++;
            MwHwRewake(ctx->m_mwType == MW_CTX_TRANSFER ? ctx->m_mwHw : ctx->m_mwHwXfer, MW_CTX_TRANSFER, s->m_SubmissionFenceId, s->m_mwRewakes);
        }
    }
}

void CosKmAdapter::MwDumpPending(const char *why)
{
    ULONG64 now = KeQueryInterruptTime();
    UINT n = 0;
    MwLog("gpu: pending jobs (%s), last submitted fences 3D %u copy %u, completed %u %u:\n", why,
          m_lastSubmittedFenceId[0], m_lastSubmittedFenceId[1], m_lastCompletetdFenceId[0], m_lastCompletetdFenceId[1]);
    for (LIST_ENTRY *e = m_mwPending.Flink; e != &m_mwPending; e = e->Flink, n++)
    {
        COSDMABUFSUBMISSION *s = CONTAINING_RECORD(e, COSDMABUFSUBMISSION, m_QueueEntry);
        if (n >= 24)
        {
            continue;
        }
        CosKmContext *ctx = s->m_pDmaBufInfo ? (CosKmContext *)s->m_pDmaBufInfo->m_mwContext : NULL;
        MwLog("gpu:   fence %u node %u %s, context %p type %u, firmware sync %u wanted %u, kicked %llu ms ago\n",
              s->m_SubmissionFenceId, s->m_mwNode, s->m_mwWhat ? s->m_mwWhat : "?", ctx, ctx ? ctx->m_mwType : 0u,
              s->m_mwSync ? (ULONG)*s->m_mwSync : 0u, s->m_mwValue,
              s->m_mwKickTime == ~0ull ? 0ull : (now - s->m_mwKickTime) / 10000);
        if (n < 2 && ctx && ctx->m_mwHw)
        {
            if (ctx->m_mwHwXfer) MwHwDumpCtx(ctx->m_mwHwXfer, MW_CTX_TRANSFER);
            MwHwDumpCtx(ctx->m_mwHw, ctx->m_mwType);
        }
    }
    MwLog("gpu:   %u pending\n", n);
}

COSDMABUFSUBMISSION *
CosKmAdapter::DequeueDmaBuffer(
    KSPIN_LOCK *pDmaBufQueueLock)
{
    LIST_ENTRY *pDmaEntry;

    if (pDmaBufQueueLock)
    {
        pDmaEntry = ExInterlockedRemoveHeadList(&m_dmaBufQueue, pDmaBufQueueLock);
    }
    else
    {
        if (!IsListEmpty(&m_dmaBufQueue))
        {
            pDmaEntry = RemoveHeadList(&m_dmaBufQueue);
        }
        else
        {
            pDmaEntry = NULL;
        }
    }

    return CONTAINING_RECORD(pDmaEntry, COSDMABUFSUBMISSION, m_QueueEntry);
}

void
CosKmAdapter::EmptyDmaBufferQueue(UINT Node)
{
    KIRQL                   OldIrql;

    KeAcquireSpinLock(&m_dmaBufQueueLock, &OldIrql);

    for (LIST_ENTRY *e = m_dmaBufQueue.Flink, *next; e != &m_dmaBufQueue; e = next)
    {
        next = e->Flink;
        if (Node == MW_ALL_NODES || CONTAINING_RECORD(e, COSDMABUFSUBMISSION, m_QueueEntry)->m_mwNode == Node)
        {
            RemoveEntryList(e);
            InsertTailList(&m_dmaBufSubmissionFree, e);
        }
    }

    KeReleaseSpinLock(&m_dmaBufQueueLock, OldIrql);
}

void
CosKmAdapter::NotifyDmaBufCompletion(
    COSDMABUFSUBMISSION * pDmaBufSubmission)
{
    COSDMABUFINFO * pDmaBufInfo = pDmaBufSubmission->m_pDmaBufInfo;

    if (pDmaBufSubmission->m_bSimulateHang)
    {

        return;
    }

    if (! pDmaBufInfo->m_DmaBufState.m_bPaging)
    {
        pDmaBufInfo->m_DmaBufState.m_bCompleted = 1;
    }

    NTSTATUS    Status;

    RtlZeroMemory(&m_interruptData, sizeof(m_interruptData));

    m_interruptData.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
    m_interruptData.DmaCompleted.SubmissionFenceId = pDmaBufSubmission->m_SubmissionFenceId;
    m_interruptData.DmaCompleted.NodeOrdinal = pDmaBufSubmission->m_mwNode;
    m_interruptData.DmaCompleted.EngineOrdinal = 0;

    BOOLEAN bRet;

    Status = m_DxgkInterface.DxgkCbSynchronizeExecution(
        m_DxgkInterface.DeviceHandle,
        SynchronizeNotifyInterrupt,
        this,
        0,
        &bRet);

    if (!NT_SUCCESS(Status))
    {
        m_ErrorHit.m_NotifyDmaBufCompletion = 1;
    }

    m_lastCompletetdFenceId[pDmaBufSubmission->m_mwNode < MW_NUM_NODES ? pDmaBufSubmission->m_mwNode : 0] =
        pDmaBufSubmission->m_SubmissionFenceId;
}

void
CosKmAdapter::MwTakePreemptions()
{
    for (UINT n = 0; n < MW_NUM_NODES; n++)
    {
        if (InterlockedExchange(&m_mwPreemptRequested[n], 0))
        {
            EmptyDmaBufferQueue(n);
            m_mwPreemptWaiting[n] = true;
        }
    }
}

void
CosKmAdapter::NotifyPreemptionCompletion(UINT node)
{

    EmptyDmaBufferQueue(node);

    NTSTATUS    Status;

    RtlZeroMemory(&m_interruptData, sizeof(m_interruptData));

    m_interruptData.InterruptType = DXGK_INTERRUPT_DMA_PREEMPTED;
    m_interruptData.DmaPreempted.PreemptionFenceId = m_preemptionRequest[node].PreemptionFenceId;
    m_interruptData.DmaPreempted.LastCompletedFenceId =
        m_lastCompletetdFenceId[node];
    m_interruptData.DmaPreempted.NodeOrdinal = node;
    m_interruptData.DmaPreempted.EngineOrdinal = m_preemptionRequest[node].EngineOrdinal;

    BOOLEAN bRet;

    Status = m_DxgkInterface.DxgkCbSynchronizeExecution(
        m_DxgkInterface.DeviceHandle,
        SynchronizeNotifyInterrupt,
        this,
        0,
        &bRet);

    if (!NT_SUCCESS(Status))
    {
        m_ErrorHit.m_NotifyPreemptionCompletion = 1;
    }

    m_lastCompeletedPreemptionFenceId = m_preemptionRequest[node].PreemptionFenceId;
}

BOOLEAN CosKmAdapter::SynchronizeNotifyInterrupt(PVOID inThis)
{
    CosKmAdapter  *pCosKmAdapter = CosKmAdapter::Cast(inThis);

    return pCosKmAdapter->SynchronizeNotifyInterrupt();
}

BOOLEAN CosKmAdapter::SynchronizeNotifyInterrupt(void)
{
    m_DxgkInterface.DxgkCbNotifyInterrupt(m_DxgkInterface.DeviceHandle, &m_interruptData);

    return m_DxgkInterface.DxgkCbQueueDpc(m_DxgkInterface.DeviceHandle);
}

NTSTATUS
CosKmAdapter::Start(
    IN_PDXGK_START_INFO     DxgkStartInfo,
    IN_PDXGKRNL_INTERFACE   DxgkInterface,
    OUT_PULONG              NumberOfVideoPresentSources,
    OUT_PULONG              NumberOfChildren)
{
    m_DxgkStartInfo = *DxgkStartInfo;
    m_DxgkInterface = *DxgkInterface;

    *NumberOfVideoPresentSources = 0;
    *NumberOfChildren = 0;
    MwDisplayStart(this, NumberOfVideoPresentSources, NumberOfChildren);

    m_WDDMVersion = DXGKDDI_WDDMv2_6;

    m_NumNodes = MW_NUM_NODES;

    KeInitializeEvent(&m_workerThreadEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&m_preemptionEvent, SynchronizationEvent, FALSE);

    InitializeListHead(&m_dmaBufSubmissionFree);
    for (UINT i = 0; i < m_maxDmaBufQueueLength; i++)
    {
        InsertHeadList(&m_dmaBufSubmissionFree, &m_dmaBufSubssions[i].m_QueueEntry);
    }

    InitializeListHead(&m_dmaBufQueue);
    KeInitializeSpinLock(&m_dmaBufQueueLock);
    InitializeListHead(&m_mwPending);
    RtlZeroMemory((PVOID)m_mwPreemptRequested, sizeof(m_mwPreemptRequested));
    RtlZeroMemory(m_mwPreemptWaiting, sizeof(m_mwPreemptWaiting));
    KeInitializeEvent(&m_mwDoneEvent, SynchronizationEvent, FALSE);

    KeInitializeEvent(&m_hwDmaBufCompletionEvent, SynchronizationEvent, FALSE);
    KeInitializeDpc(&m_hwDmaBufCompletionDpc, HwDmaBufCompletionDpcRoutine, this);

    RtlZeroMemory(m_lastSubmittedFenceId, sizeof(m_lastSubmittedFenceId));
    m_mwResetNode = MW_ALL_NODES;
    RtlZeroMemory(m_lastCompletetdFenceId, sizeof(m_lastCompletetdFenceId));

    m_lastCompeletedPreemptionFenceId = 0;

    m_bInHangState = false;

    KeInitializeEvent(&m_resetRequestEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&m_resetCompletionEvent, SynchronizationEvent, FALSE);

    m_workerExit = false;

    OBJECT_ATTRIBUTES   ObjectAttributes;
    HANDLE              hWorkerThread;

    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);

    NTSTATUS status = PsCreateSystemThread(
        &hWorkerThread,
        THREAD_ALL_ACCESS,
        &ObjectAttributes,
        NULL,
        NULL,
        (PKSTART_ROUTINE) CosKmAdapter::WorkerThread,
        this);

    if (status != STATUS_SUCCESS)
    {
        COS_LOG_ERROR(
            "PsCreateSystemThread(...) failed for CosKmAdapter::WorkerThread. (status=%!STATUS!)",
            status);
        return status;
    }

    status = ObReferenceObjectByHandle(
        hWorkerThread,
        THREAD_ALL_ACCESS,
        *PsThreadType,
        KernelMode,
        (PVOID *)&m_pWorkerThread,
        NULL);

    ZwClose(hWorkerThread);

    if (!NT_SUCCESS(status))
    {
        COS_LOG_ERROR(
            "ObReferenceObjectByHandle(...) failed for worker thread. (status=%!STATUS!)",
            status);
        return status;
    }

    status = m_DxgkInterface.DxgkCbGetDeviceInformation(
        m_DxgkInterface.DeviceHandle,
        &m_deviceInfo);
    if (!NT_SUCCESS(status))
    {
        COS_LOG_ERROR(
            "DxgkCbGetDeviceInformation(...) failed. (status=%!STATUS!, m_DxgkInterface.DeviceHandle=0x%p)",
            status,
            m_DxgkInterface.DeviceHandle);
        return status;
    }

    {
        NTSTATUS acpiStatus;

        CosKmAcpiReader acpiReader(this, DISPLAY_ADAPTER_HW_ID);
        acpiStatus = acpiReader.Read(ACPI_METHOD_HARDWARE_ID);
        if (NT_SUCCESS(acpiStatus) && (acpiReader.GetOutputArgumentCount() == 1))
        {
            CosKmAcpiArgumentParser acpiParser(&acpiReader, NULL);
            char *pDeviceId;
            ULONG DeviceIdLength;
            acpiStatus = acpiParser.GetAnsiString(&pDeviceId, &DeviceIdLength);
            if (NT_SUCCESS(acpiStatus) && DeviceIdLength)
            {
                m_deviceIdLength = min(DeviceIdLength, sizeof(m_deviceId));
                RtlCopyMemory(&m_deviceId[0], pDeviceId, m_deviceIdLength);
            }
        }
    }

    InitializePowerComponentInfo();

    if (m_aperturePageTable) memset(m_aperturePageTable, 0, (SIZE_T)m_aperturePageCount * sizeof(ULONG));
    memset(m_mwTables, 0, sizeof(m_mwTables));
    m_mwTableCount = 0; m_mwLastVa = 0; m_mwLastPa = 0; m_mwLastProcess = NULL; m_mwUpdates = 0; m_mwFlushes = 0;

    {
        MwVideoInit();
        NTSTATUS hw = MwHwStart();
        MwLog("gpu: MwHwStart -> %x, firmware %s\n", hw, MwHwFirmwareRunning() ? "running" : "not running");
        static LONG s_bugInit;
        if (InterlockedExchange(&s_bugInit, 1) == 0) MwBugCheckInit();
    }

    COS_LOG_TRACE("Adapter was successfully started.");
    return STATUS_SUCCESS;
}

NTSTATUS
CosKmAdapter::Stop()
{
    MwDisplayStop();
    MwVideoStop();
    MwHwStop();

    m_workerExit = true;

    KeSetEvent(&m_workerThreadEvent, 0, FALSE);

    NTSTATUS status = KeWaitForSingleObject(
        m_pWorkerThread,
        Executive,
        KernelMode,
        FALSE,
        NULL);

    status;
    NT_ASSERT(status == STATUS_SUCCESS);

    ObDereferenceObject(m_pWorkerThread);

    COS_LOG_TRACE("Adapter was successfully stopped.");
    return STATUS_SUCCESS;
}

void CosKmAdapter::DpcRoutine(void)
{
    MwHwDpc();
    KeSetEvent(&m_mwDoneEvent, 0, FALSE);

    m_DxgkInterface.DxgkCbNotifyDpc(m_DxgkInterface.DeviceHandle);
}

NTSTATUS
CosKmAdapter::BuildPagingBuffer(
    IN_PDXGKARG_BUILDPAGINGBUFFER   pArgs)
{
    NTSTATUS    Status = STATUS_SUCCESS;
    PBYTE       pDmaBufStart = (PBYTE)pArgs->pDmaBuffer;
    PBYTE       pDmaBufPos = (PBYTE)pArgs->pDmaBuffer;

    switch (pArgs->Operation)
    {
    case DXGK_OPERATION_MAP_APERTURE_SEGMENT:
    {
        if (pArgs->MapApertureSegment.SegmentId == kApertureSegmentId)
        {
            size_t pageIndex = pArgs->MapApertureSegment.OffsetInPages;
            size_t pageCount = pArgs->MapApertureSegment.NumberOfPages;

            if (pageIndex + pageCount > m_aperturePageCount) return STATUS_INVALID_PARAMETER;

            size_t mdlPageOffset = pArgs->MapApertureSegment.MdlOffset;

            PMDL pMdl = pArgs->MapApertureSegment.pMdl;

            for (UINT i = 0; i < pageCount; i++)
            {
                m_aperturePageTable[pageIndex + i] = (ULONG)MmGetMdlPfnArray(pMdl)[mdlPageOffset + i];
            }
            if (!(g_MwFlags & 2) ||
                (pArgs->MapApertureSegment.hAllocation && ((CosKmdAllocation *)pArgs->MapApertureSegment.hAllocation)->m_isPrimary))
                KeFlushIoBuffers(pMdl, FALSE, TRUE);
            if (pArgs->MapApertureSegment.hAllocation && pageIndex >= mdlPageOffset)
                ((CosKmdAllocation *)pArgs->MapApertureSegment.hAllocation)->m_mwAperturePage = (LONG64)(pageIndex - mdlPageOffset) + 1;
        }

    }
    break;

    case DXGK_OPERATION_UNMAP_APERTURE_SEGMENT:
    {
        if (pArgs->MapApertureSegment.SegmentId == kApertureSegmentId)
        {
            size_t pageIndex = pArgs->MapApertureSegment.OffsetInPages;
            size_t pageCount = pArgs->MapApertureSegment.NumberOfPages;

            if (pageIndex + pageCount > m_aperturePageCount) return STATUS_INVALID_PARAMETER;

            if (pArgs->MapApertureSegment.hAllocation)
                ((CosKmdAllocation *)pArgs->MapApertureSegment.hAllocation)->m_mwAperturePage = 0;
            while (pageCount--)
            {
                m_aperturePageTable[pageIndex++] = 0;
            }
        }
    }

    break;

    case DXGK_OPERATION_DISCARD_CONTENT:
        break;

    case DXGK_OPERATION_FILL:
    case DXGK_OPERATION_TRANSFER:
    case DXGK_OPERATION_VIRTUAL_FILL:
    case DXGK_OPERATION_VIRTUAL_TRANSFER:
    {
        MW_PAGE_OP op = {};
        if (pArgs->DmaSize < sizeof(op)) return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
        op.Magic = MW_PAGE_OP_MAGIC;
        op.Op = DXGK_OPERATION_TRANSFER;
        if (pArgs->Operation == DXGK_OPERATION_FILL)
        {
            op.Op = DXGK_OPERATION_FILL;
            op.Pattern = pArgs->Fill.FillPattern;
            op.Size = pArgs->Fill.FillSize;
            op.End[1].Segment = pArgs->Fill.Destination.SegmentId;
            op.End[1].Address = (ULONG64)pArgs->Fill.Destination.SegmentAddress.QuadPart;
        }
        else if (pArgs->Operation == DXGK_OPERATION_VIRTUAL_FILL)
        {
            op.Op = DXGK_OPERATION_FILL;
            op.Pattern = pArgs->FillVirtual.FillPattern;
            op.Size = pArgs->FillVirtual.FillSizeInBytes;
            op.End[1].Segment = ~0u;
            op.End[1].Address = pArgs->FillVirtual.DestinationVirtualAddress;
        }
        else if (pArgs->Operation == DXGK_OPERATION_VIRTUAL_TRANSFER)
        {
            op.Size = pArgs->TransferVirtual.TransferSizeInBytes;
            op.End[0].Segment = op.End[1].Segment = ~0u;
            op.End[0].Address = pArgs->TransferVirtual.SourceVirtualAddress;
            op.End[1].Address = pArgs->TransferVirtual.DestinationVirtualAddress;
        }
        else
        {
            op.Size = pArgs->Transfer.TransferSize;
            op.MdlPage = pArgs->Transfer.MdlOffset;
            op.End[0].Segment = pArgs->Transfer.Source.SegmentId;
            if (op.End[0].Segment) op.End[0].Address = (ULONG64)pArgs->Transfer.Source.SegmentAddress.QuadPart + pArgs->Transfer.TransferOffset;
            else op.End[0].Mdl = pArgs->Transfer.Source.pMdl;
            op.End[1].Segment = pArgs->Transfer.Destination.SegmentId;
            if (op.End[1].Segment) op.End[1].Address = (ULONG64)pArgs->Transfer.Destination.SegmentAddress.QuadPart + pArgs->Transfer.TransferOffset;
            else op.End[1].Mdl = pArgs->Transfer.Destination.pMdl;
        }
        *((MW_PAGE_OP *)pArgs->pDmaBuffer) = op;
        pDmaBufPos += sizeof(op);
    }
    break;

#if COS_GPUVA_SUPPORT

    case DXGK_OPERATION_UPDATE_PAGE_TABLE:
    {
        MwUpdatePageTable(&pArgs->UpdatePageTable);
    }
    break;

    case DXGK_OPERATION_FLUSH_TLB:
    {
        MwFlushTlb(&pArgs->FlushTlb);
    }
    break;

#endif

    default:
    {
        NT_ASSERT(false);

        m_ErrorHit.m_UnSupportedPagingOp = 1;
        Status = STATUS_SUCCESS;
    }
    break;
    }

    pArgs->pDmaBuffer = pDmaBufPos;

    COSDMABUFINFO * pDmaBufInfo = (COSDMABUFINFO *)pArgs->pDmaBufferPrivateData;
    if (pDmaBufInfo && (pArgs->DmaSize == COS_PAGING_BUFFER_SIZE))
    {
        pDmaBufInfo->m_DmaBufState.m_Value = 0;
        pDmaBufInfo->m_DmaBufState.m_bPaging = 1;

        pDmaBufInfo->m_pDmaBuffer = pDmaBufStart;
        pDmaBufInfo->m_DmaBufferSize = pArgs->DmaSize;
    }

    return Status;
}

NTSTATUS
CosKmAdapter::DispatchIoRequest(
    IN_ULONG                    VidPnSourceId,
    IN_PVIDEO_REQUEST_PACKET    VideoRequestPacket)
{
    VidPnSourceId;
    VideoRequestPacket;

    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
CosKmAdapter::SubmitCommand(
    IN_CONST_PDXGKARG_SUBMITCOMMAND     pSubmitCommand)
{
    NTSTATUS        Status = STATUS_SUCCESS;

    CosKmContext *pCosKmContext = (CosKmContext *)pSubmitCommand->hContext;
    pCosKmContext;

    QueueDmaBuffer(pSubmitCommand);

    KeSetEvent(&m_workerThreadEvent, 0, FALSE);

    return Status;
}

#if COS_PHYSICAL_SUPPORT
NTSTATUS
CosKmAdapter::Patch(
    IN_CONST_PDXGKARG_PATCH     pPatch)
{
    COSDMABUFINFO *pDmaBufInfo = (COSDMABUFINFO *)pPatch->pDmaBufferPrivateData;

    CosKmContext * pCosKmContext = (CosKmContext *)pPatch->hContext;
    pCosKmContext;

    pDmaBufInfo->m_DmaBufferPhysicalAddress = pPatch->DmaBufferPhysicalAddress;

    PatchDmaBuffer(
        pDmaBufInfo,
        pPatch->pAllocationList,
        pPatch->AllocationListSize,
        pPatch->pPatchLocationList + pPatch->PatchLocationListSubmissionStart,
        pPatch->PatchLocationListSubmissionLength);

    pDmaBufInfo->m_DmaBufState.m_bPatched = 1;

    return STATUS_SUCCESS;
}
#endif

NTSTATUS
CosKmAdapter::CreateAllocation(
    INOUT_PDXGKARG_CREATEALLOCATION     pCreateAllocation)
{
    if (pCreateAllocation->PrivateDriverDataSize != 0) {
        NT_ASSERT(pCreateAllocation->PrivateDriverDataSize == sizeof(CosAllocationGroupExchange));
        CosAllocationGroupExchange * pCosAllocationGroupExchange = (CosAllocationGroupExchange *)pCreateAllocation->pPrivateDriverData;

        pCosAllocationGroupExchange;
        NT_ASSERT(pCosAllocationGroupExchange->m_dummy == 0);
    }

    CosKmdResource * pCosKmdResource = NULL;

    if (pCreateAllocation->Flags.Resource)
    {
        if (pCreateAllocation->hResource == NULL)
        {
            pCosKmdResource = (CosKmdResource *)ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(CosKmdResource), 'COSD');
            if (!pCosKmdResource)
            {
                COS_LOG_LOW_MEMORY(
                    "Failed to allocate nonpaged pool for sizeof(CosKmdResource) structure. (sizeof(CosKmdResource)=%d)",
                    sizeof(CosKmdResource));
                return STATUS_NO_MEMORY;
            }
            pCosKmdResource->m_dummy = 0;
        }
        else
        {
            pCosKmdResource = (CosKmdResource *)pCreateAllocation->hResource;
        }
    }

    NT_ASSERT(pCreateAllocation->NumAllocations == 1);

    DXGK_ALLOCATIONINFO * pAllocationInfo = pCreateAllocation->pAllocationInfo;

    NT_ASSERT(pAllocationInfo->PrivateDriverDataSize == sizeof(CosAllocationExchange));
    CosAllocationExchange * pCosAllocation = (CosAllocationExchange *)pAllocationInfo->pPrivateDriverData;

    CosAllocationExchange mwTestAllocation;
    if (pAllocationInfo->PrivateDriverDataSize == sizeof(MW_TEST_ALLOCATION) &&
        ((MW_TEST_ALLOCATION *)pAllocationInfo->pPrivateDriverData)->Magic == MW_TEST_ALLOCATION_MAGIC)
    {
        RtlZeroMemory(&mwTestAllocation, sizeof(mwTestAllocation));
        mwTestAllocation.m_magic = CosAllocationExchange::kMagic;
        mwTestAllocation.m_hwSizeBytes = ((MW_TEST_ALLOCATION *)pAllocationInfo->pPrivateDriverData)->SizeBytes;
        mwTestAllocation.m_dataSize = mwTestAllocation.m_hwSizeBytes;
        mwTestAllocation.m_cpuVisible = true;
        pCosAllocation = &mwTestAllocation;
        static volatile LONG nTest;
        if (InterlockedIncrement(&nTest) <= 40)
            MwLog("gpu: test allocation, %u bytes\n", mwTestAllocation.m_hwSizeBytes);
    }
    else if (pAllocationInfo->PrivateDriverDataSize != sizeof(CosAllocationExchange))
    {
        return STATUS_INVALID_PARAMETER;
    }

    if (pCosAllocation->m_magic != CosAllocationExchange::kMagic)
        COS_LOG_ERROR("Allocation magic");

    CosKmdAllocation * pCosKmdAllocation = (CosKmdAllocation *)ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(CosKmdAllocation), 'COSD');
    if (!pCosKmdAllocation)
    {
        if (pCosKmdResource != NULL) ExFreePoolWithTag(pCosKmdResource, 'COSD');

        COS_LOG_ERROR(
            "Failed to allocated nonpaged pool for CosKmdAllocation. (sizeof(CosKmdAllocation)=%d)",
            sizeof(CosKmdAllocation));
        return STATUS_NO_MEMORY;
    }

    *(CosAllocationExchange *)pCosKmdAllocation = *pCosAllocation;
    pCosKmdAllocation->m_mwAperturePage = 0;
    pCosKmdAllocation->m_mwScreen = 0;
    pCosKmdAllocation->m_mwScreenPages = 0;

    pAllocationInfo->hAllocation = pCosKmdAllocation;

    pAllocationInfo->Alignment = 64;
    pAllocationInfo->AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
    pAllocationInfo->EvictionSegmentSet = 0;

    pAllocationInfo->FlagsWddm2.Value = 0;

    pAllocationInfo->FlagsWddm2.CpuVisible = pCosKmdAllocation->m_cpuVisible;

    if (pCosKmdAllocation->m_isPrimary || MwOwnPicture(pCosKmdAllocation)) pAllocationInfo->FlagsWddm2.AccessedPhysically = 1;

    pAllocationInfo->HintedBank.Value = 0;
    pAllocationInfo->MaximumRenamingListLength = 0;
    pAllocationInfo->pAllocationUsageHint = NULL;
    pAllocationInfo->PhysicalAdapterIndex = 0;
    pAllocationInfo->PitchAlignedSize = 0;

    NT_ASSERT(pCosAllocation->m_hwSizeBytes != 0);
    pAllocationInfo->Size = pCosAllocation->m_hwSizeBytes;

#if COS_GPUVA_SUPPORT

    pAllocationInfo->PreferredSegment.Value = 0;
    pAllocationInfo->PreferredSegment.SegmentId0 = kApertureSegmentId;
    pAllocationInfo->PreferredSegment.Direction0 = 0;

    pAllocationInfo->SupportedReadSegmentSet = 1 << (kApertureSegmentId - 1);
    pAllocationInfo->SupportedWriteSegmentSet = 1 << (kApertureSegmentId - 1);
    if (m_vramBytes && pCosAllocation == &mwTestAllocation && !pCosKmdAllocation->m_isPrimary && !pCosKmdAllocation->m_shared &&
        !pCreateAllocation->Flags.Resource && pCosAllocation->m_hwSizeBytes >= (1u << 20))
    {
        pAllocationInfo->PreferredSegment.SegmentId0 = kVramSegmentId;
        pAllocationInfo->PreferredSegment.SegmentId1 = kApertureSegmentId;
        pAllocationInfo->SupportedReadSegmentSet |= 1 << (kVramSegmentId - 1);
        pAllocationInfo->SupportedWriteSegmentSet |= 1 << (kVramSegmentId - 1);
    }

#else

    pAllocationInfo->PreferredSegment.Value = 0;
    pAllocationInfo->PreferredSegment.SegmentId0 = COS_SEGMENT_VIDEO_MEMORY;
    pAllocationInfo->PreferredSegment.Direction0 = 0;

    pAllocationInfo->SupportedReadSegmentSet = 1 << (COS_SEGMENT_VIDEO_MEMORY - 1);
    pAllocationInfo->SupportedWriteSegmentSet = 1 << (COS_SEGMENT_VIDEO_MEMORY - 1);

#endif

    if (pCreateAllocation->Flags.Resource && pCreateAllocation->hResource == NULL && pCosKmdResource != NULL)
    {
        pCreateAllocation->hResource = pCosKmdResource;
    }

    COS_LOG_TRACE(
        "Created allocation. (Flags.CpuVisible=%d, Flags.Cacheable=%d, Size=%Id)",
        pAllocationInfo->Flags.CpuVisible,
        pAllocationInfo->Flags.Cached,
        pAllocationInfo->Size);

    return STATUS_SUCCESS;
}

NTSTATUS
CosKmAdapter::DestroyAllocation(
    IN_CONST_PDXGKARG_DESTROYALLOCATION     pDestroyAllocation)
{
    CosKmdResource * pCosKmdResource = NULL;

    if (pDestroyAllocation->Flags.DestroyResource)
    {
        pCosKmdResource = (CosKmdResource *)pDestroyAllocation->hResource;
    }

    if (pDestroyAllocation->NumAllocations)
    {
        CosKmdAllocation * pCosKmdAllocation = (CosKmdAllocation *)pDestroyAllocation->pAllocationList[0];

        MwDisplayForget(pCosKmdAllocation);
        ExFreePoolWithTag(pCosKmdAllocation, 'COSD');
    }

    if (pCosKmdResource != NULL)
    {
        ExFreePoolWithTag(pCosKmdResource, 'COSD');
    }

    return STATUS_SUCCESS;
}

NTSTATUS
CosKmAdapter::QueryAdapterInfo(
    IN_CONST_PDXGKARG_QUERYADAPTERINFO      pQueryAdapterInfo)
{
    COS_LOG_TRACE(
        "QueryAdapterInfo was called. (Type=%d)",
        pQueryAdapterInfo->Type);

    switch (pQueryAdapterInfo->Type)
    {
    case DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION:
        if (!MwDisplayActive()) return STATUS_NOT_SUPPORTED;
        RtlZeroMemory(pQueryAdapterInfo->pOutputData, pQueryAdapterInfo->OutputDataSize);
        return STATUS_SUCCESS;

    case 18: case 19: case 20: case 21: case 31: case 33:
        if (!MwDisplayActive()) return STATUS_NOT_SUPPORTED;
        MwLog("gpu: QueryAdapterInfo type %u: in %u bytes, out %u bytes, answered zeros\n", (ULONG)pQueryAdapterInfo->Type,
              pQueryAdapterInfo->InputDataSize, pQueryAdapterInfo->OutputDataSize);
        RtlZeroMemory(pQueryAdapterInfo->pOutputData, pQueryAdapterInfo->OutputDataSize);
        if (pQueryAdapterInfo->Type == 19) { static LONG once; if (!InterlockedExchange(&once, 1)) MwLogStack("qai19"); }
        return STATUS_SUCCESS;

    case DXGKQAITYPE_UMDRIVERPRIVATE:
    {
        if (pQueryAdapterInfo->OutputDataSize < sizeof(COSADAPTERINFO))
        {
            COS_LOG_ERROR(
                "Output buffer is too small. (pQueryAdapterInfo->OutputDataSize=%d, sizeof(COSADAPTERINFO)=%d)",
                pQueryAdapterInfo->OutputDataSize,
                sizeof(COSADAPTERINFO));
            return STATUS_BUFFER_TOO_SMALL;
        }
        COSADAPTERINFO* pCosAdapterInfo = (COSADAPTERINFO*)pQueryAdapterInfo->pOutputData;

        pCosAdapterInfo->m_version = COS_VERSION;
        pCosAdapterInfo->m_wddmVersion = m_WDDMVersion;

        pCosAdapterInfo->m_isSoftwareDevice = TRUE;

        RtlCopyMemory(
            pCosAdapterInfo->m_deviceId,
            m_deviceId,
            m_deviceIdLength);
    }
    break;

    case DXGKQAITYPE_DRIVERCAPS:
    {
        if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_DRIVERCAPS))
        {
            COS_ASSERTION(
                "Output buffer is too small. (pQueryAdapterInfo->OutputDataSize=%d, sizeof(DXGK_DRIVERCAPS)=%d)",
                pQueryAdapterInfo->OutputDataSize,
                sizeof(DXGK_DRIVERCAPS));
            return STATUS_BUFFER_TOO_SMALL;
        }

        DXGK_DRIVERCAPS    *pDriverCaps = (DXGK_DRIVERCAPS *)pQueryAdapterInfo->pOutputData;

        pDriverCaps->HighestAcceptableAddress.QuadPart = -1;

        pDriverCaps->ApertureSegmentCommitLimit = (SIZE_T)m_aperturePageCount * PAGE_SIZE;

        if (MwDisplayActive()) pDriverCaps->GammaRampCaps.Gamma_Rgb256x3x16 = 1;

        pDriverCaps->PresentationCaps.SupportKernelModeCommandBuffer = FALSE;
        pDriverCaps->PresentationCaps.SupportSoftwareDeviceBitmaps = TRUE;

        pDriverCaps->PresentationCaps.NoScreenToScreenBlt = TRUE;
        pDriverCaps->PresentationCaps.NoOverlapScreenBlt = TRUE;

        pDriverCaps->PresentationCaps.MaxTextureWidthShift = 3;
        pDriverCaps->PresentationCaps.MaxTextureHeightShift = 3;

        pDriverCaps->FlipCaps.FlipOnVSyncMmIo = TRUE;

#if 1
        pDriverCaps->SchedulingCaps.MultiEngineAware = 1;
#endif

#if 1
        pDriverCaps->SchedulingCaps.CancelCommandAware = 1;
#endif

#if 1
        pDriverCaps->SchedulingCaps.PreemptionAware = 1;
#endif

#if 1
        pDriverCaps->MemoryManagementCaps.CrossAdapterResource = 1;
#endif

#if COS_GPUVA_SUPPORT

        pDriverCaps->MemoryManagementCaps.VirtualAddressingSupported = 1;
        pDriverCaps->MemoryManagementCaps.GpuMmuSupported = 1;
        if (MwDisplayActive()) pDriverCaps->MemoryManagementCaps.SectionBackedPrimary = 1;

#endif

        pDriverCaps->GpuEngineTopology.NbAsymetricProcessingNodes = m_NumNodes;

        pDriverCaps->WDDMVersion = !MwDisplayActive() ? m_WDDMVersion : g_MwWddm24 ? DXGKDDI_WDDMv2_4 : DXGKDDI_WDDMv2;

#if 1
        pDriverCaps->PreemptionCaps.GraphicsPreemptionGranularity = D3DKMDT_GRAPHICS_PREEMPTION_PRIMITIVE_BOUNDARY;
        pDriverCaps->PreemptionCaps.ComputePreemptionGranularity = D3DKMDT_COMPUTE_PREEMPTION_DISPATCH_BOUNDARY;
#endif

        pDriverCaps->SupportNonVGA = MwDisplayActive() ? TRUE : FALSE;

        pDriverCaps->SupportSmoothRotation = MwDisplayActive() ? TRUE : FALSE;

        pDriverCaps->SupportPerEngineTDR = 0;

        pDriverCaps->SupportDirectFlip = MwDisplayActive() && g_MwDirectFlip ? TRUE : FALSE;

        pDriverCaps->SupportRuntimePowerManagement = FALSE;

        pDriverCaps->MiscCaps.ComputeOnly = 0;
    }
    break;

    case DXGKQAITYPE_QUERYSEGMENT4:
    {
        if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_QUERYSEGMENTOUT4))
        {
            COS_ASSERTION(
                "Output buffer is too small. (pQueryAdapterInfo->OutputDataSize=%d, sizeof(DXGK_QUERYSEGMENTOUT4)=%d)",
                pQueryAdapterInfo->OutputDataSize,
                sizeof(DXGK_QUERYSEGMENTOUT4));
            return STATUS_BUFFER_TOO_SMALL;
        }

        DXGK_QUERYSEGMENTOUT4   *pSegmentInfo = (DXGK_QUERYSEGMENTOUT4*)pQueryAdapterInfo->pOutputData;

        if (!pSegmentInfo[0].pSegmentDescriptor)
        {
            pSegmentInfo->NbSegment = m_vramBytes ? 2 : 1;
        }
        else
        {
            pSegmentInfo->PagingBufferPrivateDataSize = sizeof(COSUMDDMAPRIVATEDATA2);

            pSegmentInfo->PagingBufferSegmentId = 0;
            pSegmentInfo->PagingBufferSize = PAGE_SIZE;

#if COS_GPUVA_SUPPORT

            DXGK_SEGMENTDESCRIPTOR4 *pApertureSegmentDesc = (DXGK_SEGMENTDESCRIPTOR4 *)(pSegmentInfo->pSegmentDescriptor);

            memset(pApertureSegmentDesc, 0, sizeof(*pApertureSegmentDesc));

            pApertureSegmentDesc->Flags.Aperture = true;
            pApertureSegmentDesc->Flags.CpuVisible = true;
            pApertureSegmentDesc->Flags.CacheCoherent = true;
            if (MwDisplayActive() && g_MwDirectFlip) pApertureSegmentDesc->Flags.DirectFlip = true;
            pApertureSegmentDesc->Flags.PreservedDuringStandby = true;
            pApertureSegmentDesc->Flags.PreservedDuringHibernate = true;

            pApertureSegmentDesc->BaseAddress.QuadPart = COS_APERTURE_SEGMENT_BASE_ADDRESS;
            pApertureSegmentDesc->CpuTranslatedAddress.QuadPart = 0xFFFFFFFE00000000;
            pApertureSegmentDesc->Size = COS_APERTURE_SEGMENT_SIZE;
            if (m_vramBytes && pSegmentInfo->NbSegment >= 2)
            {
                DXGK_SEGMENTDESCRIPTOR4 *v = (DXGK_SEGMENTDESCRIPTOR4 *)(pSegmentInfo->pSegmentDescriptor + pSegmentInfo->SegmentDescriptorStride);
                memset(v, 0, sizeof(*v));
                v->Flags.CpuVisible = true;
                v->Flags.PreservedDuringStandby = true;
                v->Flags.PreservedDuringHibernate = true;
                v->BaseAddress.QuadPart = 0;
                v->CpuTranslatedAddress.QuadPart = (LONGLONG)m_vramPa;
                v->Size = m_vramBytes;
                MwLog("gpu: segments: aperture and %u MB of its own (stride %u)\n", (ULONG)(m_vramBytes >> 20), (ULONG)pSegmentInfo->SegmentDescriptorStride);
            }

#else

            DXGK_SEGMENTDESCRIPTOR4 *pLocalVidMemSegmentDesc = (DXGK_SEGMENTDESCRIPTOR4 *)(pSegmentInfo->pSegmentDescriptor);

            memset(pLocalVidMemSegmentDesc, 0, sizeof(*pLocalVidMemSegmentDesc));

            pLocalVidMemSegmentDesc->BaseAddress.QuadPart = 0LL;
            pLocalVidMemSegmentDesc->Flags.CpuVisible = true;
            pLocalVidMemSegmentDesc->Flags.CacheCoherent = true;
            pLocalVidMemSegmentDesc->Flags.DirectFlip = true;
            pLocalVidMemSegmentDesc->CpuTranslatedAddress = CosKmdGlobal::s_videoMemoryPhysicalAddress;
            pLocalVidMemSegmentDesc->Size = CosKmdGlobal::s_videoMemorySize;

#endif
        }
    }
    break;

    case DXGKQAITYPE_NUMPOWERCOMPONENTS:
    {
        if (pQueryAdapterInfo->OutputDataSize != sizeof(UINT))
        {
            COS_ASSERTION(
                "Output buffer is unexpected size. (pQueryAdapterInfo->OutputDataSize=%d, sizeof(UINT)=%d)",
                pQueryAdapterInfo->OutputDataSize,
                sizeof(UINT));
            return STATUS_INVALID_PARAMETER;
        }

        *(static_cast<UINT*>(pQueryAdapterInfo->pOutputData)) = GetNumPowerComponents();
    }
    break;

    case DXGKQAITYPE_POWERCOMPONENTINFO:
    {
        if (pQueryAdapterInfo->InputDataSize != sizeof(UINT))
        {
            COS_ASSERTION(
                "Input buffer is not of the expected size. (pQueryAdapterInfo->InputDataSize=%d, sizeof(UINT)=%d)",
                pQueryAdapterInfo->InputDataSize,
                sizeof(UINT));
            return STATUS_INVALID_PARAMETER;
        }

        if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_POWER_RUNTIME_COMPONENT))
        {
            COS_ASSERTION(
                "Output buffer is too small. (pQueryAdapterInfo->OutputDataSize=%d, sizeof(DXGK_POWER_RUNTIME_COMPONENT)=%d)",
                pQueryAdapterInfo->OutputDataSize,
                sizeof(DXGK_POWER_RUNTIME_COMPONENT));
            return STATUS_BUFFER_TOO_SMALL;
        }

        ULONG ComponentIndex = *(reinterpret_cast<UINT*>(pQueryAdapterInfo->pInputData));
        DXGK_POWER_RUNTIME_COMPONENT* pPowerComponent = reinterpret_cast<DXGK_POWER_RUNTIME_COMPONENT*>(pQueryAdapterInfo->pOutputData);

        NTSTATUS status = GetPowerComponentInfo(ComponentIndex, pPowerComponent);
        if (!NT_SUCCESS(status))
        {
            COS_LOG_ERROR(
                "GetPowerComponentInfo(...) failed. (status=%!STATUS!, ComponentIndex=%d, pPowerComponent=0x%p)",
                status,
                ComponentIndex,
                pPowerComponent);
            return status;
        }
    }
    break;

#if COS_GPUVA_SUPPORT

    case DXGKQAITYPE_PHYSICALADAPTERCAPS:
    {
        if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_PHYSICALADAPTERCAPS))
        {
            return STATUS_BUFFER_TOO_SMALL;
        }
        DXGK_PHYSICALADAPTERCAPS *pCaps = (DXGK_PHYSICALADAPTERCAPS *)pQueryAdapterInfo->pOutputData;
        memset(pCaps, 0, sizeof(*pCaps));
        pCaps->NumExecutionNodes = (WORD)m_NumNodes;
        pCaps->PagingNodeIndex = 0;
        pCaps->DxgkPhysicalAdapterHandle = m_DxgkInterface.DeviceHandle;
        pCaps->Flags.GpuMmuSupported = 1;
    }
    break;

    case DXGKQAITYPE_ADAPTERPERFDATA_CAPS:
    {
        if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_ADAPTER_PERFDATACAPS)) return STATUS_BUFFER_TOO_SMALL;
        DXGK_ADAPTER_PERFDATACAPS *pCaps = (DXGK_ADAPTER_PERFDATACAPS *)pQueryAdapterInfo->pOutputData;
        pCaps->MaxMemoryBandwidth = 0;
        pCaps->MaxPCIEBandwidth   = 0;
        pCaps->MaxFanRPM          = 0;
        pCaps->TemperatureMax     = 1150;
        pCaps->TemperatureWarning = 950;
    }
    break;

    case DXGKQAITYPE_GPUVERSION:
    {
        if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_GPUVERSION)) return STATUS_BUFFER_TOO_SMALL;
        DXGK_GPUVERSION *pVer = (DXGK_GPUVERSION *)pQueryAdapterInfo->pOutputData;
        RtlStringCbCopyW(pVer->BiosVersion, sizeof(pVer->BiosVersion), L"rgx.fw DDK 1.15");
        RtlStringCbCopyW(pVer->GpuArchitecture, sizeof(pVer->GpuArchitecture), L"PowerVR Volcanic 35.3.408.101");
    }
    break;

    case DXGKQAITYPE_NODEPERFDATA:
    {
        if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_NODE_PERFDATA)) return STATUS_BUFFER_TOO_SMALL;
        DXGK_NODE_PERFDATA *pNode = (DXGK_NODE_PERFDATA *)pQueryAdapterInfo->pOutputData;
        pNode->Frequency            = MwHwClockHz();
        pNode->MaxFrequency         = 660000000ull;
        pNode->MaxFrequencyOC       = 660000000ull;
        pNode->Voltage              = 0;
        pNode->VoltageMax           = 0;
        pNode->VoltageMaxOC         = 0;
        pNode->MaxTransitionLatency = 0;
    }
    break;

    case DXGKQAITYPE_ADAPTERPERFDATA:
    {
        if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_ADAPTER_PERFDATA)) return STATUS_BUFFER_TOO_SMALL;
        DXGK_ADAPTER_PERFDATA *pPerf = (DXGK_ADAPTER_PERFDATA *)pQueryAdapterInfo->pOutputData;
        pPerf->MemoryFrequency      = 0;
        pPerf->MaxMemoryFrequency   = 0;
        pPerf->MaxMemoryFrequencyOC = 0;
        pPerf->MemoryBandwidth      = 0;
        pPerf->PCIEBandwidth        = 0;
        pPerf->FanRPM               = 0;
        pPerf->Power                = 0;
        {
            static volatile LONG s_lastTemp;
            const ULONG t = MwHwGpuTempDeci();
            if (t) InterlockedExchange(&s_lastTemp, (LONG)t);
            pPerf->Temperature      = t ? t : (ULONG)s_lastTemp;
        }
        pPerf->PowerStateOverride   = MwHwClockHz() != 0;
    }
    break;

    case DXGKQAITYPE_GPUMMUCAPS:
    {
        DXGK_GPUMMUCAPS *pGpuMmuCaps = (DXGK_GPUMMUCAPS *)pQueryAdapterInfo->pOutputData;

        memset(pGpuMmuCaps, 0, sizeof(DXGK_GPUMMUCAPS));

        pGpuMmuCaps->ZeroInPteSupported = 0;
        pGpuMmuCaps->CacheCoherentMemorySupported = 1;

        pGpuMmuCaps->PageTableUpdateMode = DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;

        pGpuMmuCaps->VirtualAddressBitCount = COS_GPU_VA_BIT_COUNT;
        pGpuMmuCaps->PageTableLevelCount = COS_PAGE_TABLE_LEVEL_COUNT;
    }
    break;

    case DXGKQAITYPE_PAGETABLELEVELDESC:
    {

        static DXGK_PAGE_TABLE_LEVEL_DESC s_CosPageTableLevelDesc[COS_PAGE_TABLE_LEVEL_COUNT] =
        {
            { 9,  1, 1, PAGE_SIZE, 0 },
            { 9,  1, 1, PAGE_SIZE, 0 },
            { 10, 1, 1, 2 * PAGE_SIZE, 0 },
        };

        UINT PageTableLevel = *((UINT *)pQueryAdapterInfo->pInputData);
        DXGK_PAGE_TABLE_LEVEL_DESC *pPageTableLevelDesc = (DXGK_PAGE_TABLE_LEVEL_DESC *)pQueryAdapterInfo->pOutputData;
        if (PageTableLevel >= COS_PAGE_TABLE_LEVEL_COUNT) return STATUS_INVALID_PARAMETER;

        *pPageTableLevelDesc = s_CosPageTableLevelDesc[PageTableLevel];
    }
    break;

#endif

    case DXGKQAITYPE_HISTORYBUFFERPRECISION:
    {
        UINT NumStructures = pQueryAdapterInfo->OutputDataSize / sizeof(DXGKARG_HISTORYBUFFERPRECISION);

        for (UINT i = 0; i < NumStructures; i++)
        {
            DXGKARG_HISTORYBUFFERPRECISION *pHistoryBufferPrecision = ((DXGKARG_HISTORYBUFFERPRECISION *)pQueryAdapterInfo->pOutputData) + i;

            pHistoryBufferPrecision->PrecisionBits = 64;
        }

    }
    break;

    default:
        COS_LOG_WARNING(
            "Unsupported query type. (pQueryAdapterInfo->Type=%d, pQueryAdapterInfo=0x%p)",
            pQueryAdapterInfo->Type,
            pQueryAdapterInfo);
        return STATUS_NOT_SUPPORTED;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
CosKmAdapter::DescribeAllocation(
    INOUT_PDXGKARG_DESCRIBEALLOCATION       pDescribeAllocation)
{
    CosKmdAllocation *pAllocation = (CosKmdAllocation *)pDescribeAllocation->hAllocation;

    pDescribeAllocation->Width = pAllocation->m_mip0Info.TexelWidth;
    pDescribeAllocation->Height = pAllocation->m_mip0Info.TexelHeight;
    pDescribeAllocation->Format = TranslateDxgiFormat(pAllocation->m_format);

    pDescribeAllocation->MultisampleMethod.NumSamples = pAllocation->m_sampleDesc.Count;
    pDescribeAllocation->MultisampleMethod.NumQualityLevels = pAllocation->m_sampleDesc.Quality;

    pDescribeAllocation->RefreshRate.Numerator = pAllocation->m_primaryDesc.ModeDesc.RefreshRate.Numerator;
    pDescribeAllocation->RefreshRate.Denominator = pAllocation->m_primaryDesc.ModeDesc.RefreshRate.Denominator;

    return STATUS_SUCCESS;

}

NTSTATUS
CosKmAdapter::GetNodeMetadata(
    UINT                            NodeOrdinal,
    OUT_PDXGKARG_GETNODEMETADATA    pGetNodeMetadata
    )
{
    RtlZeroMemory(pGetNodeMetadata, sizeof(*pGetNodeMetadata));

    pGetNodeMetadata->EngineType = NodeOrdinal == MW_NODE_COPY ? DXGK_ENGINE_TYPE_COPY : DXGK_ENGINE_TYPE_3D;

    RtlStringCbPrintfW(pGetNodeMetadata->FriendlyName,
        sizeof(pGetNodeMetadata->FriendlyName),
        NodeOrdinal == MW_NODE_COPY ? L"Copy" : L"3D");

#if COS_GPUVA_SUPPORT

    pGetNodeMetadata->GpuMmuSupported = 1;

#endif

    return STATUS_SUCCESS;
}

#if COS_GPUVA_SUPPORT

NTSTATUS
CosKmAdapter::SubmitCommandVirtual(
    IN_CONST_PDXGKARG_SUBMITCOMMANDVIRTUAL  pSubmitCommandVirtual)
{
    COSDMABUFINFO * pDmaBufInfo = (COSDMABUFINFO *)pSubmitCommandVirtual->pDmaBufferPrivateData;

    if (!pSubmitCommandVirtual->Flags.Resubmission)
    {
        pDmaBufInfo->m_mwContext = pSubmitCommandVirtual->hContext;
        pDmaBufInfo->m_DmaBufferGpuVa = pSubmitCommandVirtual->DmaBufferVirtualAddress;
        pDmaBufInfo->m_DmaBufferSize = pSubmitCommandVirtual->DmaBufferSize;

        pDmaBufInfo->m_DmaBufState.m_Value = 0;
        pDmaBufInfo->m_DmaBufState.m_bGpuVaCommandBuffer = 1;

        pDmaBufInfo->m_DmaBufState.m_bPaging = pSubmitCommandVirtual->Flags.Paging;

        pDmaBufInfo->m_DmaBufStallDuration = 0;

        CosKmContext *pContext = (CosKmContext *)pSubmitCommandVirtual->hContext;
        if (!pDmaBufInfo->m_DmaBufState.m_bPaging)
        {
            if (pContext && pContext->MwKernelContext())
                pDmaBufInfo->m_DmaBufState.m_bGpuVaCommandBuffer = 0;
            else if (pSubmitCommandVirtual->DmaBufferPrivateDataSize >= sizeof(MW_SUBMIT) &&
                     ((MW_SUBMIT *)pDmaBufInfo)->Magic == MW_PRESENT_MAGIC)
            {
                static volatile LONG s_n;
                const bool real = MwPresentTake(pSubmitCommandVirtual->hContext, (MW_PRESENT_OP *)((MW_SUBMIT *)pDmaBufInfo)->Cmd);
                if (real)
                    pDmaBufInfo->m_DmaBufState.m_bGpuVaCommandBuffer = 0;
                else
                    ((MW_SUBMIT *)pDmaBufInfo)->Magic = 0;
                if (InterlockedIncrement(&s_n) <= 6)
                    MwLog("gpu: a program's present: %s (flags %x)\n", real ? "ok" : "not one of ours", pSubmitCommandVirtual->Flags.Value);
            }
        }
    }

    NT_ASSERT(pDmaBufInfo->m_DmaBufState.m_bPreempted == pSubmitCommandVirtual->Flags.Resubmission);

    DXGKARG_SUBMITCOMMAND   submitCommand = { 0 };

    submitCommand.hContext = pSubmitCommandVirtual->hContext;

    submitCommand.DmaBufferPhysicalAddress.QuadPart = pSubmitCommandVirtual->DmaBufferVirtualAddress;
    submitCommand.DmaBufferSize = pSubmitCommandVirtual->DmaBufferSize;
    
    submitCommand.DmaBufferSubmissionStartOffset = 0;
    submitCommand.DmaBufferSubmissionEndOffset = pSubmitCommandVirtual->DmaBufferSize;

    submitCommand.pDmaBufferPrivateData = pDmaBufInfo;
    submitCommand.DmaBufferPrivateDataSize = pSubmitCommandVirtual->DmaBufferPrivateDataSize;

    submitCommand.SubmissionFenceId = pSubmitCommandVirtual->SubmissionFenceId;

    submitCommand.Flags = pSubmitCommandVirtual->Flags;

    submitCommand.EngineOrdinal = pSubmitCommandVirtual->EngineOrdinal;
    submitCommand.NodeOrdinal = pSubmitCommandVirtual->NodeOrdinal;

    QueueDmaBuffer(&submitCommand);

    KeSetEvent(&m_workerThreadEvent, 0, FALSE);

    return S_OK;
}

#endif

NTSTATUS
CosKmAdapter::PreemptCommand(
    IN_CONST_PDXGKARG_PREEMPTCOMMAND    pPreemptCommand)
{

    UINT node = pPreemptCommand->NodeOrdinal < MW_NUM_NODES ? pPreemptCommand->NodeOrdinal : MW_NODE_3D;
    m_preemptionRequest[node] = *pPreemptCommand;
    InterlockedExchange(&m_mwPreemptRequested[node], 1);

    KeSetEvent(&m_preemptionEvent, 0, FALSE);

    return STATUS_SUCCESS;
}

NTSTATUS
CosKmAdapter::CancelCommand(
    IN_CONST_PDXGKARG_CANCELCOMMAND )
{

    return STATUS_SUCCESS;
}

NTSTATUS
CosKmAdapter::ResetFromTimeout(void)
{

    ULONG64 mwStart = KeQueryInterruptTime();
    MwLog("gpu: ResetFromTimeout\n");
    MwDisplayLogState("reset");
    m_mwResetNode = MW_ALL_NODES;
    KeSetEvent(&m_resetRequestEvent, 0, FALSE);

    KeWaitForSingleObject(
        &m_resetCompletionEvent,
        Executive,
        KernelMode,
        FALSE,
        NULL);
    MwLog("gpu: ResetFromTimeout: the worker took %llu ms\n", (KeQueryInterruptTime() - mwStart) / 10000);

    m_bInHangState = false;

    RtlCopyMemory(m_lastCompletetdFenceId, m_lastSubmittedFenceId, sizeof(m_lastCompletetdFenceId));

    return STATUS_SUCCESS;
}

NTSTATUS
CosKmAdapter::RestartFromTimeout(void)
{
    MwLog("gpu: RestartFromTimeout\n");

    return STATUS_SUCCESS;
}

NTSTATUS
CosKmAdapter::CollectDbgInfo(
    IN_CONST_PDXGKARG_COLLECTDBGINFO    pCollectDbgInfo)
{

    MwHwLogWorker();
    MwLog("gpu: CollectDbgInfo: reason %x (engine timeout %x, TDR %x), preempt waiting 3D %u (fence %u) copy %u (fence %u), "
          "submitted 3D %u copy %u, completed %u %u\n", pCollectDbgInfo->Reason, VIDEO_ENGINE_TIMEOUT_DETECTED,
          VIDEO_TDR_TIMEOUT_DETECTED, m_mwPreemptWaiting[0], m_preemptionRequest[0].PreemptionFenceId,
          m_mwPreemptWaiting[1], m_preemptionRequest[1].PreemptionFenceId, m_lastSubmittedFenceId[0], m_lastSubmittedFenceId[1],
          m_lastCompletetdFenceId[0], m_lastCompletetdFenceId[1]);
    switch (pCollectDbgInfo->Reason)
    {
    case VIDEO_ENGINE_TIMEOUT_DETECTED:
    case VIDEO_TDR_TIMEOUT_DETECTED:
        if (sizeof(*this) < pCollectDbgInfo->BufferSize)
        {
            memcpy(pCollectDbgInfo->pBuffer, this, sizeof(*this));
        }
        break;
    default:
        NT_ASSERT(false);
        break;
    }

    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS CosKmAdapter::QueryDependentEngineGroup(
    DXGKARG_QUERYDEPENDENTENGINEGROUP* ArgsPtr
)
{
    PAGED_CODE();
    COS_ASSERT_MAX_IRQL(PASSIVE_LEVEL);

    NT_ASSERT(ArgsPtr->EngineOrdinal == 0);

    ArgsPtr->DependentNodeOrdinalMask = 1u << ArgsPtr->NodeOrdinal;

    return STATUS_SUCCESS;
}

NTSTATUS
CosKmAdapter::QueryEngineStatus(
    DXGKARG_QUERYENGINESTATUS  *pQueryEngineStatus)
{
    COS_LOG_TRACE("QueryEngineStatus was called.");

    pQueryEngineStatus->EngineStatus.Responsive = 1;

    return STATUS_SUCCESS;
}

NTSTATUS
CosKmAdapter::ResetEngine(
    INOUT_PDXGKARG_RESETENGINE  pResetEngine)
{
    NT_ASSERT(pResetEngine->NodeOrdinal < MW_NUM_NODES);
    NT_ASSERT(pResetEngine->EngineOrdinal == 0);
    UINT node = pResetEngine->NodeOrdinal < MW_NUM_NODES ? pResetEngine->NodeOrdinal : 0;

    MwLog("gpu: ResetEngine node %u\n", node);
    m_mwResetNode = node;
    KeSetEvent(&m_resetRequestEvent, 0, FALSE);

    KeWaitForSingleObject(
        &m_resetCompletionEvent,
        Executive,
        KernelMode,
        FALSE,
        NULL);

    m_bInHangState = false;

    pResetEngine->LastAbortedFenceId = m_lastSubmittedFenceId[node];

    m_lastCompletetdFenceId[node] = m_lastSubmittedFenceId[node];
    m_mwResetNode = MW_ALL_NODES;

    return STATUS_SUCCESS;
}

NTSTATUS
CosKmAdapter::CreateProcess(
    IN DXGKARG_CREATEPROCESS   *pArgs)
{
#if COS_GPUVA_SUPPORT

    CosKmdProcess *  pCosKmdProcess;

    pCosKmdProcess = (CosKmdProcess *)ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(CosKmdProcess), 'COSD');
    if (NULL == pCosKmdProcess)
    {
        return STATUS_NO_MEMORY;
    }

    RtlZeroMemory(pCosKmdProcess, sizeof(*pCosKmdProcess));

    pArgs->hKmdProcess = pCosKmdProcess;

    return STATUS_SUCCESS;

#else

    pArgs->hKmdProcess = 0;
    COS_ASSERTION("Not implemented");
    return STATUS_NOT_IMPLEMENTED;

#endif
}

NTSTATUS
CosKmAdapter::DestroyProcess(
    IN HANDLE KmdProcessHandle)
{
    {
        CosKmdProcess *p = (CosKmdProcess *)KmdProcessHandle;
        static volatile LONG n;
        if (InterlockedIncrement(&n) <= 60)
            MwLog("gpu: DestroyProcess %p: contexts made %ld, still open %ld; devices made %ld, still open %ld\n",
                  p, p->m_mwMade, p->m_mwContexts, p->m_mwDevicesMade, p->m_mwDevices);
    }
    if (!MwHwProcessGone(KmdProcessHandle))
        MwHwMemCtxFree(((CosKmdProcess *)KmdProcessHandle)->m_memCtx);
    ExFreePoolWithTag(KmdProcessHandle, 'COSD');

    return STATUS_SUCCESS;
}

void
CosKmAdapter::SetStablePowerState(
    IN_CONST_PDXGKARG_SETSTABLEPOWERSTATE  pArgs)
{
    UNREFERENCED_PARAMETER(pArgs);
    COS_ASSERTION("Not implemented");
}

NTSTATUS
CosKmAdapter::CalibrateGpuClock(
    IN UINT32                                   ,
    IN UINT32                                   ,
    OUT_PDXGKARG_CALIBRATEGPUCLOCK              pClockCalibration
    )
{
    LARGE_INTEGER f;
    LARGE_INTEGER c = KeQueryPerformanceCounter(&f);
    pClockCalibration->GpuFrequency = (UINT64)f.QuadPart;
    pClockCalibration->GpuClockCounter = (UINT64)c.QuadPart;
    pClockCalibration->CpuClockCounter = (UINT64)c.QuadPart;
    return STATUS_SUCCESS;
}

NTSTATUS
CosKmAdapter::Escape(
    IN_CONST_PDXGKARG_ESCAPE        pEscape)
{
    NTSTATUS        Status;

    if (pEscape->PrivateDriverDataSize < sizeof(UINT))
    {
        COS_LOG_ERROR(
            "PrivateDriverDataSize is too small. (pEscape->PrivateDriverDataSize=%d, sizeof(UINT)=%d)",
            pEscape->PrivateDriverDataSize,
            sizeof(UINT));
        return STATUS_BUFFER_TOO_SMALL;
    }

    UINT    EscapeId = *((UINT *)pEscape->pPrivateDriverData);

    if (EscapeId == MW_ESCAPE_MAGIC)
    {
        CosKmDevice *dev = (CosKmDevice *)pEscape->hDevice;
        if (dev && dev->MwProcess() && KeGetCurrentIrql() == PASSIVE_LEVEL)
        {
            MwHwNoteProcess(((CosKmdProcess *)dev->MwProcess())->m_memCtx);
        }
        return MwHwEscape(pEscape->pPrivateDriverData, pEscape->PrivateDriverDataSize, dev ? dev->MwProcess() : NULL);
    }

#pragma warning( disable : 4065 )
    switch (EscapeId)
    {

    default:

        NT_ASSERT(false);
        Status = STATUS_NOT_SUPPORTED;
        break;
    }

    COS_ASSERTION("Not implemented");
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
CosKmAdapter::QueryChildRelations(
    INOUT_PDXGK_CHILD_DESCRIPTOR    ChildRelations,
    IN_ULONG                        ChildRelationsSize)
{
    ChildRelations;
    ChildRelationsSize;

    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
CosKmAdapter::QueryChildStatus(
    IN_PDXGK_CHILD_STATUS   ChildStatus,
    IN_BOOLEAN              NonDestructiveOnly)
{
    ChildStatus;
    NonDestructiveOnly;

    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
CosKmAdapter::QueryDeviceDescriptor(
    IN_ULONG                        ChildUid,
    INOUT_PDXGK_DEVICE_DESCRIPTOR   pDeviceDescriptor)
{
    ChildUid;
    pDeviceDescriptor;

    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
CosKmAdapter::NotifyAcpiEvent(
    IN_DXGK_EVENT_TYPE  EventType,
    IN_ULONG            Event,
    IN_PVOID            Argument,
    OUT_PULONG          AcpiFlags)
{
    EventType;
    Event;
    Argument;
    AcpiFlags;

    COS_ASSERTION("Not implemented");
    return STATUS_NOT_IMPLEMENTED;
}

void
CosKmAdapter::ResetDevice(void)
{
    COS_ASSERTION("Not implemented");
}

NTSTATUS
CosKmAdapter::SetVirtualMachineData(
    IN_CONST_PDXGKARG_SETVIRTUALMACHINEDATA pArgs)
{
    pArgs;

    COS_ASSERTION("Not implemented");
    return STATUS_NOT_IMPLEMENTED;
}

#if COS_PHYSICAL_SUPPORT
void
CosKmAdapter::PatchDmaBuffer(
    COSDMABUFINFO*                  pDmaBufInfo,
    CONST DXGK_ALLOCATIONLIST*      pAllocationList,
    UINT                            allocationListSize,
    CONST D3DDDI_PATCHLOCATIONLIST* pPatchLocationList,
    UINT                            patchAllocationList)
{
    PBYTE       pDmaBuf = (PBYTE)pDmaBufInfo->m_pDmaBuffer;

    for (UINT i = 0; i < patchAllocationList; i++)
    {
        auto patch = &pPatchLocationList[i];

        allocationListSize;
        NT_ASSERT(patch->AllocationIndex < allocationListSize);

        auto allocation = &pAllocationList[patch->AllocationIndex];

        CosKmdDeviceAllocation * pCosKmdDeviceAllocation = (CosKmdDeviceAllocation *)allocation->hDeviceSpecificAllocation;

        if (allocation->SegmentId != 0)
        {
            DbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_TRACE_LEVEL, "Patch CosKmdDeviceAllocation %lx at %lx\n", pCosKmdDeviceAllocation, allocation->PhysicalAddress);
            DbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_TRACE_LEVEL, "Patch buffer offset %lx allocation offset %lx\n", patch->PatchOffset, patch->AllocationOffset);

            NT_ASSERT(allocation->SegmentId == COS_SEGMENT_VIDEO_MEMORY);
            if (pDmaBufInfo->m_DmaBufState.m_bSwCommandBuffer)
            {
                PHYSICAL_ADDRESS    allocAddress;

                allocAddress.QuadPart = allocation->PhysicalAddress.QuadPart + (LONGLONG)patch->AllocationOffset;
                *((PHYSICAL_ADDRESS *)(pDmaBuf + patch->PatchOffset)) = allocAddress;
            }
            else
            {
				UINT64 physicalOffset = (UINT64) allocation->PhysicalAddress.QuadPart + patch->AllocationOffset;

				NT_ASSERT(physicalOffset < CosKmdGlobal::s_videoMemorySize);

				UINT64    physicalAddress = (UINT64) CosKmdGlobal::s_videoMemoryPhysicalAddress.QuadPart + physicalOffset;

                *((UINT64 *)(pDmaBuf + patch->PatchOffset)) = physicalAddress;
            }
        }
    }
}
#endif

bool
CosKmAdapter::ValidateDmaBuffer(
    COSDMABUFINFO*                  pDmaBufInfo,
    CONST DXGK_ALLOCATIONLIST*      pAllocationList,
    UINT                            allocationListSize,
    CONST D3DDDI_PATCHLOCATIONLIST* pPatchLocationList,
    UINT                            patchAllocationList)
{
    PBYTE           pDmaBuf = (PBYTE)pDmaBufInfo->m_pDmaBuffer;
    bool            bValidateDmaBuffer = true;

    pDmaBuf;
    pAllocationList;

    if (! pDmaBufInfo->m_DmaBufState.m_bSwCommandBuffer)
    {
        for (UINT i = 0; i < patchAllocationList; i++)
        {
            auto patch = &pPatchLocationList[i];

            allocationListSize;
            if (patch->AllocationIndex >= allocationListSize)
            {
                NT_ASSERT(false);
                return false;
            }
        }
    }

    return bValidateDmaBuffer;
}

void
CosKmAdapter::QueueDmaBuffer(
    IN_CONST_PDXGKARG_SUBMITCOMMAND pSubmitCommand)
{
    COSDMABUFINFO *         pDmaBufInfo = (COSDMABUFINFO *)pSubmitCommand->pDmaBufferPrivateData;
    KIRQL                   OldIrql;
    COSDMABUFSUBMISSION *   pDmaBufSubmission;

    KeAcquireSpinLock(&m_dmaBufQueueLock, &OldIrql);

    if ((pSubmitCommand->DmaBufferPhysicalAddress.QuadPart == 0) &&
        (pSubmitCommand->DmaBufferSubmissionStartOffset == 0) &&
        (pSubmitCommand->DmaBufferSubmissionEndOffset == 0))
    {
        m_ErrorHit.m_PreparationError = 1;
    }

    if (g_bTriggerTDR)
    {
        g_bTriggerEngineReset = false;
        g_bTriggerPreemption = false;
    }
    if (g_bTriggerEngineReset)
    {
        g_bTriggerPreemption = false;
    }

    if (!pDmaBufInfo->m_DmaBufState.m_bSubmittedOnce)
    {
        pDmaBufInfo->m_DmaBufState.m_bSubmittedOnce = 1;

        if ((!pDmaBufInfo->m_DmaBufState.m_bPaging) &&
            g_bTriggerPreemption)
        {
            pDmaBufInfo->m_DmaBufStallDuration = COS_DMA_BUF_STALL_DURATION;

            g_bTriggerPreemption = false;
        }

        if (g_bTriggerEngineReset &&
            (!pDmaBufInfo->m_DmaBufState.m_bPaging))
        {
            g_bTriggerEngineReset = false;

            m_bInHangState = true;
        }
    }

    if (g_bTriggerTDR &&
        pDmaBufInfo->m_DmaBufState.m_bPaging)
    {
        g_bTriggerTDR = false;

        m_bInHangState = true;
    }

    NT_ASSERT(!IsListEmpty(&m_dmaBufSubmissionFree));

    pDmaBufSubmission = CONTAINING_RECORD(RemoveHeadList(&m_dmaBufSubmissionFree), COSDMABUFSUBMISSION, m_QueueEntry);

    pDmaBufSubmission->m_pDmaBufInfo = pDmaBufInfo;

    pDmaBufSubmission->m_StartOffset = pSubmitCommand->DmaBufferSubmissionStartOffset;
    pDmaBufSubmission->m_EndOffset = pSubmitCommand->DmaBufferSubmissionEndOffset;
    pDmaBufSubmission->m_SubmissionFenceId = pSubmitCommand->SubmissionFenceId;
    pDmaBufSubmission->m_mwNode = pSubmitCommand->NodeOrdinal < MW_NUM_NODES ? pSubmitCommand->NodeOrdinal : MW_NODE_3D;

    pDmaBufSubmission->m_bSimulateHang = m_bInHangState;

    InsertTailList(&m_dmaBufQueue, &pDmaBufSubmission->m_QueueEntry);

    m_lastSubmittedFenceId[pDmaBufSubmission->m_mwNode] = pSubmitCommand->SubmissionFenceId;

    KeReleaseSpinLock(&m_dmaBufQueueLock, OldIrql);
}

void
CosKmAdapter::HwDmaBufCompletionDpcRoutine(
    KDPC   *pDPC,
    PVOID   deferredContext,
    PVOID   systemArgument1,
    PVOID   systemArgument2)
{
    CosKmAdapter   *pCosKmAdapter = CosKmAdapter::Cast(deferredContext);

    UNREFERENCED_PARAMETER(pDPC);
    UNREFERENCED_PARAMETER(systemArgument1);
    UNREFERENCED_PARAMETER(systemArgument2);

    KeSetEvent(&pCosKmAdapter->m_hwDmaBufCompletionEvent, 0, FALSE);
}

COS_NONPAGED_SEGMENT_BEGIN;

_Use_decl_annotations_
NTSTATUS CosKmAdapter::SetVidPnSourceAddress (
    const DXGKARG_SETVIDPNSOURCEADDRESS* SetVidPnSourceAddressPtr
    )
{
    SetVidPnSourceAddressPtr;

    NT_ASSERT(!CosKmdGlobal::IsRenderOnly());
    return STATUS_NOT_SUPPORTED;
}

COS_NONPAGED_SEGMENT_END;
COS_PAGED_SEGMENT_BEGIN;

_Use_decl_annotations_
NTSTATUS CosKmAdapter::QueryInterface (QUERY_INTERFACE* Args)
{
    COS_LOG_WARNING(
        "Received QueryInterface for unsupported interface. (InterfaceType=%!GUID!)",
        Args->InterfaceType);
    return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_
NTSTATUS CosKmAdapter::GetStandardAllocationDriverData (
    DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA* Args
    )
{
    PAGED_CODE();
    COS_ASSERT_MAX_IRQL(PASSIVE_LEVEL);

    {
        static volatile LONG n;
        if (InterlockedIncrement(&n) <= 24)
            MwLog("gpu: standard allocation type %u (%s)\n", (ULONG)Args->StandardAllocationType,
                  Args->pAllocationPrivateDriverData ? "data" : "sizes");
    }

    if (!Args->pResourcePrivateDriverData && !Args->pAllocationPrivateDriverData)
    {
        Args->ResourcePrivateDriverDataSize = sizeof(CosAllocationGroupExchange);
        Args->AllocationPrivateDriverDataSize = sizeof(CosAllocationExchange);
        if (Args->StandardAllocationType == D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE)
            Args->pCreateShadowSurfaceData->Pitch = Args->pCreateShadowSurfaceData->Width * 4;
        if (Args->StandardAllocationType == D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE)
            Args->pCreateStagingSurfaceData->Pitch = Args->pCreateStagingSurfaceData->Width * 4;
        return STATUS_SUCCESS;
    }

    NT_ASSERT(Args->pResourcePrivateDriverData && Args->pResourcePrivateDriverData);
    NT_ASSERT(
        Args->ResourcePrivateDriverDataSize ==
        sizeof(CosAllocationGroupExchange));

    NT_ASSERT(
        Args->AllocationPrivateDriverDataSize ==
        sizeof(CosAllocationExchange));

    new (Args->pResourcePrivateDriverData) CosAllocationGroupExchange();
    auto allocParams = new (Args->pAllocationPrivateDriverData) CosAllocationExchange();

    allocParams->m_magic = CosAllocationExchange::kMagic;
    allocParams->m_shared = false;
    allocParams->m_cpuVisible = false;

    switch (Args->StandardAllocationType)
    {
    case D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE:
    {
        const D3DKMDT_SHAREDPRIMARYSURFACEDATA* surfData =
                Args->pCreateSharedPrimarySurfaceData;

        COS_LOG_TRACE(
            "Preparing private allocation data for SHAREDPRIMARYSURFACEDATA. (Width=%d, Height=%d, Format=%d, RefreshRate=%d/%d, VidPnSourceId=%d)",
            surfData->Width,
            surfData->Height,
            surfData->Format,
            surfData->RefreshRate.Numerator,
            surfData->RefreshRate.Denominator,
            surfData->VidPnSourceId);

        allocParams->m_resourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
        allocParams->m_mip0Info.TexelWidth = surfData->Width;
        allocParams->m_mip0Info.TexelHeight = surfData->Height;
        allocParams->m_mip0Info.TexelDepth = 1;
        allocParams->m_mip0Info.PhysicalWidth = surfData->Width;
        allocParams->m_mip0Info.PhysicalHeight = surfData->Height;
        allocParams->m_mip0Info.PhysicalDepth = 1;

        allocParams->m_usage = D3D10_DDI_USAGE_IMMUTABLE;

        allocParams->m_bindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_PRESENT;

        allocParams->m_mapFlags = 0;

        allocParams->m_miscFlags = D3D10_DDI_RESOURCE_MISC_SHARED;

        allocParams->m_format = DxgiFormatFromD3dDdiFormat(surfData->Format);
        allocParams->m_sampleDesc.Count = 1;
        allocParams->m_sampleDesc.Quality = 0;
        allocParams->m_mipLevels = 1;
        allocParams->m_arraySize = 1;
        allocParams->m_isPrimary = true;
        allocParams->m_primaryDesc.Flags = 0;
        allocParams->m_primaryDesc.VidPnSourceId = surfData->VidPnSourceId;
        allocParams->m_primaryDesc.ModeDesc.Width = surfData->Width;
        allocParams->m_primaryDesc.ModeDesc.Height = surfData->Height;
        allocParams->m_primaryDesc.ModeDesc.Format = DxgiFormatFromD3dDdiFormat(surfData->Format);
        allocParams->m_primaryDesc.ModeDesc.RefreshRate.Numerator = surfData->RefreshRate.Numerator;
        allocParams->m_primaryDesc.ModeDesc.RefreshRate.Denominator = surfData->RefreshRate.Denominator;
        allocParams->m_primaryDesc.ModeDesc.ScanlineOrdering = DXGI_DDI_MODE_SCANLINE_ORDER_UNSPECIFIED;
        allocParams->m_primaryDesc.ModeDesc.Rotation = DXGI_DDI_MODE_ROTATION_UNSPECIFIED;
        allocParams->m_primaryDesc.ModeDesc.Scaling = DXGI_DDI_MODE_SCALING_UNSPECIFIED;
        allocParams->m_primaryDesc.DriverFlags = 0;

        allocParams->m_hwLayout = CosHwLayout::Linear;
        allocParams->m_hwWidthPixels = surfData->Width;
        allocParams->m_hwHeightPixels = surfData->Height;

        NT_ASSERT(surfData->Format == D3DDDIFMT_A8R8G8B8);
        allocParams->m_hwSizeBytes = surfData->Width * 4 * surfData->Height;

        allocParams->m_dataSize = surfData->Width * 4 * surfData->Height;
        allocParams->m_textureLayout = D3D12DDI_TL_ROW_MAJOR;

        return STATUS_SUCCESS;
    }
    case D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE:
    {
        const D3DKMDT_SHADOWSURFACEDATA* surfData = Args->pCreateShadowSurfaceData;
        COS_LOG_TRACE(
            "Preparing private allocation data for SHADOWSURFACE. (Width=%d, Height=%d, Format=%d)",
            surfData->Width,
            surfData->Height,
            surfData->Format);

        allocParams->m_resourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
        allocParams->m_mip0Info.TexelWidth = surfData->Width;
        allocParams->m_mip0Info.TexelHeight = surfData->Height;
        allocParams->m_mip0Info.TexelDepth = 1;
        allocParams->m_mip0Info.PhysicalWidth = surfData->Width;
        allocParams->m_mip0Info.PhysicalHeight = surfData->Height;
        allocParams->m_mip0Info.PhysicalDepth = 1;
        allocParams->m_usage = D3D10_DDI_USAGE_DEFAULT;

        static_assert(
            !(D3D10_DDI_BIND_PIPELINE_MASK & D3D10_DDI_BIND_PRESENT),
            "BIND_PRESENT must not be part of BIND_MASK");
        allocParams->m_bindFlags = D3D10_DDI_BIND_PIPELINE_MASK;

        allocParams->m_mapFlags = D3D10_DDI_MAP_READWRITE;
        allocParams->m_miscFlags = D3D10_DDI_RESOURCE_MISC_SHARED;

        allocParams->m_format = DxgiFormatFromD3dDdiFormat(surfData->Format);
        allocParams->m_sampleDesc.Count = 1;
        allocParams->m_sampleDesc.Quality = 0;
        allocParams->m_mipLevels = 1;
        allocParams->m_arraySize = 1;
        allocParams->m_isPrimary = true;
        allocParams->m_primaryDesc.Flags = 0;
        allocParams->m_primaryDesc.ModeDesc.Width = surfData->Width;
        allocParams->m_primaryDesc.ModeDesc.Height = surfData->Height;
        allocParams->m_primaryDesc.ModeDesc.Format = DxgiFormatFromD3dDdiFormat(surfData->Format);
        allocParams->m_primaryDesc.DriverFlags = 0;
        allocParams->m_hwLayout = CosHwLayout::Linear;
        allocParams->m_hwWidthPixels = surfData->Width;
        allocParams->m_hwHeightPixels = surfData->Height;

        NT_ASSERT(surfData->Format == D3DDDIFMT_A8R8G8B8);
        allocParams->m_hwSizeBytes = surfData->Width * 4 * surfData->Height;
        allocParams->m_cpuVisible = true;

        Args->pCreateShadowSurfaceData->Pitch = surfData->Width * 4;

        allocParams->m_dataSize = surfData->Width * 4 * surfData->Height;
        allocParams->m_textureLayout = D3D12DDI_TL_ROW_MAJOR;

        return STATUS_SUCCESS;
    }
    case D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE:
    {
        D3DKMDT_STAGINGSURFACEDATA* surfData = Args->pCreateStagingSurfaceData;
        allocParams->m_resourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
        allocParams->m_mip0Info.TexelWidth = surfData->Width;
        allocParams->m_mip0Info.TexelHeight = surfData->Height;
        allocParams->m_mip0Info.TexelDepth = 1;
        allocParams->m_mip0Info.PhysicalWidth = surfData->Width;
        allocParams->m_mip0Info.PhysicalHeight = surfData->Height;
        allocParams->m_mip0Info.PhysicalDepth = 1;
        allocParams->m_usage = D3D10_DDI_USAGE_STAGING;
        allocParams->m_bindFlags = 0;
        allocParams->m_mapFlags = D3D10_DDI_MAP_READWRITE;
        allocParams->m_miscFlags = 0;
        allocParams->m_format = DxgiFormatFromD3dDdiFormat(D3DDDIFMT_X8R8G8B8);
        allocParams->m_sampleDesc.Count = 1;
        allocParams->m_sampleDesc.Quality = 0;
        allocParams->m_mipLevels = 1;
        allocParams->m_arraySize = 1;
        allocParams->m_isPrimary = false;
        allocParams->m_hwLayout = CosHwLayout::Linear;
        allocParams->m_hwWidthPixels = surfData->Width;
        allocParams->m_hwHeightPixels = surfData->Height;
        allocParams->m_hwSizeBytes = surfData->Width * 4 * surfData->Height;
        allocParams->m_dataSize = surfData->Width * 4 * surfData->Height;
        allocParams->m_textureLayout = D3D12DDI_TL_ROW_MAJOR;
        allocParams->m_cpuVisible = true;
        surfData->Pitch = surfData->Width * 4;
        return STATUS_SUCCESS;
    }
    case D3DKMDT_STANDARDALLOCATION_GDISURFACE:
    {
        D3DKMDT_GDISURFACEDATA* surfData = Args->pCreateGdiSurfaceData;

        static volatile LONG s_gdi;
        if (InterlockedIncrement(&s_gdi) <= 24)
            MwLog("gpu: GDI surface: type %u, %ux%u, format %u, flags %x\n", (ULONG)surfData->Type, surfData->Width,
                  surfData->Height, (ULONG)surfData->Format, surfData->Flags.Value);
        if (surfData->Type == D3DKMDT_GDISURFACE_TEXTURE_CROSSADAPTER ||
            surfData->Type == D3DKMDT_GDISURFACE_TEXTURE_CPUVISIBLE_CROSSADAPTER)
        {
            if (surfData->Format == D3DDDIFMT_UNKNOWN)
            {

                allocParams->m_resourceDimension = D3D10DDIRESOURCE_BUFFER;
                allocParams->m_mip0Info.TexelWidth = surfData->Width;
                allocParams->m_mip0Info.TexelHeight = surfData->Height;
                allocParams->m_mip0Info.TexelDepth = 1;
                allocParams->m_mip0Info.PhysicalWidth = surfData->Width;
                allocParams->m_mip0Info.PhysicalHeight = surfData->Height;
                allocParams->m_mip0Info.PhysicalDepth = 1;
                allocParams->m_usage = D3D10_DDI_USAGE_DEFAULT;

                allocParams->m_bindFlags = D3D10_DDI_BIND_PIPELINE_MASK;

                allocParams->m_mapFlags = D3D10_DDI_MAP_READWRITE;
                allocParams->m_miscFlags = D3D10_DDI_RESOURCE_MISC_SHARED;

                allocParams->m_format = DxgiFormatFromD3dDdiFormat(surfData->Format);
                allocParams->m_sampleDesc.Count = 1;
                allocParams->m_sampleDesc.Quality = 0;
                allocParams->m_mipLevels = 1;
                allocParams->m_arraySize = 1;
                allocParams->m_isPrimary = false;

                allocParams->m_hwLayout = CosHwLayout::Linear;
                allocParams->m_hwWidthPixels = surfData->Width;
                allocParams->m_hwHeightPixels = surfData->Height;

                allocParams->m_hwSizeBytes = surfData->Width;

                allocParams->m_shared = true;
                allocParams->m_cpuVisible = true;
                
                allocParams->m_dataSize = surfData->Width;
                allocParams->m_textureLayout = D3D12DDI_TL_ROW_MAJOR;

                surfData->Pitch = surfData->Width;
            }
            else
            {

                COS_ASSERTION("Needs to be implemented");
                return STATUS_NOT_IMPLEMENTED;
            }

        } else {
            COS_ASSERTION("Needs to be implemented");
            return STATUS_NOT_IMPLEMENTED;
        }
         

        return STATUS_SUCCESS;
    }
    default:
        COS_ASSERTION(
            "Unknown standard allocation type. (StandardAllocationType=%d)",
            Args->StandardAllocationType);
        return STATUS_INVALID_PARAMETER;
    }
}

_Use_decl_annotations_
NTSTATUS CosKmAdapter::SetPalette (const DXGKARG_SETPALETTE* )
{
    PAGED_CODE();
    COS_ASSERT_MAX_IRQL(PASSIVE_LEVEL);

    COS_ASSERTION("Not implemented.");
    return STATUS_NOT_IMPLEMENTED;
}

_Use_decl_annotations_
NTSTATUS CosKmAdapter::SetPointerPosition (
    const DXGKARG_SETPOINTERPOSITION* SetPointerPositionPtr
    )
{
    SetPointerPositionPtr;

    PAGED_CODE();
    COS_ASSERT_MAX_IRQL(PASSIVE_LEVEL);

    NT_ASSERT(!CosKmdGlobal::IsRenderOnly());
    return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_
NTSTATUS CosKmAdapter::SetPointerShape (
    const DXGKARG_SETPOINTERSHAPE* SetPointerShapePtr
    )
{
    SetPointerShapePtr;

    PAGED_CODE();
    COS_ASSERT_MAX_IRQL(PASSIVE_LEVEL);

    NT_ASSERT(!CosKmdGlobal::IsRenderOnly());
    return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_
NTSTATUS CosKmAdapter::IsSupportedVidPn (
    DXGKARG_ISSUPPORTEDVIDPN* IsSupportedVidPnPtr
    )
{
    PAGED_CODE();
    COS_ASSERT_MAX_IRQL(PASSIVE_LEVEL);

    IsSupportedVidPnPtr;

    NT_ASSERT(!CosKmdGlobal::IsRenderOnly());
    return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_
NTSTATUS CosKmAdapter::RecommendFunctionalVidPn (
    const DXGKARG_RECOMMENDFUNCTIONALVIDPN* const RecommendFunctionalVidPnPtr
    )
{
    PAGED_CODE();
    COS_ASSERT_MAX_IRQL(PASSIVE_LEVEL);

    RecommendFunctionalVidPnPtr;

    NT_ASSERT(!CosKmdGlobal::IsRenderOnly());
    return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_
NTSTATUS CosKmAdapter::EnumVidPnCofuncModality (
    const DXGKARG_ENUMVIDPNCOFUNCMODALITY* const EnumCofuncModalityPtr
    )
{
    PAGED_CODE();
    COS_ASSERT_MAX_IRQL(PASSIVE_LEVEL);

    EnumCofuncModalityPtr;

    NT_ASSERT(!CosKmdGlobal::IsRenderOnly());
    return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_
NTSTATUS CosKmAdapter::SetVidPnSourceVisibility (
    const DXGKARG_SETVIDPNSOURCEVISIBILITY* SetVidPnSourceVisibilityPtr
    )
{
    PAGED_CODE();
    COS_ASSERT_MAX_IRQL(PASSIVE_LEVEL);

    SetVidPnSourceVisibilityPtr;

    NT_ASSERT(!CosKmdGlobal::IsRenderOnly());
    return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_
NTSTATUS CosKmAdapter::CommitVidPn (
    const DXGKARG_COMMITVIDPN* const CommitVidPnPtr
    )
{
    PAGED_CODE();
    COS_ASSERT_MAX_IRQL(PASSIVE_LEVEL);

    CommitVidPnPtr;

    NT_ASSERT(!CosKmdGlobal::IsRenderOnly());
    return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_
NTSTATUS CosKmAdapter::UpdateActiveVidPnPresentPath (
    const DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH* const UpdateActiveVidPnPresentPathPtr
    )
{
    PAGED_CODE();
    COS_ASSERT_MAX_IRQL(PASSIVE_LEVEL);

    UpdateActiveVidPnPresentPathPtr;

    NT_ASSERT(!CosKmdGlobal::IsRenderOnly());
    return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_
NTSTATUS CosKmAdapter::RecommendMonitorModes (
    const DXGKARG_RECOMMENDMONITORMODES* const RecommendMonitorModesPtr
    )
{
    PAGED_CODE();
    COS_ASSERT_MAX_IRQL(PASSIVE_LEVEL);

    RecommendMonitorModesPtr;

    NT_ASSERT(!CosKmdGlobal::IsRenderOnly());
    return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_
NTSTATUS CosKmAdapter::GetScanLine (DXGKARG_GETSCANLINE* )
{
    PAGED_CODE();
    COS_ASSERT_MAX_IRQL(PASSIVE_LEVEL);

    COS_ASSERTION("Not implemented");
    return STATUS_NOT_IMPLEMENTED;
}

_Use_decl_annotations_
NTSTATUS CosKmAdapter::QueryVidPnHWCapability (
    DXGKARG_QUERYVIDPNHWCAPABILITY* VidPnHWCapsPtr
    )
{
    PAGED_CODE();
    COS_ASSERT_MAX_IRQL(PASSIVE_LEVEL);

    VidPnHWCapsPtr;

    NT_ASSERT(!CosKmdGlobal::IsRenderOnly());
    return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_
NTSTATUS CosKmAdapter::StopDeviceAndReleasePostDisplayOwnership (
    D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
    DXGK_DISPLAY_INFORMATION* DisplayInfoPtr
    )
{
    PAGED_CODE();
    COS_ASSERT_MAX_IRQL(PASSIVE_LEVEL);

    DisplayInfoPtr;
    TargetId;

    NT_ASSERT(!CosKmdGlobal::IsRenderOnly());
    return STATUS_NOT_SUPPORTED;
}

COS_PAGED_SEGMENT_END;
