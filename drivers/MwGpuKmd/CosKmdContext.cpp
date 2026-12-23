#include "CosKmd.h"

#include "CosKmdLogging.h"
#include "MwLog.h"
#include "CosKmdContext.tmh"

#include "CosKmdAdapter.h"
#include "CosKmdDevice.h"
#include "CosKmdContext.h"
#include "CosKmdAllocation.h"
#include "CosGpuCommand.h"
#include "CosKmdGlobal.h"
#include "CosKmdUtil.h"
#include "CosKmdProcess.h"
#include "MwUapi.h"
#include "MwGpuHw.h"

NTSTATUS
__stdcall
CosKmContext::DdiRender(
    IN_CONST_HANDLE         hContext,
    INOUT_PDXGKARG_RENDER   pRender)
{
    MW_TRACE_DDI();
    DbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_TRACE_LEVEL, "CosKmdRender hAdapter=%lx\n", hContext);

    CosKmContext  *pCosKmContext = CosKmContext::Cast(hContext);
    CosKmAdapter  *pCosKmAdapter = pCosKmContext->m_pDevice->m_pCosKmAdapter;

    pRender->MultipassOffset;
    pRender->DmaBufferSegmentId;
    pRender->DmaBufferPhysicalAddress;
    pRender->pDmaBufferPrivateData;
    pRender->DmaBufferPrivateDataSize;

    NT_ASSERT(pRender->DmaSize >= pRender->CommandLength);

#ifdef SSR_END_DMA
    __try {
        memcpy(pRender->pDmaBuffer, pRender->pCommand, COS_COMMAND_BUFFER_SIZE);
    }
#else
    __try {
        memcpy(pRender->pDmaBuffer, pRender->pCommand, pRender->CommandLength);
    }
#endif
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        COS_LOG_ERROR("Caught structured exception while copying usermode buffer.");
        return STATUS_INVALID_PARAMETER;
    }

    GpuCommand *    pCmdBufHeader = (GpuCommand *)pRender->pDmaBuffer;
    if (pCmdBufHeader->m_commandId != Header)
    {
        COS_LOG_ERROR(
            "Invalid command buffer header. (pCmdBufHeader->m_commandId=0x%x, Header=0x%x)",
            pCmdBufHeader->m_commandId,
            Header);
        return STATUS_ILLEGAL_INSTRUCTION;
    }

    NT_ASSERT(pRender->PatchLocationListOutSize >= pRender->PatchLocationListInSize);

    D3DDDI_PATCHLOCATIONLIST * pPatchLocationList = pRender->pPatchLocationListOut;

    __try {
        for (UINT i = 0; i < pRender->PatchLocationListInSize; i++)
        {
            pPatchLocationList[i] = pRender->pPatchLocationListIn[i];
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        COS_LOG_ERROR("Caught structured exception while copying usermode buffer.");
        return STATUS_INVALID_PARAMETER;
    }

    pRender->pPatchLocationListOut += pRender->PatchLocationListInSize;

    COSDMABUFINFO * pDmaBufInfo = (COSDMABUFINFO *)pRender->pDmaBufferPrivateData;

    pDmaBufInfo->m_DmaBufState.m_Value = 0;
    pDmaBufInfo->m_DmaBufState.m_bRender = 1;
    pDmaBufInfo->m_DmaBufState.m_bSwCommandBuffer = pCmdBufHeader->m_commandBufferHeader.m_swCommandBuffer;

    pDmaBufInfo->m_pDmaBuffer = (PBYTE)pRender->pDmaBuffer;
#if COS_PHYSICAL_SUPPORT
    pDmaBufInfo->m_DmaBufferPhysicalAddress.QuadPart = 0;
#else
    pDmaBufInfo->m_DmaBufferGpuVa = 0;
#endif
    pDmaBufInfo->m_DmaBufferSize = pRender->DmaSize;

    bool isValidDmaBuffer;

    isValidDmaBuffer = pCosKmAdapter->ValidateDmaBuffer(
        pDmaBufInfo,
        pRender->pAllocationList,
        pRender->AllocationListSize,
        pPatchLocationList,
        pRender->PatchLocationListInSize);

    if (! isValidDmaBuffer)
    {
        COS_LOG_ERROR("DMA buffer is not valid. (pDmaBufInfo=0x%p)", pDmaBufInfo);
        return STATUS_INVALID_PARAMETER;
    }

#if COS_PHYSICAL_SUPPORT
    pCosKmAdapter->PatchDmaBuffer(
        pDmaBufInfo,
        pRender->pAllocationList,
        pRender->AllocationListSize,
        pPatchLocationList,
        pRender->PatchLocationListInSize);
#endif

    pRender->pDmaBuffer = (char *)pRender->pDmaBuffer + pRender->CommandLength;

    return STATUS_SUCCESS;
}

NTSTATUS
__stdcall
CosKmContext::DdiCreateContext(
    IN_CONST_HANDLE                 hDevice,
    INOUT_PDXGKARG_CREATECONTEXT    pCreateContext)
{
    MW_TRACE_DDI();
    DbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_TRACE_LEVEL, "%s hDevice=%lx\n",
        __FUNCTION__, hDevice);

    CosKmContext  *pCosKmContext;

    pCosKmContext = (CosKmContext *)ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(CosKmContext), 'COSD');
    if (!pCosKmContext)
    {
        return STATUS_NO_MEMORY;
    }

    RtlZeroMemory(pCosKmContext, sizeof(CosKmContext));

    pCosKmContext->m_magic = kMagic;
    pCosKmContext->m_pDevice = (CosKmDevice *)hDevice;
    if (pCosKmContext->m_pDevice->MwProcess()) {
        InterlockedIncrement(&pCosKmContext->m_pDevice->MwProcess()->m_mwContexts);
        InterlockedIncrement(&pCosKmContext->m_pDevice->MwProcess()->m_mwMade);
    }
    pCosKmContext->m_Node = pCreateContext->NodeOrdinal;
    pCosKmContext->m_hRTContext = pCreateContext->hContext;
    pCosKmContext->m_Flags = pCreateContext->Flags;

    if (pCreateContext->PrivateDriverDataSize >= sizeof(MW_CONTEXT_DESC) && pCreateContext->pPrivateDriverData)
    {
        MW_CONTEXT_DESC desc;
        RtlCopyMemory(&desc, pCreateContext->pPrivateDriverData, sizeof(desc));
        if (desc.Magic == MW_CONTEXT_MAGIC &&
            (desc.Type == MW_CTX_COMPUTE || desc.Type == MW_CTX_TRANSFER || desc.Type == MW_CTX_RENDER) &&
            desc.StaticSize <= sizeof(desc.Static))
        {
            pCosKmContext->m_mwType = desc.Type;
            pCosKmContext->m_mwStaticSize = desc.StaticSize;
            RtlCopyMemory(pCosKmContext->m_mwStatic, desc.Static, desc.StaticSize);
        }
        static volatile LONG nCtx;
        if (InterlockedIncrement(&nCtx) <= 40)
            MwLog("MwGpuKmd: context %p: type %u, static state %u bytes\n", pCosKmContext, pCosKmContext->m_mwType,
                  pCosKmContext->m_mwStaticSize);
    }

    {
        static volatile LONG n;
        if (InterlockedIncrement(&n) <= 16)
            MwLog("MwGpuKmd: create context %p: flags %x node %u engine affinity %x, private data %u\n", pCosKmContext,
                  pCreateContext->Flags.Value, pCreateContext->NodeOrdinal, pCreateContext->EngineAffinity,
                  pCreateContext->PrivateDriverDataSize);
    }

    DXGK_CONTEXTINFO   *pContextInfo = &pCreateContext->ContextInfo;

#if COS_GPUVA_SUPPORT

    if (pCreateContext->Flags.VirtualAddressing)
    {
        pContextInfo->Caps.DriverManagesResidency = 1;

        static_assert(sizeof(COSDMABUFINFO) <= MW_SUBMIT_KMD_AREA, "MW_SUBMIT's kernel area is too small");
        pContextInfo->DmaBufferPrivateDataSize = sizeof(MW_SUBMIT);

        pContextInfo->DmaBufferSegmentSet = 1;
        pContextInfo->DmaBufferSize = COS_COMMAND_BUFFER_SIZE;
        pContextInfo->AllocationListSize = C_COS_ALLOCATION_LIST_SIZE;
        pContextInfo->PatchLocationListSize = C_COS_PATCH_LOCATION_LIST_SIZE;
    }
    else
#endif
    {
#if 1
        pContextInfo->DmaBufferSegmentSet = 0;
#else
        pContextInfo->DmaBufferSegmentSet = 1 << (COS_SEGMENT_APERTURE - 1);
#endif
        pContextInfo->DmaBufferSize = COS_COMMAND_BUFFER_SIZE;
        pContextInfo->DmaBufferPrivateDataSize = sizeof(MW_SUBMIT);

        pContextInfo->AllocationListSize = C_COS_ALLOCATION_LIST_SIZE;
        pContextInfo->PatchLocationListSize = C_COS_PATCH_LOCATION_LIST_SIZE;
    }

    pCreateContext->hContext = pCosKmContext;

    return STATUS_SUCCESS;
}

NTSTATUS
__stdcall
CosKmContext::DdiDestroyContext(
    IN_CONST_HANDLE     hContext)
{
    MW_TRACE_DDI();
    CosKmContext  *pCosKmContext = CosKmContext::Cast(hContext);

    DbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_TRACE_LEVEL, "CosKmdDestroyContext hContext=%lx\n",
        hContext);

    MwHwComputeCtxFree(pCosKmContext->m_mwHwXfer);
    pCosKmContext->m_mwHwXfer = NULL;
    if (pCosKmContext->m_mwType == MW_CTX_RENDER) MwHwRenderCtxFree(pCosKmContext->m_mwHw);
    else MwHwComputeCtxFree(pCosKmContext->m_mwHw);
    pCosKmContext->m_mwHw = NULL;
    {
        CosKmdProcess *proc = pCosKmContext->m_pDevice ? pCosKmContext->m_pDevice->MwProcess() : NULL;
        if (proc && InterlockedDecrement(&proc->m_mwContexts) == 0) MwHwProcessCleanup(proc);
    }

    pCosKmContext->~CosKmContext();

    ExFreePool(pCosKmContext);

    return STATUS_SUCCESS;
}

NTSTATUS
__stdcall
CosKmContext::DdiFormatHistoryBuffer(
    IN_CONST_HANDLE                 hContext,
    IN DXGKARG_FORMATHISTORYBUFFER* pFormatData)
{
    MW_TRACE_DDI();
    DbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_TRACE_LEVEL, "%s hContext=%lx\n", __FUNCTION__, hContext);

    pFormatData;

    return STATUS_NOT_IMPLEMENTED;
}

#if COS_GPUVA_SUPPORT

VOID
CosKmContext::SetRootPageTable(
    IN_CONST_PDXGKARG_SETROOTPAGETABLE  pSetPageTable)
{
    m_rootPageTableAddress = pSetPageTable->Address;
    m_numRootPageTableEntries = pSetPageTable->NumEntries;
    if (m_pDevice && m_pDevice->MwAdapter()) m_pDevice->MwAdapter()->MwNewRoot(m_pDevice->MwProcess(), pSetPageTable->Address);
}

#endif

