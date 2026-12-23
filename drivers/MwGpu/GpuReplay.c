/** @file
  Replays a compute job captured on Android (tools/gpu/capture: pvrhook.so + vkfill, packed by mkreplay.py) on the
  PowerVR BXM-8-256: every buffer the job used goes back to its Android GPU address in a memory context of its own,
  a compute context gets the captured static state, and the captured RGXFWIF_CMD_COMPUTE is kicked on it with a
  fence update behind it. Afterwards the SLC is flushed and the output compared with what Android's GPU wrote.

  Compute context as services/server/devices/volcanic/rgxcompute.c PVRSRVRGXCreateComputeContextKM sets it up
  (RGXFWIF_FWCOMPUTECONTEXT with the CDM common context inside, a RGXFWIF_COMPUTECTX_STATE suspend buffer, static
  state copied in); kick as RGXKickCDMKM without fences; SLC flush as rgxinit.c (global flush + invalidate).

  Pack file (little endian): GPU_RP_HDR, then CheckLen expected bytes, the command, the static state (each padded
  to 8), then Count x { GPU_RP_REGION, Len bytes of data unless the region is zero- or byte-filled }.

  Included after GpuFw.c, GpuMem.c and GpuJob.c, same portable style (GPU_* macros).
  SPDX-License-Identifier: MIT
**/

#define GPU_RP_MAGIC      0x424A574Du
#define GPU_RP_VERSION    2u
#define GPU_RP_ZERO       0x1u
#define GPU_RP_FILL       0x2u
#define GPU_RP_TABLES     0x20000u

typedef struct {
  IMG_UINT32 Magic, Version, Count, CmdSize, StaticSize, CheckLen;
  IMG_UINT64 CheckVa;
  IMG_UINT32 Type, Pad;
} GPU_RP_HDR;

STATIC IMG_UINT32 GpuRpHdrSize (CONST GPU_RP_HDR *H) { return H->Version == 1 ? 32u : (IMG_UINT32)sizeof (*H); }
STATIC IMG_UINT32 GpuRpType (CONST GPU_RP_HDR *H) { return H->Version == 1 ? 1u : H->Type; }

typedef struct {
  IMG_UINT64 Va;
  IMG_UINT32 Len;
  IMG_UINT32 Flags;
} GPU_RP_REGION;

typedef struct {
  GPU_MEMCTX                Mem;
  GPU_BLOCK                 Data;
  GPU_JOBCTX                Job;
  RGXFWIF_FWCOMPUTECONTEXT  *Cmp;
} GPU_REPLAY;

STATIC IMG_UINT32 GpuRpPad8 (IMG_UINT32 n) { return (n + 7u) & ~7u; }

STATIC IMG_UINT32
GpuReplayDataSize (CONST IMG_UINT8 *Img, IMG_UINT32 Len)
{
  CONST GPU_RP_HDR *H = (CONST GPU_RP_HDR *)Img;
  IMG_UINT32 Off, Total = 0;

  if (Len < sizeof (*H) || H->Magic != GPU_RP_MAGIC || (H->Version != 1 && H->Version != 2) || H->Count == 0 ||
      H->Count > 256 || H->CmdSize == 0 || H->CmdSize > 1024 ||
      H->StaticSize > sizeof (RGXFWIF_STATIC_COMPUTECONTEXT_STATE) || H->CheckLen > 4096) {
    return 0;
  }
  if (GpuRpType (H) != 1 && GpuRpType (H) != 2) {
    return 0;
  }
  Off = GpuRpHdrSize (H) + GpuRpPad8 (H->CheckLen) + GpuRpPad8 (H->CmdSize) + GpuRpPad8 (H->StaticSize);
  for (IMG_UINT32 i = 0; i < H->Count; i++) {
    CONST GPU_RP_REGION *R = (CONST GPU_RP_REGION *)(Img + Off);
    if (Off + sizeof (*R) > Len || R->Len == 0 || (R->Len & 0xFFF) != 0 || (R->Va & 0xFFF) != 0 ||
        R->Len > 0x800000u) {
      return 0;
    }
    Off += sizeof (*R);
    if ((R->Flags & (GPU_RP_ZERO | GPU_RP_FILL)) == 0) {
      if (Off + R->Len > Len) {
        return 0;
      }
      Off += R->Len;
    }
    Total += R->Len;
  }
  return Total;
}

STATIC BOOLEAN
GpuReplaySlcFlush (GPU_FW *Fw)
{
  RGXFWIF_KCCB_CMD Cmd;
  IMG_UINT32 Slot;

  GPU_MEMSET (&Cmd, 0, sizeof (Cmd));
  Cmd.eCmdType = RGXFWIF_KCCB_CMD_SLCFLUSHINVAL;
  Cmd.uCmdData.sSLCFlushInvalData.bInval     = IMG_TRUE;
  Cmd.uCmdData.sSLCFlushInvalData.bDMContext = IMG_FALSE;
  if ((Slot = GpuFwSendCmd (Fw, &Cmd)) == ~0u) {
    return FALSE;
  }
  return GpuFwWaitCmd (Fw, Slot, FALSE, 500, NULL);
}

STATIC BOOLEAN
GpuReplayRun (GPU_REPLAY *Rp, GPU_FW *Fw, CONST IMG_UINT8 *Img, IMG_UINT32 Len, IMG_UINT32 Id)
{
  CONST GPU_RP_HDR *H = (CONST GPU_RP_HDR *)Img;
  CONST IMG_UINT8 *Expect, *Cmd, *Static;
  volatile IMG_UINT32 *Out = NULL;
  RGXFWIF_COMPUTECTX_STATE *State;
  IMG_UINT32 Off, DataOff = 0, OffCmp, OffState, Bad = 0, i;
  BOOLEAN Done;

  if (GpuReplayDataSize (Img, Len) == 0 || Rp->Data.Size < GpuReplayDataSize (Img, Len)) {
    GPU_LOG (("MwGpu: replay: bad pack or too little memory\n"));
    return FALSE;
  }
  if (GpuRpType (H) != 1) {
    GPU_LOG (("MwGpu: replay: kernel replay only does compute jobs; transfer jobs go through kmttest\n"));
    return FALSE;
  }
  Expect = Img + GpuRpHdrSize (H);
  Cmd    = Expect + GpuRpPad8 (H->CheckLen);
  Static = Cmd + GpuRpPad8 (H->CmdSize);
  Off    = (IMG_UINT32)(Static + GpuRpPad8 (H->StaticSize) - Img);

  if (!GpuMemCtxInit (&Rp->Mem, Fw)) {
    GPU_LOG (("MwGpu: replay: memory context failed\n"));
    return FALSE;
  }
  for (i = 0; i < H->Count; i++) {
    CONST GPU_RP_REGION *R = (CONST GPU_RP_REGION *)(Img + Off);
    IMG_UINT8 *Dst = Rp->Data.Va + DataOff;
    Off += sizeof (*R);
    if (R->Flags & GPU_RP_ZERO) {
      GPU_MEMSET (Dst, 0, R->Len);
    } else if (R->Flags & GPU_RP_FILL) {
      GPU_MEMSET (Dst, (R->Flags >> 8) & 0xFF, R->Len);
    } else {
      GPU_MEMCPY (Dst, Img + Off, R->Len);
      Off += R->Len;
    }
    if (!GpuMemCtxMap (&Rp->Mem, R->Va, Rp->Data.Pa + DataOff, R->Len >> 12, TRUE)) {
      GPU_LOG (("MwGpu: replay: mapping %llx failed\n", R->Va));
      return FALSE;
    }
    if (H->CheckVa >= R->Va && H->CheckVa + H->CheckLen <= R->Va + R->Len) {
      Out = (volatile IMG_UINT32 *)(Dst + (H->CheckVa - R->Va));
    }
    DataOff += R->Len;
  }
  GPU_LOG (("MwGpu: replay: %u regions, %u KiB, %u page tables\n", H->Count, DataOff >> 10, Rp->Mem.Next));

  if ((OffCmp = GpuFwAlloc (Fw, sizeof (RGXFWIF_FWCOMPUTECONTEXT), 64, (void **)&Rp->Cmp)) == 0 ||
      (OffState = GpuFwAlloc (Fw, sizeof (RGXFWIF_COMPUTECTX_STATE), 64, (void **)&State)) == 0 ||
      !GpuJobCtxInitAt (&Rp->Job, Fw, Rp->Mem.FwCtxAddr, RGXFWIF_DM_CDM, &Rp->Cmp->sCDMContext,
                        GpuFwAddrUc (OffCmp + (IMG_UINT32)offsetof (RGXFWIF_FWCOMPUTECONTEXT, sCDMContext)), Id)) {
    GPU_LOG (("MwGpu: replay: compute context failed\n"));
    return FALSE;
  }
  Rp->Cmp->sCDMContext.psContextState.ui32Addr = GpuFwAddrUc (OffState);
  GPU_MEMCPY (&Rp->Cmp->sStaticComputeContextState, Static, H->StaticSize);
  GPU_BARRIER ();
  GPU_LOG (("MwGpu: replay: compute context at %08x (%u bytes), state %08x\n", Rp->Job.CtxAddr,
            (IMG_UINT32)sizeof (RGXFWIF_FWCOMPUTECONTEXT), GpuFwAddrUc (OffState)));

  GpuFwMmuInvalidate (Fw, RGXFWIF_MMUCACHEDATA_FLAGS_PT | RGXFWIF_MMUCACHEDATA_FLAGS_PD |
                      RGXFWIF_MMUCACHEDATA_FLAGS_PC | RGXFWIF_MMUCACHEDATA_FLAGS_CTX_ALL |
                      RGXFWIF_MMUCACHEDATA_FLAGS_INTERRUPT);
  if (Out != NULL) {
    GPU_LOG (("MwGpu: replay: output before: %08x %08x %08x %08x\n", Out[0], Out[1], Out[2], Out[3]));
  }
  Done = GpuJobKick (&Rp->Job, Fw, RGXFWIF_CCB_CMD_TYPE_CDM, Cmd, H->CmdSize, 1000);
  GpuReplaySlcFlush (Fw);
  if (Out == NULL) {
    GPU_LOG (("MwGpu: replay: job %s, no output region\n", Done ? "completed" : "did NOT complete"));
    return FALSE;
  }
  for (i = 0; i < H->CheckLen / 4; i++) {
    Bad += Out[i] != ((CONST IMG_UINT32 *)Expect)[i];
  }
  GPU_LOG (("MwGpu: replay: job %s; output at %llx: %08x %08x %08x %08x; expected %08x %08x %08x %08x; %u of %u "
            "words differ\n", Done ? "completed" : "did NOT complete", H->CheckVa, Out[0], Out[1], Out[2], Out[3],
            ((CONST IMG_UINT32 *)Expect)[0], ((CONST IMG_UINT32 *)Expect)[1], ((CONST IMG_UINT32 *)Expect)[2],
            ((CONST IMG_UINT32 *)Expect)[3], Bad, H->CheckLen / 4));
  return Done && Bad == 0;
}
