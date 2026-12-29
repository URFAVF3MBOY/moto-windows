// SPDX-License-Identifier: MIT
#include "CosKmd.h"
#include "MwLog.h"
#include "CosKmdAdapter.h"
#include "CosKmdAllocation.h"
#include "CosKmdContext.h"
#include "MwUapi.h"
#include "MwPresent.h"

#define MW_KEEP 128u
static struct { HANDLE Context; ULONG Id; MW_PRESENT_OP Op; } s_keep[MW_KEEP];
static KSPIN_LOCK s_keepLock;
static ULONG s_keepNext;

extern "C" bool MwPresentTake(HANDLE hContext, MW_PRESENT_OP *op)
{
    const ULONG id = op->Id;
    bool ok = false;
    KIRQL irql;
    KeAcquireSpinLock(&s_keepLock, &irql);
    if (id && hContext && s_keep[id % MW_KEEP].Id == id && s_keep[id % MW_KEEP].Context == hContext) {
        *op = s_keep[id % MW_KEEP].Op;
        s_keep[id % MW_KEEP].Id = 0;
        ok = true;
    }
    KeReleaseSpinLock(&s_keepLock, irql);
    return ok;
}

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
    if (MwDisplayActive() && pPresent->Flags.Flip) {
        CosKmContext *c = (CosKmContext *)hContext;
        HANDLE h = !c || !pPresent->pAllocationList ? NULL
                 : c->GetFlags().VirtualAddressing ? pPresent->pAllocationInfo[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation
                                                   : pPresent->pAllocationList[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation;
        MwDisplayFlipPresented(h ? ((CosKmdDeviceAllocation *)h)->m_pCosKmdAllocation : NULL);
        return STATUS_SUCCESS;
    }

    static volatile LONG s_n;
    LONG n = InterlockedIncrement(&s_n);
    if (!pPresent->Flags.Blt && !pPresent->Flags.ColorFill) {
        if (n <= 8) MwLog("gpu: present flags %x: not supported\n", pPresent->Flags.Value);
        return STATUS_NOT_SUPPORTED;
    }
    if (!pPresent->pDmaBufferPrivateData || pPresent->DmaBufferPrivateDataSize < sizeof(MW_SUBMIT) ||
        !pPresent->pDmaBuffer || pPresent->DmaSize < sizeof(ULONG)) {
        if (n <= 8) MwLog("gpu: present: private data %u, DMA buffer %u bytes: too small\n",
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
    HANDLE hs = NULL, hd = NULL;
    CosKmContext *ctx = (CosKmContext *)hContext;
    const bool va = ctx && ctx->GetFlags().VirtualAddressing;
    if (pPresent->pAllocationList) {
        hs = va ? pPresent->pAllocationInfo[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation
                : pPresent->pAllocationList[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation;
        hd = va ? pPresent->pAllocationInfo[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation
                : pPresent->pAllocationList[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation;
    }
    CosKmdDeviceAllocation *s = (CosKmdDeviceAllocation *)hs, *d = (CosKmdDeviceAllocation *)hd;
    op->Src = s ? s->m_pCosKmdAllocation : NULL;
    op->Dst = d ? d->m_pCosKmdAllocation : NULL;
    if (va && pPresent->pAllocationInfo) {
        op->Context = hContext;
        op->SrcVa = pPresent->pAllocationInfo[DXGK_PRESENT_SOURCE_INDEX].AllocationVirtualAddress;
        op->DstVa = pPresent->pAllocationInfo[DXGK_PRESENT_DESTINATION_INDEX].AllocationVirtualAddress;
    }
    op->SrcRect = pPresent->SrcRect;
    op->DstRect = pPresent->DstRect;
    UINT first = pPresent->MultipassOffset, left = pPresent->SubRectCnt > first ? pPresent->SubRectCnt - first : 0;
    op->NumRects = min(left, MW_PRESENT_MAX_RECTS);
    for (UINT i = 0; i < op->NumRects; i++) op->Rects[i] = pPresent->pDstSubRects[first + i];
    if (ctx && !ctx->MwKernelContext()) {
        KIRQL irql;
        KeAcquireSpinLock(&s_keepLock, &irql);
        if (!++s_keepNext) ++s_keepNext;
        op->Id = s_keepNext;
        s_keep[op->Id % MW_KEEP].Op = *op;
        s_keep[op->Id % MW_KEEP].Context = hContext;
        s_keep[op->Id % MW_KEEP].Id = op->Id;
        KeReleaseSpinLock(&s_keepLock, irql);
    }
    sub->Magic = MW_PRESENT_MAGIC;
    sub->CmdSize = sizeof(*op);
    *(ULONG *)pPresent->pDmaBuffer = MW_PRESENT_MAGIC;
    pPresent->pDmaBuffer = (PUCHAR)pPresent->pDmaBuffer + sizeof(ULONG);
    if (n <= 8 || (n % 500) == 0)
        MwLog("gpu: present %d: %s %ux%u -> %ux%u, %u rects from %u of %u, src %p dst %p (va %d)\n", n,
              op->Fill ? "fill" : "blt", op->SrcRect.right - op->SrcRect.left, op->SrcRect.bottom - op->SrcRect.top,
              op->DstRect.right - op->DstRect.left, op->DstRect.bottom - op->DstRect.top, op->NumRects, first,
              pPresent->SubRectCnt, op->Src, op->Dst, va);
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
