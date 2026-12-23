// MwGpuKmd: render DDIs dxgkrnl requires from a render (non compute-only) adapter even in GPU VA mode, where it
// never calls them (ADAPTER_RENDER::CreateRenderCore: "Miniport did not provide required DDIs"). The sample has
// them only for its physical-address mode. SPDX-License-Identifier: MIT
#include "CosKmd.h"
#include "MwLog.h"
#include "CosKmdAdapter.h"
#include "CosKmdAllocation.h"
#include "MwUapi.h"
#include "MwPresent.h"

extern "C" {

NTSTATUS APIENTRY MwDdiPatch(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_PATCH pPatch)
{
    UNREFERENCED_PARAMETER(hAdapter); UNREFERENCED_PARAMETER(pPatch);
    MW_TRACE_DDI();
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiQueryCurrentFence(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_QUERYCURRENTFENCE pFence)
{
    UNREFERENCED_PARAMETER(hAdapter);
    MW_TRACE_DDI();
    pFence->CurrentFence = 0;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiAcquireSwizzlingRange(IN_CONST_HANDLE hAdapter, INOUT_PDXGKARG_ACQUIRESWIZZLINGRANGE p)
{
    UNREFERENCED_PARAMETER(hAdapter); UNREFERENCED_PARAMETER(p);
    MW_TRACE_DDI();
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS APIENTRY MwDdiReleaseSwizzlingRange(IN_CONST_HANDLE hAdapter, IN_CONST_PDXGKARG_RELEASESWIZZLINGRANGE p)
{
    UNREFERENCED_PARAMETER(hAdapter); UNREFERENCED_PARAMETER(p);
    MW_TRACE_DDI();
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiPresent(IN_CONST_HANDLE hContext, INOUT_PDXGKARG_PRESENT pPresent)
{
    UNREFERENCED_PARAMETER(hContext);
    MW_TRACE_DDI();
    if (MwDisplayActive() && pPresent->Flags.Flip) return STATUS_SUCCESS;

    static volatile LONG s_n;
    LONG n = InterlockedIncrement(&s_n);
    if (!pPresent->Flags.Blt && !pPresent->Flags.ColorFill) {
        if (n <= 8) MwLog("MwGpuKmd: present flags %x: not supported\n", pPresent->Flags.Value);
        return STATUS_NOT_SUPPORTED;
    }
    if (!pPresent->pDmaBufferPrivateData || pPresent->DmaBufferPrivateDataSize < sizeof(MW_SUBMIT) ||
        !pPresent->pDmaBuffer || pPresent->DmaSize < sizeof(ULONG)) {
        if (n <= 8) MwLog("MwGpuKmd: present: private data %u, DMA buffer %u bytes: too small\n",
                          pPresent->DmaBufferPrivateDataSize, pPresent->DmaSize);
        return STATUS_INVALID_PARAMETER;
    }
    MW_SUBMIT *sub = (MW_SUBMIT *)pPresent->pDmaBufferPrivateData;
    COSDMABUFINFO *info = (COSDMABUFINFO *)sub;
    RtlZeroMemory(info, sizeof(*info));
    info->m_mwContext = hContext;
    MW_PRESENT_OP *op = (MW_PRESENT_OP *)sub->Cmd;
    static_assert(sizeof(MW_PRESENT_OP) <= MW_JOB_MAX_CMD, "MW_PRESENT_OP does not fit");
    RtlZeroMemory(op, sizeof(*op));
    op->Fill = pPresent->Flags.ColorFill ? 1 : 0;
    op->Color = pPresent->Color;
    CosKmdDeviceAllocation *s = pPresent->pAllocationList ?
        (CosKmdDeviceAllocation *)pPresent->pAllocationList[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation : NULL;
    CosKmdDeviceAllocation *d = pPresent->pAllocationList ?
        (CosKmdDeviceAllocation *)pPresent->pAllocationList[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation : NULL;
    op->Src = s ? s->m_pCosKmdAllocation : NULL;
    op->Dst = d ? d->m_pCosKmdAllocation : NULL;
    op->SrcRect = pPresent->SrcRect;
    op->DstRect = pPresent->DstRect;
    UINT first = pPresent->MultipassOffset, left = pPresent->SubRectCnt > first ? pPresent->SubRectCnt - first : 0;
    op->NumRects = min(left, MW_PRESENT_MAX_RECTS);
    for (UINT i = 0; i < op->NumRects; i++) op->Rects[i] = pPresent->pDstSubRects[first + i];
    sub->Magic = MW_PRESENT_MAGIC;
    sub->CmdSize = sizeof(*op);
    *(ULONG *)pPresent->pDmaBuffer = MW_PRESENT_MAGIC;
    pPresent->pDmaBuffer = (PUCHAR)pPresent->pDmaBuffer + sizeof(ULONG);
    if (n <= 8 || (n % 500) == 0)
        MwLog("MwGpuKmd: present %d: %s %ux%u -> %ux%u, %u rects from %u of %u, src %p dst %p\n", n,
              op->Fill ? "fill" : "blt", op->SrcRect.right - op->SrcRect.left, op->SrcRect.bottom - op->SrcRect.top,
              op->DstRect.right - op->DstRect.left, op->DstRect.bottom - op->DstRect.top, op->NumRects, first,
              pPresent->SubRectCnt, op->Src, op->Dst);
    if (left > MW_PRESENT_MAX_RECTS) {
        pPresent->MultipassOffset = first + MW_PRESENT_MAX_RECTS;
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY MwDdiControlInterrupt(IN_CONST_HANDLE hAdapter, IN_CONST_DXGK_INTERRUPT_TYPE Type, IN_BOOLEAN Enable)
{
    UNREFERENCED_PARAMETER(hAdapter);
    MW_TRACE_DDI();
    if (Type == DXGK_INTERRUPT_CRTC_VSYNC) MwDisplayVsync(Enable != FALSE);
    return STATUS_SUCCESS;
}

}
