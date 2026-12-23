#include "CosKmd.h"

#include "CosKmdLogging.h"
#include "CosKmdSoftAdapter.tmh"

#include "CosKmdSoftAdapter.h"
#include "CosGpuCommand.h"
#include "CosKmdMetaCommand.h"
#include "MwGpuHw.h"
#include "MwUapi.h"
#include "CosKmdDevice.h"
#include "CosKmdContext.h"
#include "CosKmdProcess.h"
#include "MwLog.h"

void * CosKmdSoftAdapter::operator new(size_t size)
{
    return ExAllocatePoolWithTag(NonPagedPoolNx, size, 'COSD');
}

void CosKmdSoftAdapter::operator delete(void * ptr)
{
    ExFreePool(ptr);
}

NTSTATUS
CosKmdSoftAdapter::Start(
    IN_PDXGK_START_INFO     DxgkStartInfo,
    IN_PDXGKRNL_INTERFACE   DxgkInterface,
    OUT_PULONG              NumberOfVideoPresentSources,
    OUT_PULONG              NumberOfChildren)
{
    return CosKmAdapter::Start(DxgkStartInfo, DxgkInterface, NumberOfVideoPresentSources, NumberOfChildren);
}

void
CosKmdSoftAdapter::ProcessRenderBuffer(
    COSDMABUFSUBMISSION * pDmaBufSubmission)
{
    COSDMABUFINFO * pDmaBufInfo = pDmaBufSubmission->m_pDmaBufInfo;

    NT_ASSERT(pDmaBufInfo->m_DmaBufState.m_bSwCommandBuffer);

    NT_ASSERT(0 == (pDmaBufSubmission->m_EndOffset - pDmaBufSubmission->m_StartOffset) % sizeof(GpuCommand));

    GpuCommand * pGpuCommand = (GpuCommand *)(pDmaBufInfo->m_pDmaBuffer + pDmaBufSubmission->m_StartOffset);
    GpuCommand * pEndofCommand = (GpuCommand *)(pDmaBufInfo->m_pDmaBuffer + pDmaBufSubmission->m_EndOffset);

    for (; pGpuCommand < pEndofCommand; pGpuCommand++)
    {
        switch (pGpuCommand->m_commandId)
        {
        case Header:
        case Nop:
            break;
        case ResourceCopy:
        {
            RtlCopyMemory(
                ((BYTE *)CosKmdGlobal::s_pVideoMemory) + pGpuCommand->m_resourceCopy.m_dstGpuAddress.QuadPart,
                ((BYTE *)CosKmdGlobal::s_pVideoMemory) + pGpuCommand->m_resourceCopy.m_srcGpuAddress.QuadPart,
                pGpuCommand->m_resourceCopy.m_sizeBytes);
        }
        break;
        default:
            break;
        }
    }
}

#if COS_GPUVA_SUPPORT

void
CosKmdSoftAdapter::ProcessHWRenderBuffer(
    COSDMABUFSUBMISSION * pDmaBufSubmission)
{
    UNREFERENCED_PARAMETER(pDmaBufSubmission);
}

#else

#if COS_RS_2LEVEL_SUPPORT

void
CosKmdSoftAdapter::ProcessHWRenderBuffer(
    COSDMABUFSUBMISSION * pDmaBufSubmission)
{
    COSDMABUFINFO * pDmaBufInfo = pDmaBufSubmission->m_pDmaBufInfo;

    NT_ASSERT(false == pDmaBufInfo->m_DmaBufState.m_bSwCommandBuffer);

    BYTE * pGpuCommand = pDmaBufInfo->m_pDmaBuffer + pDmaBufSubmission->m_StartOffset;
    BYTE * pEndofCommand = pDmaBufInfo->m_pDmaBuffer + pDmaBufSubmission->m_EndOffset;
    UINT64 commandSize;

    BOOL bDescriptorTableSet = false;
    GpuHWDescriptor * pDescriptorTable = NULL;
    BOOL bRootSignatureSet = false;
    BYTE * pRootValues = NULL;

    for (; pGpuCommand < pEndofCommand; pGpuCommand += commandSize)
    {
        switch (*((GpuCommandId *)pGpuCommand))
        {
        case Header:
        case Nop:
            commandSize = sizeof(GpuCommand);
            break;
        case QwordWrite:
            {
                GpuHwQwordWrite * pQwordWrite = (GpuHwQwordWrite *)pGpuCommand;

                ULONGLONG * pGpuAddress = (ULONGLONG *)(((PBYTE)CosKmdGlobal::s_pVideoMemory) +
                                                        (pQwordWrite->m_gpuAddress.QuadPart - CosKmdGlobal::s_videoMemoryPhysicalAddress.QuadPart));
                *pGpuAddress = pQwordWrite->m_data;

                commandSize = sizeof(GpuHwQwordWrite);
            }
            break;
        case DescriptorHeapSet:
            {
                GpuHwDescriptorHeapSet * pDescriptorHeapSet = (GpuHwDescriptorHeapSet *)pGpuCommand;

                bDescriptorTableSet = true;

                pDescriptorTable = (GpuHWDescriptor *)(((PBYTE)CosKmdGlobal::s_pVideoMemory) +
                                                       (pDescriptorHeapSet->m_descriptorHeapGpuAddress.QuadPart - CosKmdGlobal::s_videoMemoryPhysicalAddress.QuadPart));

                commandSize = sizeof(GpuHwDescriptorHeapSet);
            }
            break;
        case RootSignature2LevelSet:
            {
                GpuHWRootSignature2LSet * pRootSignatureSet = (GpuHWRootSignature2LSet *)pGpuCommand;

                bRootSignatureSet = true;

                pRootValues = pRootSignatureSet->m_rootValues;

                commandSize = pRootSignatureSet->m_commandSize;
            }
            break;
        case ComputeShaderDispatch:
            {
                GpuHwComputeShaderDisptch * pCSDispatch = (GpuHwComputeShaderDisptch *)pGpuCommand;

                if (bRootSignatureSet)
                {
                    KFLOATING_SAVE floatingSave;

                    KeSaveFloatingPointState(&floatingSave);

#if ENABLE_FOR_COSTEST

                    UINT numElements =  pCSDispatch->m_numThreadPerGroup*
                                        pCSDispatch->m_threadGroupCountX*
                                        pCSDispatch->m_threadGroupCountY*
                                        pCSDispatch->m_threadGroupCountZ;

                    UINT * pIntIn1 = (UINT *)(((PBYTE)CosKmdGlobal::s_pVideoMemory) + 
                                              ((*(LONGLONG *)(pRootValues + 0)) - CosKmdGlobal::s_videoMemoryPhysicalAddress.QuadPart));

                    UINT * pIntIn2 = (UINT *)(((PBYTE)CosKmdGlobal::s_pVideoMemory) + 
                                              ((*(LONGLONG *)(pRootValues + 8)) - CosKmdGlobal::s_videoMemoryPhysicalAddress.QuadPart));

                    UINT * pIntOut = (UINT *)(((PBYTE)CosKmdGlobal::s_pVideoMemory) +
                                              ((*(LONGLONG *)(pRootValues + 0x10)) - CosKmdGlobal::s_videoMemoryPhysicalAddress.QuadPart));

                    for (UINT i = 0; i < numElements; i++)
                    {
                        *pIntOut++ = *pIntIn1++ + *pIntIn2++;
                        *((FLOAT *)pIntOut++) = *((FLOAT *)pIntIn1++) + *((FLOAT *)pIntIn2++);
                    }

#elif ENABLE_FOR_COSTEST2

                    UINT numElements =  pCSDispatch->m_numThreadPerGroup*
                                        pCSDispatch->m_threadGroupCountX*
                                        pCSDispatch->m_threadGroupCountY*
                                        pCSDispatch->m_threadGroupCountZ;

                    UINT * pIntIn1 = (UINT *)(((PBYTE)CosKmdGlobal::s_pVideoMemory) + 
                                              ((*(LONGLONG *)(pRootValues + 0)) - CosKmdGlobal::s_videoMemoryPhysicalAddress.QuadPart));

                    UINT * pIntIn2 = (UINT *)(((PBYTE)CosKmdGlobal::s_pVideoMemory) + 
                                              ((*(LONGLONG *)(pRootValues + 8)) - CosKmdGlobal::s_videoMemoryPhysicalAddress.QuadPart));

                    UINT * pIntOut = (UINT *)(((PBYTE)CosKmdGlobal::s_pVideoMemory) + 
                                              (pDescriptorTable[1 + 1].m_resourceGpuAddress.QuadPart - CosKmdGlobal::s_videoMemoryPhysicalAddress.QuadPart));

                    for (UINT i = 0; i < numElements; i++)
                    {
                        *pIntOut++ = *pIntIn1++ + *pIntIn2++;
                        *((FLOAT *)pIntOut++) = *((FLOAT *)pIntIn1++) + *((FLOAT *)pIntIn2++);
                    }

#endif

                    KeRestoreFloatingPointState(&floatingSave);
                }

                commandSize = pCSDispatch->m_commandSize;
            }
            break;
        case MetaCommandExecute:
            {
                GpuHwMetaCommand *  pMetaCommand = (GpuHwMetaCommand *)pGpuCommand;

                CosKmExecuteMetaCommand(pMetaCommand);

                commandSize = pMetaCommand->m_commandSize;
            }
            break;
        default:
            {
                NT_ASSERT(false);
                commandSize = pEndofCommand - pGpuCommand;
            }
            break;
        }
    }
}

#else

void
CosKmdSoftAdapter::ProcessHWRenderBuffer(
    COSDMABUFSUBMISSION * pDmaBufSubmission)
{
    COSDMABUFINFO * pDmaBufInfo = pDmaBufSubmission->m_pDmaBufInfo;

    NT_ASSERT(false == pDmaBufInfo->m_DmaBufState.m_bSwCommandBuffer);

    BYTE * pGpuCommand = pDmaBufInfo->m_pDmaBuffer + pDmaBufSubmission->m_StartOffset;
    BYTE * pEndofCommand = pDmaBufInfo->m_pDmaBuffer + pDmaBufSubmission->m_EndOffset;
    UINT64 commandSize;

    BOOL bRootSignatureSet = false;
    GpuHWConstantDescriptor * pCbvTable = NULL;
    GpuHWDescriptor * pSrvTable = NULL;
    GpuHWDescriptor * pUavTable = NULL;

    for (; pGpuCommand < pEndofCommand; pGpuCommand += commandSize)
    {
        switch (*((GpuCommandId *)pGpuCommand))
        {
        case Header:
        case Nop:
            commandSize = sizeof(GpuCommand);
            break;
        case RootSignatureSet:
            {
                GpuHWRootSignatureSet * pRootSignatureSet = (GpuHWRootSignatureSet *)pGpuCommand;

                bRootSignatureSet = true;

                BYTE * pRSData = (BYTE *)(pRootSignatureSet + 1);

                if (pRootSignatureSet->m_numCbvRegisters)
                {
                    pCbvTable = (GpuHWConstantDescriptor *)pRSData;

                    pRSData += (sizeof(GpuHWConstantDescriptor)*pRootSignatureSet->m_numCbvRegisters);
                }
                if (pRootSignatureSet->m_numSrvRegisters)
                {
                    pSrvTable = (GpuHWDescriptor *)pRSData;

                    pRSData += (sizeof(GpuHWDescriptor)*pRootSignatureSet->m_numSrvRegisters);
                }
                if (pRootSignatureSet->m_numUavRegisters)
                {
                    pUavTable = (GpuHWDescriptor *)pRSData;
                }

                commandSize = pRootSignatureSet->m_commandSize;
            }
            break;
        case ComputeShaderDispatch:
            {
                GpuHwComputeShaderDisptch * pCSDispatch = (GpuHwComputeShaderDisptch *)pGpuCommand;

                if (bRootSignatureSet)
                {
                    uint8_t * uav[3];

                    for (int i = 0; i < 3; i++) {
                        NT_ASSERT(CosKmdGlobal::s_videoMemoryPhysicalAddress.QuadPart <= pUavTable[i].m_resourceGpuAddress.QuadPart);
                        UINT64 offset = (UINT64)(pUavTable[i].m_resourceGpuAddress.QuadPart - CosKmdGlobal::s_videoMemoryPhysicalAddress.QuadPart);
                        NT_ASSERT(offset < CosKmdGlobal::s_videoMemorySize);
                        uav[i] = (uint8_t *) CosKmdGlobal::s_pVideoMemory + offset;
                    }

                    UNREFERENCED_PARAMETER(uav);

#if ENABLE_FOR_COSTEST
                    KFLOATING_SAVE floatingSave;

                    KeSaveFloatingPointState(&floatingSave);

                    UINT numElements =  pCSDispatch->m_numThreadPerGroup*
                                        pCSDispatch->m_threadGroupCountX*
                                        pCSDispatch->m_threadGroupCountY*
                                        pCSDispatch->m_threadGroupCountZ;

                    UINT * pIntIn1 = (UINT *)uav[0];
                    UINT * pIntIn2 = (UINT *)uav[1];
                    UINT * pIntOut = (UINT *)uav[2];

                    for (UINT i = 0; i < numElements; i++)
                    {
                        *pIntOut++ = *pIntIn1++ + *pIntIn2++;
                        *((FLOAT *)pIntOut++) = *((FLOAT *)pIntIn1++) + *((FLOAT *)pIntIn2++);
                    }

                    KeRestoreFloatingPointState(&floatingSave);
#endif
                }

                commandSize = pCSDispatch->m_commandSize;
            }
            break;
        case MetaCommandExecute:
            {
                GpuHwMetaCommand *  pMetaCommand = (GpuHwMetaCommand *)pGpuCommand;

                CosKmExecuteMetaCommand(pMetaCommand);

                commandSize = pMetaCommand->m_commandSize;
            }
            break;
        default:
            {
                NT_ASSERT(false);
                commandSize = pEndofCommand - pGpuCommand;
            }
            break;
        }
    }
}

#endif

#endif

#if COS_GPUVA_SUPPORT

void
CosKmdSoftAdapter::ProcessGpuVaRenderBuffer(
    COSDMABUFSUBMISSION *   pDmaBufSubmission)
{
    static volatile LONG s_n;
    ULONG job = 0;
    BOOLEAN ok;
    const char *what = "NULL";
    COSDMABUFINFO *info = pDmaBufSubmission->m_pDmaBufInfo;
    MW_SUBMIT *sub = (MW_SUBMIT *)info;
    CosKmContext *ctx = (CosKmContext *)info->m_mwContext;
    if (ctx && (ctx->m_mwType == MW_CTX_COMPUTE || ctx->m_mwType == MW_CTX_TRANSFER) && sub->Magic == MW_JOB_MAGIC &&
        (sub->CmdSize != 0 || ctx->m_mwType == MW_CTX_TRANSFER) && sub->CmdSize <= MW_JOB_MAX_CMD)
    {
        CosKmdProcess *proc = ctx->MwDevice()->MwProcess();
        what = ctx->m_mwType == MW_CTX_COMPUTE ? "compute" : "transfer";
        ok = MwHwKickUser(&ctx->m_mwHw, ctx->m_mwType, proc ? proc->m_memCtx : NULL, ctx->m_mwStatic,
                          ctx->m_mwStaticSize, sub->Cmd, sub->CmdSize, NULL, &pDmaBufSubmission->m_mwSync, &job);
        pDmaBufSubmission->m_mwXfer = ctx->m_mwType == MW_CTX_TRANSFER;
    }
    else if (ctx && ctx->m_mwType == MW_CTX_RENDER && sub->Magic == MW_JOB_XFER_MAGIC && sub->CmdSize == sizeof(MW_XFER_JOB) &&
             ((MW_XFER_JOB *)sub->Cmd)->CmdSize <= sizeof(((MW_XFER_JOB *)0)->Cmd) &&
             ((MW_XFER_JOB *)sub->Cmd)->StaticSize <= sizeof(((MW_XFER_JOB *)0)->Static))
    {
        CosKmdProcess *proc = ctx->MwDevice()->MwProcess();
        MW_XFER_JOB *x = (MW_XFER_JOB *)sub->Cmd;
        what = "transfer";
        ok = MwHwKickUser(&ctx->m_mwHwXfer, MW_CTX_TRANSFER, proc ? proc->m_memCtx : NULL, x->Static, x->StaticSize,
                          x->Cmd, x->CmdSize, ctx->m_mwHw, &pDmaBufSubmission->m_mwSync, &job);
        pDmaBufSubmission->m_mwXfer = TRUE;
    }
    else if (ctx && ctx->m_mwType == MW_CTX_RENDER && sub->Magic == MW_JOB_MAGIC && sub->CmdSize >= sizeof(MW_RENDER_JOB) &&
             sub->CmdSize <= MW_JOB_MAX_CMD)
    {
        CosKmdProcess *proc = ctx->MwDevice()->MwProcess();
        what = "render";
        ok = MwHwKickRender(&ctx->m_mwHw, proc ? proc->m_memCtx : NULL, ctx->m_mwStatic, ctx->m_mwStaticSize,
                            sub->Cmd, sub->CmdSize, ctx->m_mwHwXfer, &pDmaBufSubmission->m_mwSync, &job);
    }
    else
    {
        ok = MwHwKickNullAsync(&pDmaBufSubmission->m_mwSync, &job);
    }
    pDmaBufSubmission->m_mwWhat = what;
    pDmaBufSubmission->m_mwValue = job;
    if (!ok) pDmaBufSubmission->m_mwSync = NULL;
    LONG n = InterlockedIncrement(&s_n);
    if (n <= 8 || !ok)
        MwLog("MwGpuKmd: render submission %u (%s): fence %u, command buffer %llx size %u -> firmware job %u %s\n", n,
              what, pDmaBufSubmission->m_SubmissionFenceId, (ULONG64)info->m_DmaBufferGpuVa, info->m_DmaBufferSize, job,
              ok ? "kicked" : "NOT kicked");
}

#endif

BOOLEAN CosKmdSoftAdapter::InterruptRoutine(
    IN_ULONG        MessageNumber)
{
    MessageNumber;

    BOOLEAN queueDpc;
    if (!MwHwInterrupt(&queueDpc)) return false;
    if (queueDpc) m_DxgkInterface.DxgkCbQueueDpc(m_DxgkInterface.DeviceHandle);
    return true;
}

