/** @file
  GPU memory contexts for the PowerVR BXM-8-256 (MMU v4): the page tables one GPU address space needs and the
  firmware's view of it (RGXFWIF_FWMEMCONTEXT), as services/server/devices/rgxmem.c RGXRegisterMemoryContext and
  mmu_common.c set them up. One context per process later (WDDM); for now one test context.

  Included by MwGpu.c after GpuFw.c, same portable style (GPU_* macros).
  SPDX-License-Identifier: MIT
**/

#define GPU_MEMCTX_TABLES 0x10000u

typedef struct {
  GPU_BLOCK             Tables;
  IMG_UINT32            Next;
  RGXFWIF_FWMEMCONTEXT  *FwCtx;
  IMG_UINT32            FwCtxAddr;
} GPU_MEMCTX;

STATIC IMG_UINT64 *
GpuMemCtxTable (GPU_MEMCTX *Ctx, IMG_UINT64 Pa)
{
  return (IMG_UINT64 *)(Ctx->Tables.Va + (Pa - Ctx->Tables.Pa));
}

STATIC BOOLEAN
GpuMemCtxNewTable (GPU_MEMCTX *Ctx, IMG_UINT64 *Pa)
{
  if ((Ctx->Next + 1) * 0x1000u > Ctx->Tables.Size) {
    GPU_LOG (("MwGpu: memory context out of page tables\n"));
    return FALSE;
  }
  *Pa = Ctx->Tables.Pa + Ctx->Next * 0x1000u;
  GPU_MEMSET (Ctx->Tables.Va + Ctx->Next * 0x1000u, 0, 0x1000);
  Ctx->Next++;
  return TRUE;
}

STATIC BOOLEAN
GpuMemCtxInit (GPU_MEMCTX *Ctx, GPU_FW *Fw)
{
  IMG_UINT32 Off;

  if (Ctx->Tables.Size < 0x2000 || (Ctx->Tables.Pa & 0xFFF) != 0) {
    return FALSE;
  }
  GPU_MEMSET (Ctx->Tables.Va, 0, 0x1000);
  Ctx->Next = 1;
  if ((Off = GpuFwAlloc (Fw, sizeof (RGXFWIF_FWMEMCONTEXT), 64, (void **)&Ctx->FwCtx)) == 0) {
    return FALSE;
  }
  Ctx->FwCtxAddr = GpuFwAddrUc (Off);
  Ctx->FwCtx->sPCDevPAddr.uiAddr = Ctx->Tables.Pa;
  Ctx->FwCtx->uiPageCatBaseRegID = RGXFW_BIF_INVALID_PCREG;
  Ctx->FwCtx->ui64FBCStateIDMask = 0;
  Ctx->FwCtx->ui32FwMemCtxFlags  = 0;
  GPU_BARRIER ();
  return TRUE;
}

STATIC BOOLEAN
GpuMemCtxMap (GPU_MEMCTX *Ctx, IMG_UINT64 DevVa, IMG_UINT64 Pa, IMG_UINT32 Pages, BOOLEAN Writable)
{
  IMG_UINT32 *Pc = (IMG_UINT32 *)Ctx->Tables.Va;
  CONST IMG_UINT64 Flags = RGX_MMUCTRL_PT_DATA_VALID_EN | (Writable ? 0 : RGX_MMUCTRL_PT_DATA_READ_ONLY_EN);

  for (IMG_UINT32 i = 0; i < Pages; i++, DevVa += 0x1000, Pa += 0x1000) {
    IMG_UINT32 PcIdx = (IMG_UINT32)((DevVa & ~RGX_MMUCTRL_VADDR_PC_INDEX_CLRMSK) >> RGX_MMUCTRL_VADDR_PC_INDEX_SHIFT);
    IMG_UINT32 PdIdx = (IMG_UINT32)((DevVa & ~RGX_MMUCTRL_VADDR_PD_INDEX_CLRMSK) >> RGX_MMUCTRL_VADDR_PD_INDEX_SHIFT);
    IMG_UINT32 PtIdx = (IMG_UINT32)((DevVa & ~RGX_MMUCTRL_VADDR_PT_INDEX_CLRMSK) >> RGX_MMUCTRL_VADDR_PT_INDEX_SHIFT);
    IMG_UINT64 PdPa, PtPa, *Pd;

    if ((Pc[PcIdx] & RGX_MMUCTRL_PC_DATA_VALID_EN) == 0) {
      if (!GpuMemCtxNewTable (Ctx, &PdPa)) {
        return FALSE;
      }
      Pc[PcIdx] = (IMG_UINT32)((PdPa >> RGX_MMUCTRL_PC_DATA_PD_BASE_ALIGNSHIFT) << RGX_MMUCTRL_PC_DATA_PD_BASE_SHIFT) |
                  RGX_MMUCTRL_PC_DATA_VALID_EN;
    }
    PdPa = (IMG_UINT64)(Pc[PcIdx] >> RGX_MMUCTRL_PC_DATA_PD_BASE_SHIFT) << RGX_MMUCTRL_PC_DATA_PD_BASE_ALIGNSHIFT;
    Pd = GpuMemCtxTable (Ctx, PdPa);
    if ((Pd[PdIdx] & RGX_MMUCTRL_PD_DATA_VALID_EN) == 0) {
      if (!GpuMemCtxNewTable (Ctx, &PtPa)) {
        return FALSE;
      }
      Pd[PdIdx] = PtPa | RGX_MMUCTRL_PD_DATA_VALID_EN;
    }
    PtPa = Pd[PdIdx] & ~(IMG_UINT64)0xFFF & 0xFFFFFFFFFFull;
    GpuMemCtxTable (Ctx, PtPa)[PtIdx] = Pa | Flags;
  }
  GPU_BARRIER ();
  return TRUE;
}
