/** @file
  First jobs for the PowerVR BXM-8-256 firmware: a firmware common context with its client CCB, and a kick that
  carries a NULL command plus a fence update, as services/server/devices/rgxkicksync.c (RGXKickSyncKM) does:
  FWCommonContextAllocate (rgxfwutils.c) for the context, RGXCreateCCB / RGXCmdHelper* (rgxccb.c) for the CCB
  layout. The firmware takes the command, writes the update value to the UFO address and moves the CCB read offset.

  Included after GpuFw.c and GpuMem.c, same portable style (GPU_* macros).
  SPDX-License-Identifier: MIT
**/

#define GPU_JOB_CCB_LOG2  13u

typedef struct {
  RGXFWIF_FWCOMMONCONTEXT *Ctx;
  IMG_UINT32               CtxAddr;
  RGXFWIF_CCCB_CTL         *CcbCtl;
  IMG_UINT8                *Ccb;
  IMG_UINT32               CcbSize;
  IMG_UINT32               Woff;
  volatile IMG_UINT32      *Sync;
  IMG_UINT32               SyncAddr;
  IMG_UINT32               SyncValue;
  IMG_UINT32               OffCcb, OffCtl, OffCtx, OffSync;
} GPU_JOBCTX;

STATIC BOOLEAN
GpuJobCtxInitAt (GPU_JOBCTX *J, GPU_FW *Fw, IMG_UINT32 MemCtxAddr, RGXFWIF_DM Dm, RGXFWIF_FWCOMMONCONTEXT *Ctx,
                 IMG_UINT32 CtxAddr, IMG_UINT32 Id)
{
  IMG_UINT32 OffCtx = 0, OffCcb, OffCtl, OffSync;

  GPU_MEMSET (J, 0, sizeof (*J));
  J->CcbSize = 1u << GPU_JOB_CCB_LOG2;
  if ((OffCcb  = GpuFwAlloc (Fw, J->CcbSize, 64, (void **)&J->Ccb)) == 0 ||
      (OffCtl  = GpuFwAlloc (Fw, sizeof (RGXFWIF_CCCB_CTL), 64, (void **)&J->CcbCtl)) == 0 ||
      (Ctx == NULL && (OffCtx = GpuFwAlloc (Fw, sizeof (RGXFWIF_FWCOMMONCONTEXT), 64, (void **)&J->Ctx)) == 0) ||
      (OffSync = GpuFwAlloc (Fw, 64, 64, (void **)&J->Sync)) == 0) {
    return FALSE;
  }
  if (Ctx != NULL) {
    J->Ctx = Ctx;
  }
  J->OffCcb = OffCcb; J->OffCtl = OffCtl; J->OffCtx = OffCtx; J->OffSync = OffSync;
  J->CcbCtl->ui32WriteOffset = 0;
  J->CcbCtl->ui32ReadOffset  = 0;
  J->CcbCtl->ui32DepOffset   = 0;
  J->CcbCtl->ui32WrapMask    = J->CcbSize - 1;

  J->Ctx->eDM                       = Dm;
  J->Ctx->psCCB.ui32Addr            = GpuFwAddrUc (OffCcb);
  J->Ctx->psCCBCtl.ui32Addr         = GpuFwAddrUc (OffCtl);
#if defined(RGX_FEATURE_META_DMA)
  J->Ctx->sCCBMetaDMAAddr.psDevVirtAddr.uiAddr = GpuFwDevVa (OffCcb);
  J->Ctx->sCCBMetaDMAAddr.pbyFWAddr.ui32Addr   = J->Ctx->psCCB.ui32Addr;
#endif
  J->Ctx->psFWMemContext.ui32Addr   = MemCtxAddr;
  J->Ctx->ui32Priority              = 0;
  J->Ctx->ui32PrioritySeqNum        = 0;
  J->Ctx->ui32MaxDeadlineMS         = (Dm == RGXFWIF_DM_GEOM || Dm == RGXFWIF_DM_3D) ? 8000u :
                                      (Dm == RGXFWIF_DM_CDM ? 90000u : 30000u);
  J->Ctx->ui64RobustnessAddress     = 0;
  J->Ctx->ui32ServerCommonContextID = Id;
  J->Ctx->ui32PID                   = 4;
  J->CtxAddr  = Ctx != NULL ? CtxAddr : GpuFwAddrUc (OffCtx);
  J->SyncAddr = GpuFwAddrUc (OffSync);
  *J->Sync    = 0;
  GPU_BARRIER ();
  return TRUE;
}

STATIC BOOLEAN
GpuJobCtxFree (GPU_JOBCTX *J, GPU_FW *Fw)
{
  if (J->Ctx == NULL) {
    return TRUE;
  }
  if (!GpuFwCleanup (Fw, RGXFWIF_CLEANUP_FWCOMMONCONTEXT, J->CtxAddr)) {
    return FALSE;
  }
  GpuFwFree (Fw, J->OffCcb, J->CcbSize);
  GpuFwFree (Fw, J->OffCtl, sizeof (RGXFWIF_CCCB_CTL));
  GpuFwFree (Fw, J->OffCtx, sizeof (RGXFWIF_FWCOMMONCONTEXT));
  GpuFwFree (Fw, J->OffSync, 64);
  J->Ctx = NULL;
  return TRUE;
}

STATIC BOOLEAN
GpuJobCtxInit (GPU_JOBCTX *J, GPU_FW *Fw, IMG_UINT32 MemCtxAddr, RGXFWIF_DM Dm)
{
  return GpuJobCtxInitAt (J, Fw, MemCtxAddr, Dm, NULL, 0, 1);
}

STATIC BOOLEAN
GpuCcbWaitRoom (GPU_JOBCTX *J, IMG_UINT32 Bytes)
{
  CONST IMG_UINT32 Pad = (J->Woff + Bytes + sizeof (RGXFWIF_CCB_CMD_HEADER) > J->CcbSize) ? J->CcbSize - J->Woff : 0;
  UINT32 t;

  for (t = 0; t < 10000; t++) {
    IMG_UINT32 Used = (J->Woff - J->CcbCtl->ui32ReadOffset) & (J->CcbSize - 1u);
    if (Used + Pad + Bytes + sizeof (RGXFWIF_CCB_CMD_HEADER) < J->CcbSize) {
      return TRUE;
    }
    GPU_STALL (100);
  }
  GPU_LOG (("MwGpu: client CCB full (woff %u roff %u, %u bytes wanted)\n", J->Woff, J->CcbCtl->ui32ReadOffset, Bytes));
  return FALSE;
}

STATIC IMG_UINT8 *
GpuJobPutHeader (IMG_UINT8 *p, RGXFWIF_CCB_CMD_TYPE Type, IMG_UINT32 Size, IMG_UINT32 JobRef)
{
  RGXFWIF_CCB_CMD_HEADER *h = (RGXFWIF_CCB_CMD_HEADER *)p;
  GPU_MEMSET (h, 0, sizeof (*h));
  h->eCmdType      = Type;
  h->ui32CmdSize   = Size;
  h->ui32ExtJobRef = JobRef;
  h->ui32IntJobRef = JobRef;
  return p + sizeof (*h);
}

STATIC BOOLEAN
GpuJobKick (GPU_JOBCTX *J, GPU_FW *Fw, RGXFWIF_CCB_CMD_TYPE Type, CONST void *Payload, IMG_UINT32 Size,
            UINT32 TimeoutMs)
{
  CONST IMG_UINT32 CmdSize    = RGX_CCB_FWALLOC_ALIGN (sizeof (RGXFWIF_CCB_CMD_HEADER) + Size);
  CONST IMG_UINT32 UpdateSize = RGX_CCB_FWALLOC_ALIGN (sizeof (RGXFWIF_CCB_CMD_HEADER) + sizeof (RGXFWIF_UFO));
  IMG_UINT8 *p;
  RGXFWIF_UFO *Ufo;
  RGXFWIF_KCCB_CMD Cmd;
  IMG_UINT32 Value = ++J->SyncValue, Slot;
  UINT32 t;

  if (CmdSize + UpdateSize + sizeof (RGXFWIF_CCB_CMD_HEADER) > J->CcbSize || !GpuCcbWaitRoom (J, CmdSize + UpdateSize)) {
    return FALSE;
  }
  if (J->Woff + CmdSize + UpdateSize + sizeof (RGXFWIF_CCB_CMD_HEADER) > J->CcbSize) {
    GpuJobPutHeader (J->Ccb + J->Woff, RGXFWIF_CCB_CMD_TYPE_PADDING,
                     J->CcbSize - J->Woff - sizeof (RGXFWIF_CCB_CMD_HEADER), 0);
    J->Woff = 0;
  }
  p = J->Ccb + J->Woff;
  p = GpuJobPutHeader (p, Type, CmdSize - sizeof (RGXFWIF_CCB_CMD_HEADER), Value);
  if (Size != 0) {
    GPU_MEMSET (p, 0, CmdSize - sizeof (RGXFWIF_CCB_CMD_HEADER));
    GPU_MEMCPY (p, Payload, Size);
  }
  p += CmdSize - sizeof (RGXFWIF_CCB_CMD_HEADER);
  p = GpuJobPutHeader (p, RGXFWIF_CCB_CMD_TYPE_UPDATE, UpdateSize - sizeof (RGXFWIF_CCB_CMD_HEADER), Value);
  Ufo = (RGXFWIF_UFO *)p;
  Ufo->puiAddrUFO.ui32Addr = J->SyncAddr;
  Ufo->ui32Value           = Value;
  J->Woff = (J->Woff + CmdSize + UpdateSize) & (J->CcbSize - 1);
  GPU_BARRIER ();

  GPU_MEMSET (&Cmd, 0, sizeof (Cmd));
  Cmd.eCmdType = RGXFWIF_KCCB_CMD_KICK;
  Cmd.uCmdData.sCmdKickData.psContext.ui32Addr   = J->CtxAddr;
  Cmd.uCmdData.sCmdKickData.ui32CWoffUpdate      = J->Woff;
  Cmd.uCmdData.sCmdKickData.ui32CWrapMaskUpdate  = J->CcbSize - 1;
  if ((Slot = GpuFwSendCmd (Fw, &Cmd)) == ~0u) {
    return FALSE;
  }
  GpuFwJobKicked (J->Sync, Value);
  if (TimeoutMs == 0) {
    return TRUE;
  }
  GpuFwWaitCmd (Fw, Slot, FALSE, 500, "kick");
  for (t = 0; t < TimeoutMs * 10u && *J->Sync != Value; t++) {
    GPU_STALL (100);
  }
  GPU_LOG (("MwGpu: job %u (type %x): sync %u (wanted %u) after %u us; client CCB woff %u roff %u dep %u\n", Value,
            (IMG_UINT32)Type, *J->Sync, Value, t * 100, J->Woff, J->CcbCtl->ui32ReadOffset, J->CcbCtl->ui32DepOffset));
  return *J->Sync == Value;
}

STATIC BOOLEAN
GpuJobKickNull (GPU_JOBCTX *J, GPU_FW *Fw, UINT32 TimeoutMs)
{
  return GpuJobKick (J, Fw, RGXFWIF_CCB_CMD_TYPE_NULL, NULL, 0, TimeoutMs);
}
