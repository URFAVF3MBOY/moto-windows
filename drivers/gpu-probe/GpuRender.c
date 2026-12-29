/* SPDX-License-Identifier: MIT */

#define GPU_PM_PAGE_SHIFT        12u
#define GPU_FL_STATE_SIZE        128u
#define GPU_FL_BASE_ALIGN        32u
#define GPU_RSTATE_SIZE          256u
#define GPU_MLIST_ENTRY_STRIDE   4u
#define GPU_NUM_PM_ADDR_SPACES   2u
#define GPU_NUM_RTDATAS          2u

typedef struct {
  IMG_UINT32 MaxPages, InitPages, GrowPages, GrowThreshold;
  IMG_UINT64 StateVa;
} GPU_FL_PARAMS;

typedef struct {
  RGXFWIF_FREELIST *Fw;
  IMG_UINT32       FwAddr;
  IMG_UINT32       Id;
  IMG_UINT32       MaxPages;
  GPU_FL_PARAMS    P;
  IMG_UINT32       Current, Ready;
  IMG_UINT32       Off;
} GPU_FREELIST;

STATIC IMG_UINT32
GpuPbPage (IMG_UINT64 Pb, IMG_UINT32 I)
{
  return (Pb >> 63) ? (IMG_UINT32)((CONST IMG_UINT64 *)(void *)Pb)[I] : (IMG_UINT32)(Pb >> GPU_PM_PAGE_SHIFT) + I;
}

STATIC IMG_UINT32
GpuFlReadyPages (CONST GPU_FL_PARAMS *P, IMG_UINT32 Pages)
{
  IMG_UINT32 Ready = ((Pages * P->GrowThreshold) / 100u) & ~((GPU_FL_BASE_ALIGN / 4u) - 1u);
  return Ready > P->GrowPages ? P->GrowPages : Ready;
}

STATIC IMG_UINT32
GpuFlPbBytes (CONST GPU_FL_PARAMS *P)
{
  BOOLEAN FirstMissing = (P->GrowPages == 0 && P->InitPages > 1);
  return (P->InitPages - (FirstMissing ? 1u : 0u)) << GPU_PM_PAGE_SHIFT;
}

STATIC BOOLEAN
GpuFlInit (GPU_FREELIST *F, GPU_FW *Fw, CONST GPU_FL_PARAMS *P, volatile IMG_UINT8 *StateCpu, IMG_UINT64 PbPa,
           IMG_UINT32 Id)
{
  CONST IMG_UINT64 BaseVa = P->StateVa + GPU_FL_STATE_SIZE;
  CONST BOOLEAN    FirstMissing = (P->GrowPages == 0 && P->InitPages > 1);
  IMG_UINT32       Ready, Current, StartPage, Off, i, n, Fl;
  volatile IMG_UINT32 *State = (volatile IMG_UINT32 *)StateCpu, *Entry;
  IMG_UINT64       FlBase;

  if (P->InitPages == 0 || P->InitPages > P->MaxPages) {
    return FALSE;
  }
  GPU_MEMSET (F, 0, sizeof (*F));
  if ((Fl = GpuFwAlloc (Fw, sizeof (RGXFWIF_FREELIST), 64, (void **)&F->Fw)) == 0) {
    return FALSE;
  }
  F->FwAddr   = GpuFwAddrUc (Fl);
  F->Off      = Fl;
  F->Id       = Id;
  F->MaxPages = P->MaxPages;

  StartPage = P->MaxPages - P->InitPages;
  Off       = GPU_FL_STATE_SIZE + ((StartPage * 4u) & ~(GPU_FL_BASE_ALIGN - 1u));
  Entry     = (volatile IMG_UINT32 *)(StateCpu + Off + (FirstMissing ? 4u : 0u));
  n         = P->InitPages - (FirstMissing ? 1u : 0u);
  for (i = 0; i < n; i++) {
    Entry[i] = GpuPbPage (PbPa, i);
  }
  Ready   = GpuFlReadyPages (P, P->InitPages);
  Current = P->InitPages - Ready;
  F->P       = *P;
  F->Current = Current;
  F->Ready   = Ready;

  FlBase = (BaseVa + ((P->MaxPages - P->InitPages + Ready) * 4ull)) & ~(IMG_UINT64)(GPU_FL_BASE_ALIGN - 1u);
  for (i = 0; i < 8; i++) {
    State[i] = 0;
  }
  State[0] = (IMG_UINT32)FlBase & ~0x1Fu;
  State[1] = (IMG_UINT32)(FlBase >> 32);
  State[2] = P->InitPages - Ready - 1u;

  F->Fw->ui32MaxPages               = P->MaxPages;
  F->Fw->ui32CurrentPages           = Current;
  F->Fw->ui32GrowPages              = P->GrowPages;
  F->Fw->bUpdatePending             = IMG_FALSE;
  F->Fw->ui32UpdateNewPages         = 0;
  F->Fw->ui32UpdateNewReadyPages    = 0;
  F->Fw->sFreeListBaseDevVAddr.uiAddr = BaseVa;
  F->Fw->ui32FreeListID             = Id;
  F->Fw->bGrowPending               = IMG_FALSE;
  F->Fw->ui32ReadyPages             = Ready;
  F->Fw->sFreeListLastGrowDevVAddr.uiAddr = 0;
  F->Fw->sFreeListStateDevVAddr.uiAddr    = P->StateVa;
  GPU_BARRIER ();
  GPU_LOG (("gpu-probe: free list %u at %08x: %u pages (%u ready) of %u, grow %u, list %llx, PB %llx\n", Id, F->FwAddr,
            Current, Ready, P->MaxPages, P->GrowPages, BaseVa, PbPa));
  return TRUE;
}

STATIC IMG_UINT32
GpuFlGrow (GPU_FREELIST *F, volatile IMG_UINT8 *Cpu, IMG_UINT64 PbPa, IMG_UINT32 Pages, IMG_UINT32 *NewPages,
           IMG_UINT32 *ReadyPages)
{
  volatile IMG_UINT32 *Entry;
  IMG_UINT32 StartPage, Off, i, Delta = 0;

  F->Current += F->Ready;
  F->Ready    = 0;
  if (Cpu != NULL && Pages != 0 && F->MaxPages - F->Current >= Pages) {
    StartPage = F->MaxPages - F->Current - Pages;
    Off       = GPU_FL_STATE_SIZE + ((StartPage * 4u) & ~(GPU_FL_BASE_ALIGN - 1u));
    Entry     = (volatile IMG_UINT32 *)(Cpu + Off);
    for (i = 0; i < Pages; i++) {
      Entry[i] = GpuPbPage (PbPa, i);
    }
    GPU_BARRIER ();
    F->Current += Pages;
    Delta = Pages;
  }
  F->Ready    = GpuFlReadyPages (&F->P, F->Current);
  F->Current -= F->Ready;
  *NewPages   = F->Current + F->Ready;
  *ReadyPages = F->Ready;
  return Delta;
}

STATIC BOOLEAN
GpuFlRebuild (GPU_FREELIST *F, volatile IMG_UINT8 *Cpu, CONST IMG_UINT64 *PbPa, IMG_UINT32 NPb)
{
  CONST BOOLEAN FirstMissing = (F->P.GrowPages == 0 && F->P.InitPages > 1);
  volatile IMG_UINT32 *State = (volatile IMG_UINT32 *)Cpu, *Entry;
  IMG_UINT32 Total = F->Current + F->Ready, Done = 0, Pages, Skip, b, i;
  IMG_UINT64 FlBase;

  if (Cpu == NULL || NPb == 0 || F->P.InitPages + (NPb - 1u) * F->P.GrowPages != Total || Total > F->MaxPages) {
    return FALSE;
  }
  for (b = 0; b < NPb; b++) {
    Pages = b == 0 ? F->P.InitPages : F->P.GrowPages;
    Skip  = (b == 0 && FirstMissing) ? 1u : 0u;
    Entry = (volatile IMG_UINT32 *)(Cpu + GPU_FL_STATE_SIZE +
                                    (((F->MaxPages - Done - Pages) * 4u) & ~(GPU_FL_BASE_ALIGN - 1u))) + Skip;
    for (i = 0; i < Pages - Skip; i++) {
      Entry[i] = GpuPbPage (PbPa[b], i);
    }
    Done += Pages;
  }
  FlBase = (F->P.StateVa + GPU_FL_STATE_SIZE + (F->MaxPages - F->Current) * 4ull) & ~(IMG_UINT64)(GPU_FL_BASE_ALIGN - 1u);
  for (i = 0; i < 8; i++) {
    State[i] = 0;
  }
  State[0] = (IMG_UINT32)FlBase & ~0x1Fu;
  State[1] = (IMG_UINT32)(FlBase >> 32);
  State[2] = F->Current - 1u;
  F->Fw->bUpdatePending                   = IMG_FALSE;
  F->Fw->ui32UpdateNewPages               = 0;
  F->Fw->ui32UpdateNewReadyPages          = 0;
  F->Fw->sFreeListLastGrowDevVAddr.uiAddr = 0;
  GPU_BARRIER ();
  return TRUE;
}

typedef struct {
  IMG_UINT64 TailPtrsVa, VHeapTableVa, PPPMultiSampleCtl, MListsVa, PMStatesVa, PMSecureStatesVa;
  IMG_UINT32 ISPMergeLowerX, ISPMergeLowerY, ISPMergeScaleX, ISPMergeScaleY, ISPMergeUpperX, ISPMergeUpperY;
  IMG_UINT32 PPPScreen, RgnStride, TEAA, TEMTILE1, TEMTILE2, TEScreen, TPCSize, TPCStride, MaxRTs;
} GPU_HWRT_PARAMS;

STATIC IMG_UINT32
GpuMListSize (IMG_UINT32 LocalMaxPages, IMG_UINT32 GlobalMaxPages)
{
  IMG_UINT32 Pt = (LocalMaxPages + GlobalMaxPages) / RGX_MMUCTRL_ENTRIES_PT_VALUE, Pd, Pc;
  if (Pt == 0) Pt = 1;
  Pd = Pt / RGX_MMUCTRL_ENTRIES_PD_VALUE;
  if (Pd == 0) Pd = 1;
  Pc = Pd / RGX_MMUCTRL_ENTRIES_PC_VALUE;
  if (Pc == 0) Pc = 1;
  return ((Pc + Pd + Pt) * GPU_NUM_PM_ADDR_SPACES * GPU_MLIST_ENTRY_STRIDE + 0xFFFu) & ~0xFFFu;
}

STATIC BOOLEAN
GpuHwrtInit (GPU_FW *Fw, CONST GPU_HWRT_PARAMS *P, volatile IMG_UINT8 *PMStatesCpu, CONST GPU_FREELIST *Local,
             CONST GPU_FREELIST *Global, IMG_UINT32 FwAddr[GPU_NUM_RTDATAS], IMG_UINT32 Off3[1 + GPU_NUM_RTDATAS])
{
  RGXFWIF_HWRTDATA_COMMON *Common;
  RGXFWIF_HWRTDATA *D;
  IMG_UINT32 OffCommon, Off, MList = GpuMListSize (Local->MaxPages, Global->MaxPages), r, i;

  if ((OffCommon = GpuFwAlloc (Fw, sizeof (RGXFWIF_HWRTDATA_COMMON), 64, (void **)&Common)) == 0) {
    return FALSE;
  }
  Common->bTACachesNeedZeroing = IMG_FALSE;
  Off3[0] = OffCommon;
  for (r = 0; r < GPU_NUM_RTDATAS; r++) {
    volatile IMG_UINT32 *S = (volatile IMG_UINT32 *)(PMStatesCpu + r * GPU_RSTATE_SIZE);
    IMG_UINT64 ML = P->MListsVa + (IMG_UINT64)r * MList;
    for (i = 0; i < GPU_RSTATE_SIZE / 4u; i++) {
      S[i] = 0;
    }
    S[2] = (IMG_UINT32)ML & 0xFFFFFFF0u;
    S[3] = (IMG_UINT32)(ML >> 32);
    S[6] = (IMG_UINT32)P->VHeapTableVa & 0xFFFFFFF0u;
    S[7] = (IMG_UINT32)(P->VHeapTableVa >> 32);

    if ((Off = GpuFwAlloc (Fw, sizeof (RGXFWIF_HWRTDATA), 64, (void **)&D)) == 0) {
      return FALSE;
    }
    D->sHWRTDataCommonFwAddr.ui32Addr           = GpuFwAddrUc (OffCommon);
    D->eState                                   = RGXFWIF_RTDATA_STATE_NONE;
    D->sPMSecureRenderStateDevVAddr.uiAddr      = P->PMSecureStatesVa + r * GPU_RSTATE_SIZE;
    D->sPMRenderStateDevVAddr.uiAddr            = P->PMStatesVa + r * GPU_RSTATE_SIZE;
    D->ui32ScreenPixelMax                       = P->PPPScreen;
    D->ui64PPPMultiSampleCtl                    = P->PPPMultiSampleCtl;
    D->ui32TEStride                             = P->TPCStride;
    D->sTailPtrsDevVAddr.uiAddr                 = P->TailPtrsVa;
    D->ui32TPCSize                              = P->TPCSize;
    D->ui32TEScreen                             = P->TEScreen;
    D->ui32TEAA                                 = P->TEAA;
    D->ui32TEMTILE1                             = P->TEMTILE1;
    D->ui32TEMTILE2                             = P->TEMTILE2;
    D->ui32RgnStride                            = P->RgnStride;
    D->ui32ISPMergeLowerX                       = P->ISPMergeLowerX;
    D->ui32ISPMergeLowerY                       = P->ISPMergeLowerY;
    D->ui32ISPMergeUpperX                       = P->ISPMergeUpperX;
    D->ui32ISPMergeUpperY                       = P->ISPMergeUpperY;
    D->ui32ISPMergeScaleX                       = P->ISPMergeScaleX;
    D->ui32ISPMergeScaleY                       = P->ISPMergeScaleY;
    D->sRTACtl.ui32MaxRTs                       = P->MaxRTs;
    D->apsFreeLists[RGXFW_LOCAL_FREELIST].ui32Addr  = Local->FwAddr;
    D->apsFreeLists[RGXFW_GLOBAL_FREELIST].ui32Addr = Global->FwAddr;
    D->bRenderStateNeedsReset                   = IMG_FALSE;
    FwAddr[r] = GpuFwAddrUc (Off);
    Off3[1 + r] = Off;
  }
  GPU_BARRIER ();
  GPU_LOG (("gpu-probe: HWRT data %08x / %08x (common %08x), M-list %x bytes each, PM states %llx\n", FwAddr[0], FwAddr[1],
            GpuFwAddrUc (OffCommon), MList, P->PMStatesVa));
  return TRUE;
}

STATIC BOOLEAN
GpuHwrtFree (GPU_FW *Fw, CONST IMG_UINT32 FwAddr[GPU_NUM_RTDATAS], CONST IMG_UINT32 Off3[1 + GPU_NUM_RTDATAS])
{
  for (IMG_UINT32 r = 0; r < GPU_NUM_RTDATAS; r++) {
    if (FwAddr[r] != 0 && !GpuFwCleanup (Fw, RGXFWIF_CLEANUP_HWRTDATA, FwAddr[r])) {
      return FALSE;
    }
  }
  for (IMG_UINT32 r = 0; r < GPU_NUM_RTDATAS; r++) {
    GpuFwFree (Fw, Off3[1 + r], sizeof (RGXFWIF_HWRTDATA));
  }
  GpuFwFree (Fw, Off3[0], sizeof (RGXFWIF_HWRTDATA_COMMON));
  return TRUE;
}

STATIC BOOLEAN
GpuFlFree (GPU_FREELIST *F, GPU_FW *Fw)
{
  if (F->Fw == NULL || !GpuFwCleanup (Fw, RGXFWIF_CLEANUP_FREELIST, F->FwAddr)) {
    return FALSE;
  }
  GpuFwFree (Fw, F->Off, sizeof (RGXFWIF_FREELIST));
  F->Fw = NULL;
  return TRUE;
}

typedef struct {
  RGXFWIF_FWRENDERCONTEXT *Fw;
  GPU_JOBCTX              Ta, D3;
  IMG_UINT32              Off, OffTaState, Off3DState, Size3DState;
} GPU_RENDERCTX;

STATIC BOOLEAN
GpuRenderCtxInit (GPU_RENDERCTX *R, GPU_FW *Fw, IMG_UINT32 MemCtxAddr, CONST void *Static, IMG_UINT32 StaticSize,
                  IMG_UINT32 Id)
{
  IMG_UINT32 Off, OffTaState, Off3DState;
  CONST IMG_UINT32 Size3D = sizeof (RGXFWIF_3DCTX_STATE) + (RGXFWIF_IPP_RESUME_REG_COUNT + RGX_FEATURE_NUM_SPU *
                            RGX_FEATURE_NUM_ISP_PER_SPU * RGXFWIF_PIPE_COUNT_PER_ISP) * sizeof (IMG_UINT64);

  if (StaticSize > sizeof (RGXFWIF_STATIC_RENDERCONTEXT_STATE) ||
      (Off = GpuFwAlloc (Fw, sizeof (RGXFWIF_FWRENDERCONTEXT), 64, (void **)&R->Fw)) == 0 ||
      (OffTaState = GpuFwAlloc (Fw, sizeof (RGXFWIF_TACTX_STATE), 64, NULL)) == 0 ||
      (Off3DState = GpuFwAlloc (Fw, Size3D, 64, NULL)) == 0 ||
      !GpuJobCtxInitAt (&R->D3, Fw, MemCtxAddr, RGXFWIF_DM_3D, &R->Fw->s3DContext,
                        GpuFwAddrUc (Off + (IMG_UINT32)offsetof (RGXFWIF_FWRENDERCONTEXT, s3DContext)), Id) ||
      !GpuJobCtxInitAt (&R->Ta, Fw, MemCtxAddr, RGXFWIF_DM_GEOM, &R->Fw->sTAContext,
                        GpuFwAddrUc (Off + (IMG_UINT32)offsetof (RGXFWIF_FWRENDERCONTEXT, sTAContext)), Id + 1u)) {
    return FALSE;
  }
  R->Off = Off; R->OffTaState = OffTaState; R->Off3DState = Off3DState; R->Size3DState = Size3D;
  R->Fw->sTAContext.psContextState.ui32Addr = GpuFwAddrUc (OffTaState);
  R->Fw->s3DContext.psContextState.ui32Addr = GpuFwAddrUc (Off3DState);
  GPU_MEMCPY (&R->Fw->sStaticRenderContextState, Static, StaticSize);
  GPU_BARRIER ();
  return TRUE;
}

STATIC BOOLEAN
GpuRenderCtxFree (GPU_RENDERCTX *R, GPU_FW *Fw)
{
  if (R->Fw == NULL) {
    return TRUE;
  }
  if (!GpuJobCtxFree (&R->Ta, Fw) || !GpuJobCtxFree (&R->D3, Fw)) {
    return FALSE;
  }
  GpuFwFree (Fw, R->OffTaState, sizeof (RGXFWIF_TACTX_STATE));
  GpuFwFree (Fw, R->Off3DState, R->Size3DState);
  GpuFwFree (Fw, R->Off, sizeof (RGXFWIF_FWRENDERCONTEXT));
  R->Fw = NULL;
  return TRUE;
}

STATIC BOOLEAN
GpuCcbPut (GPU_JOBCTX *J, RGXFWIF_CCB_CMD_TYPE Type, CONST void *Payload, IMG_UINT32 Size, IMG_UINT32 JobRef)
{
  CONST IMG_UINT32 CmdSize = RGX_CCB_FWALLOC_ALIGN (sizeof (RGXFWIF_CCB_CMD_HEADER) + Size);
  IMG_UINT8 *p;

  if (CmdSize + sizeof (RGXFWIF_CCB_CMD_HEADER) > J->CcbSize || !GpuCcbWaitRoom (J, CmdSize)) {
    return FALSE;
  }
  if (J->Woff + CmdSize + sizeof (RGXFWIF_CCB_CMD_HEADER) > J->CcbSize) {
    GpuJobPutHeader (J->Ccb + J->Woff, RGXFWIF_CCB_CMD_TYPE_PADDING,
                     J->CcbSize - J->Woff - sizeof (RGXFWIF_CCB_CMD_HEADER), 0);
    J->Woff = 0;
  }
  p = GpuJobPutHeader (J->Ccb + J->Woff, Type, CmdSize - sizeof (RGXFWIF_CCB_CMD_HEADER), JobRef);
  GPU_MEMSET (p, 0, CmdSize - sizeof (RGXFWIF_CCB_CMD_HEADER));
  if (Size != 0) {
    GPU_MEMCPY (p, Payload, Size);
  }
  J->Woff = (J->Woff + CmdSize) & (J->CcbSize - 1u);
  return TRUE;
}

STATIC BOOLEAN
GpuJobFence (GPU_JOBCTX *J, GPU_JOBCTX *A, GPU_JOBCTX *B)
{
  RGXFWIF_UFO U[2];
  IMG_UINT32  n = 0;

  if (A != NULL && (INT32)(*A->Sync - A->SyncValue) < 0) {
    U[n].puiAddrUFO.ui32Addr = A->SyncAddr;
    U[n++].ui32Value         = A->SyncValue;
  }
  if (B != NULL && (INT32)(*B->Sync - B->SyncValue) < 0) {
    U[n].puiAddrUFO.ui32Addr = B->SyncAddr;
    U[n++].ui32Value         = B->SyncValue;
  }
  return n == 0 || GpuCcbPut (J, RGXFWIF_CCB_CMD_TYPE_FENCE, U, n * sizeof (U[0]), J->SyncValue + 1u);
}

STATIC VOID
GpuPatchShared (IMG_UINT8 *Cmd, IMG_UINT32 Size, IMG_UINT32 HwrtAddr)
{
  CMDTA3D_SHARED *S = (CMDTA3D_SHARED *)Cmd;
  if (Size >= sizeof (*S)) {
    S->sHWRTData.ui32Addr = HwrtAddr;
    for (IMG_UINT32 i = 0; i < RGXFWIF_PRBUFFER_MAXSUPPORTED; i++) {
      S->asPRBuffer[i].ui32Addr = 0;
    }
  }
}

STATIC BOOLEAN
GpuRenderKick (GPU_RENDERCTX *R, GPU_FW *Fw, IMG_UINT32 HwrtAddr, IMG_UINT8 *Ta, IMG_UINT32 TaSize, IMG_UINT8 *D3,
               IMG_UINT32 D3Size, IMG_UINT8 *Pr, IMG_UINT32 PrSize, UINT32 TimeoutMs)
{
  RGXFWIF_UFO PrUfo, Upd;
  RGXFWIF_KCCB_CMD Cmd;
  IMG_UINT32 Value = ++R->D3.SyncValue, Slot;
  UINT32 t;

  GpuPatchShared (Ta, TaSize, HwrtAddr);
  GpuPatchShared (D3, D3Size, HwrtAddr);
  if (Pr != NULL) {
    GpuPatchShared (Pr, PrSize, HwrtAddr);
  }
  PrUfo.puiAddrUFO.ui32Addr = R->Ta.SyncAddr;
  PrUfo.ui32Value           = Value;
  R->Ta.SyncValue           = Value;
  Upd.puiAddrUFO.ui32Addr   = R->D3.SyncAddr;
  Upd.ui32Value             = Value;

  if (!GpuCcbPut (&R->Ta, RGXFWIF_CCB_CMD_TYPE_GEOM, Ta, TaSize, Value) ||
      !GpuCcbPut (&R->Ta, RGXFWIF_CCB_CMD_TYPE_UPDATE, &PrUfo, sizeof (PrUfo), Value) ||
      !GpuCcbPut (&R->D3, RGXFWIF_CCB_CMD_TYPE_FENCE_PR, &PrUfo, sizeof (PrUfo), Value) ||
      !GpuCcbPut (&R->D3, RGXFWIF_CCB_CMD_TYPE_3D_PR, Pr != NULL ? Pr : D3, Pr != NULL ? PrSize : D3Size, Value) ||
      !GpuCcbPut (&R->D3, RGXFWIF_CCB_CMD_TYPE_3D, D3, D3Size, Value) ||
      !GpuCcbPut (&R->D3, RGXFWIF_CCB_CMD_TYPE_UPDATE, &Upd, sizeof (Upd), Value)) {
    GPU_LOG (("gpu-probe: render kick: commands don't fit the CCBs\n"));
    return FALSE;
  }
  GPU_BARRIER ();

  GPU_MEMSET (&Cmd, 0, sizeof (Cmd));
  Cmd.eCmdType = RGXFWIF_KCCB_CMD_COMBINED_TA_3D_KICK;
  Cmd.uCmdData.sCombinedTA3DCmdKickData.sTACmdKickData.psContext.ui32Addr  = R->Ta.CtxAddr;
  Cmd.uCmdData.sCombinedTA3DCmdKickData.sTACmdKickData.ui32CWoffUpdate     = R->Ta.Woff;
  Cmd.uCmdData.sCombinedTA3DCmdKickData.sTACmdKickData.ui32CWrapMaskUpdate = R->Ta.CcbSize - 1u;
  Cmd.uCmdData.sCombinedTA3DCmdKickData.s3DCmdKickData.psContext.ui32Addr  = R->D3.CtxAddr;
  Cmd.uCmdData.sCombinedTA3DCmdKickData.s3DCmdKickData.ui32CWoffUpdate     = R->D3.Woff;
  Cmd.uCmdData.sCombinedTA3DCmdKickData.s3DCmdKickData.ui32CWrapMaskUpdate = R->D3.CcbSize - 1u;
  if ((Slot = GpuFwSendCmd (Fw, &Cmd)) == ~0u) {
    return FALSE;
  }
  GpuFwJobKicked (R->D3.Sync, Value);
  if (TimeoutMs == 0) {
    return TRUE;
  }
  GpuFwWaitCmd (Fw, Slot, FALSE, 500, "render kick");
  for (t = 0; t < TimeoutMs * 10u && *R->D3.Sync != Value; t++) {
    GPU_STALL (100);
  }
  GPU_LOG (("gpu-probe: render %u: TA sync %u, 3D sync %u (wanted %u) after %u us; TA CCB roff %u/%u, 3D CCB roff %u/%u\n",
            Value, *R->Ta.Sync, *R->D3.Sync, Value, t * 100, R->Ta.CcbCtl->ui32ReadOffset, R->Ta.Woff,
            R->D3.CcbCtl->ui32ReadOffset, R->D3.Woff));
  return *R->D3.Sync == Value;
}
