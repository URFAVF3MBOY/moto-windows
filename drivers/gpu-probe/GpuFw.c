/* SPDX-License-Identifier: MIT */

#ifndef __KERNEL__
#define __KERNEL__
#endif
#include "mw_gpu_config.h"
#include "img_types.h"
#include "img_defs.h"
#include "rgx_fwif_km.h"
#include "rgx_fwif_hwperf.h"
#include "rgx_fwif_alignchecks.h"
#include "rgx_meta.h"
#include "rgx_fw_info.h"
#include "rgx_heap_firmware.h"
#include "rgxdefs_km.h"
#define IMG_EXPLICIT_INCLUDE_HWDEFS
#include "rgx_cr_defs_km.h"
#undef IMG_EXPLICIT_INCLUDE_HWDEFS
#include "rgxmmudefs_km.h"

#define GPU_FW_MAIN_SIZE    0x200000u
#define GPU_FW_CFG_SIZE     RGX_FIRMWARE_CONFIG_HEAP_SIZE
#define GPU_FW_CFG_OFFSET   (RGX_FIRMWARE_RAW_HEAP_SIZE - RGX_FIRMWARE_CONFIG_HEAP_SIZE)
#define GPU_FW_PT_SIZE      0x5000u
#define GPU_FW_CFG_OFFSET2  (2 * RGX_FIRMWARE_RAW_HEAP_SIZE - RGX_FIRMWARE_CONFIG_HEAP_SIZE)
#define GPU_FW_HEAP_BASE    RGX_FIRMWARE_RAW_HEAP_BASE
#define GPU_FW_MAX_LAYOUT   8
STATIC struct { volatile IMG_UINT32 *Sync; UINT32 Val; } mGpuFwJobs[64];
STATIC UINT32 mGpuFwNJobs = 0;
#define GPU_FW_COREMEM_SIZE (RGX_FEATURE_META_COREMEM_SIZE * 1024u)

#define GPU_FW_CLOCK_HZ     390000000u
#define GPU_FW_APM_MS       3u

typedef struct {
  IMG_UINT8   *Va;
  IMG_UINT64  Pa;
  IMG_UINT32  Size;
} GPU_BLOCK;

typedef struct {
  GPU_BLOCK               Main, Cfg, Pt;
  IMG_UINT32              Next;
  IMG_UINT32              FreeOff[512], FreeLen[512], NFree;
  IMG_UINT32              HoldOff[2048], HoldLen[2048], NHold, HoldNext, HoldBytes, Early;
  RGX_FW_LAYOUT_ENTRY     Layout[GPU_FW_MAX_LAYOUT];
  IMG_UINT32              NumLayout;
  IMG_UINT32              Off[4];
  IMG_UINT32              Size[4];
  IMG_UINT32              BootConfWords;
  RGXFWIF_CONNECTION_CTL  *Conn;
  RGXFWIF_OSINIT          *OsInit;
  RGXFWIF_SYSINIT         *SysInit;
  RGXFWIF_SYSDATA         *SysData;
  RGXFWIF_OSDATA          *OsData;
  RGXFWIF_RUNTIME_CFG     *RuntimeCfg;
  RGXFWIF_TRACEBUF        *TraceBuf;
  RGXFWIF_CCB_CTL         *KccbCtl, *FwccbCtl;
  IMG_UINT8               *Kccb, *Fwccb;
  volatile IMG_UINT32     *KccbRtn;
  volatile IMG_UINT32     *PowSync;
  volatile IMG_UINT32     *MmuSync;
  IMG_UINT32              MmuSyncAddr, MmuSyncNext;
  IMG_UINT32              FwccbMsgs;
  RGXFWIF_HWRINFOBUF      *HwrInfo;
  volatile IMG_UINT32     *Trace[RGXFW_THREAD_NUM];
  volatile BOOLEAN        Dead;
} GPU_FW;

#define GPU_FW_TRACE_DWORDS 32768u
#define GPU_FW_TRACE_GROUPS (RGXFWIF_LOG_TYPE_TRACE | RGXFWIF_LOG_TYPE_GROUP_MAIN | RGXFWIF_LOG_TYPE_GROUP_MTS | \
                             RGXFWIF_LOG_TYPE_GROUP_POW | RGXFWIF_LOG_TYPE_GROUP_HWR | RGXFWIF_LOG_TYPE_GROUP_BIF | \
                             RGXFWIF_LOG_TYPE_GROUP_MISC | RGXFWIF_LOG_TYPE_GROUP_CSW | RGXFWIF_LOG_TYPE_GROUP_CLEANUP)
#ifndef GPU_FW_TRACE_START
#define GPU_FW_TRACE_START GPU_FW_TRACE_GROUPS
#endif

enum { GPU_FW_CODE, GPU_FW_DATA, GPU_FW_CMCODE, GPU_FW_CMDATA };

STATIC IMG_UINT64 GpuFwDevVa (IMG_UINT32 Off) { return GPU_FW_HEAP_BASE + Off; }

STATIC IMG_UINT32
GpuFwAddrUc (IMG_UINT32 Off)
{
  return (Off + RGXFW_SEGMMU_DATA_BASE_ADDRESS) | RGXFW_SEGMMU_DATA_META_UNCACHED | RGXFW_SEGMMU_DATA_VIVT_SLC_UNCACHED;
}

STATIC IMG_UINT32
GpuFwAddrCached (IMG_UINT32 Off)
{
  return (Off + RGXFW_SEGMMU_DATA_BASE_ADDRESS) | RGXFW_SEGMMU_DATA_META_CACHED | RGXFW_SEGMMU_DATA_VIVT_SLC_CACHED;
}

STATIC BOOLEAN GpuFwUnhold (GPU_FW *Fw);
STATIC UINT32 mGpuFwHold = 2048;
STATIC UINT32 mGpuFwSettle;

STATIC IMG_UINT32
GpuFwTake (GPU_FW *Fw, IMG_UINT32 Size, IMG_UINT32 Align)
{
  IMG_UINT32 Off = 0, i;

  Size = (Size + 63u) & ~63u;
  for (i = 0; i < Fw->NFree && Off == 0; i++) {
    IMG_UINT32 Start = Fw->FreeOff[i], End = Start + Fw->FreeLen[i], A = (Start + Align - 1) & ~(Align - 1);
    if (A + Size > End) {
      continue;
    }
    Off = A;
    if (A > Start && A + Size < End && Fw->NFree < 512) {
      for (IMG_UINT32 j = Fw->NFree; j > i + 1; j--) {
        Fw->FreeOff[j] = Fw->FreeOff[j - 1];
        Fw->FreeLen[j] = Fw->FreeLen[j - 1];
      }
      Fw->FreeOff[i + 1] = A + Size;
      Fw->FreeLen[i + 1] = End - (A + Size);
      Fw->NFree++;
      Fw->FreeLen[i] = A - Start;
    } else if (A > Start) {
      Fw->FreeLen[i] = A - Start;
    } else if (A + Size < End) {
      Fw->FreeOff[i] = A + Size;
      Fw->FreeLen[i] = End - (A + Size);
    } else {
      for (IMG_UINT32 j = i; j + 1 < Fw->NFree; j++) {
        Fw->FreeOff[j] = Fw->FreeOff[j + 1];
        Fw->FreeLen[j] = Fw->FreeLen[j + 1];
      }
      Fw->NFree--;
    }
  }
  if (Off == 0) {
    Off = (Fw->Next + Align - 1) & ~(Align - 1);
    if (Off + Size > Fw->Main.Size || Off == 0) {
      return 0;
    }
    Fw->Next = Off + Size;
  }
  return Off;
}

STATIC IMG_UINT32
GpuFwAlloc (GPU_FW *Fw, IMG_UINT32 Size, IMG_UINT32 Align, void **Cpu)
{
  IMG_UINT32 Off;

  Size = (Size + 63u) & ~63u;
  while ((Off = GpuFwTake (Fw, Size, Align)) == 0) {
    if (!GpuFwUnhold (Fw)) {
      GPU_LOG (("gpu-probe: firmware heap full (%x)\n", Size));
      return 0;
    }
  }
  GPU_MEMSET (Fw->Main.Va + Off, 0, Size);
  if (Cpu != NULL) {
    *Cpu = Fw->Main.Va + Off;
  }
  return Off;
}

STATIC VOID
GpuFwFreeNow (GPU_FW *Fw, IMG_UINT32 Off, IMG_UINT32 Size)
{
  IMG_UINT32 i, j;

  if (Off == 0 || Size == 0) {
    return;
  }
  Size = (Size + 63u) & ~63u;
  for (i = 0; i < Fw->NFree && Fw->FreeOff[i] < Off; i++) {
  }
  if (i > 0 && Fw->FreeOff[i - 1] + Fw->FreeLen[i - 1] == Off) {
    Fw->FreeLen[i - 1] += Size;
    if (i < Fw->NFree && Off + Size == Fw->FreeOff[i]) {
      Fw->FreeLen[i - 1] += Fw->FreeLen[i];
      for (j = i; j + 1 < Fw->NFree; j++) {
        Fw->FreeOff[j] = Fw->FreeOff[j + 1];
        Fw->FreeLen[j] = Fw->FreeLen[j + 1];
      }
      Fw->NFree--;
    }
    return;
  }
  if (i < Fw->NFree && Off + Size == Fw->FreeOff[i]) {
    Fw->FreeOff[i] = Off;
    Fw->FreeLen[i] += Size;
    return;
  }
  if (Fw->NFree == 512) {
    GPU_LOG (("gpu-probe: firmware heap free list full, %x bytes at %x lost\n", Size, Off));
    return;
  }
  for (j = Fw->NFree; j > i; j--) {
    Fw->FreeOff[j] = Fw->FreeOff[j - 1];
    Fw->FreeLen[j] = Fw->FreeLen[j - 1];
  }
  Fw->FreeOff[i] = Off;
  Fw->FreeLen[i] = Size;
  Fw->NFree++;
}

STATIC BOOLEAN
GpuFwUnhold (GPU_FW *Fw)
{
  IMG_UINT32 k;

  if (Fw->NHold == 0) {
    return FALSE;
  }
  k = (Fw->HoldNext + 2048 - Fw->NHold) % 2048;
  Fw->NHold--;
  Fw->HoldBytes -= Fw->HoldLen[k];
  GpuFwFreeNow (Fw, Fw->HoldOff[k], Fw->HoldLen[k]);
  if (Fw->NHold < 64 && ++Fw->Early <= 5) {
    GPU_LOG (("gpu-probe: firmware heap short: a range is used again after %u frees\n", Fw->NHold + 1));
  }
  return TRUE;
}

STATIC VOID
GpuFwFree (GPU_FW *Fw, IMG_UINT32 Off, IMG_UINT32 Size)
{
  if (Off == 0 || Size == 0) {
    return;
  }
  while (Fw->NHold != 0 && Fw->NHold >= mGpuFwHold) {
    GpuFwUnhold (Fw);
  }
  Fw->HoldOff[Fw->HoldNext] = Off;
  Fw->HoldLen[Fw->HoldNext] = Size;
  Fw->HoldNext = (Fw->HoldNext + 1) % 2048;
  Fw->HoldBytes += Size;
  Fw->NHold++;
}

STATIC VOID
GpuFwMapBlock (GPU_FW *Fw, IMG_UINT64 *Pt, IMG_UINT32 HeapOff, CONST GPU_BLOCK *B)
{
  CONST IMG_UINT64 Flags = RGX_MMUCTRL_PT_DATA_VALID_EN | RGX_MMUCTRL_PT_DATA_AXCACHE_WBRWALLOC |
                           RGX_MMUCTRL_PT_DATA_PM_META_PROTECT_EN;
  IMG_UINT32 First = (HeapOff >> 12) & 0x1FF;

  for (IMG_UINT32 i = 0; i < B->Size >> 12; i++) {
    Pt[First + i] = (B->Pa + ((IMG_UINT64)i << 12)) | Flags;
  }
  (VOID)Fw;
}

STATIC BOOLEAN
GpuFwBuildPageTables (GPU_FW *Fw)
{
  IMG_UINT32 *Pc    = (IMG_UINT32 *)Fw->Pt.Va;
  IMG_UINT64 *Pd    = (IMG_UINT64 *)(Fw->Pt.Va + 0x1000);
  IMG_UINT64 *PtMain = (IMG_UINT64 *)(Fw->Pt.Va + 0x2000);
  IMG_UINT64 *PtCfg  = (IMG_UINT64 *)(Fw->Pt.Va + 0x3000);
  IMG_UINT64 *PtCfg2 = (IMG_UINT64 *)(Fw->Pt.Va + 0x4000);
  IMG_UINT64 Va     = GPU_FW_HEAP_BASE;
  IMG_UINT32 PcIdx  = (IMG_UINT32)((Va & ~RGX_MMUCTRL_VADDR_PC_INDEX_CLRMSK) >> RGX_MMUCTRL_VADDR_PC_INDEX_SHIFT);
  IMG_UINT32 PdMain = (IMG_UINT32)((Va & ~RGX_MMUCTRL_VADDR_PD_INDEX_CLRMSK) >> RGX_MMUCTRL_VADDR_PD_INDEX_SHIFT);
  IMG_UINT32 PdCfg  = (IMG_UINT32)(((Va + GPU_FW_CFG_OFFSET) & ~RGX_MMUCTRL_VADDR_PD_INDEX_CLRMSK) >>
                                   RGX_MMUCTRL_VADDR_PD_INDEX_SHIFT);
  IMG_UINT32 PdCfg2 = (IMG_UINT32)(((Va + GPU_FW_CFG_OFFSET2) & ~RGX_MMUCTRL_VADDR_PD_INDEX_CLRMSK) >>
                                   RGX_MMUCTRL_VADDR_PD_INDEX_SHIFT);

  if (Fw->Main.Size != GPU_FW_MAIN_SIZE || Fw->Cfg.Size != GPU_FW_CFG_SIZE || Fw->Pt.Size < GPU_FW_PT_SIZE ||
      PdMain == PdCfg || PdCfg2 == PdCfg || ((Fw->Main.Pa | Fw->Cfg.Pa | Fw->Pt.Pa) & 0xFFF) != 0) {
    GPU_LOG (("gpu-probe: bad firmware memory blocks\n"));
    return FALSE;
  }
  GPU_MEMSET (Fw->Pt.Va, 0, GPU_FW_PT_SIZE);
  Pc[PcIdx]  = (IMG_UINT32)(((Fw->Pt.Pa + 0x1000) >> RGX_MMUCTRL_PC_DATA_PD_BASE_ALIGNSHIFT) <<
                            RGX_MMUCTRL_PC_DATA_PD_BASE_SHIFT) | RGX_MMUCTRL_PC_DATA_VALID_EN;
  Pd[PdMain] = (Fw->Pt.Pa + 0x2000) | RGX_MMUCTRL_PD_DATA_VALID_EN;
  Pd[PdCfg]  = (Fw->Pt.Pa + 0x3000) | RGX_MMUCTRL_PD_DATA_VALID_EN;
  GpuFwMapBlock (Fw, PtMain, 0, &Fw->Main);
  GpuFwMapBlock (Fw, PtCfg, GPU_FW_CFG_OFFSET, &Fw->Cfg);
  Pd[PdCfg2] = (Fw->Pt.Pa + 0x4000) | RGX_MMUCTRL_PD_DATA_VALID_EN;
  GpuFwMapBlock (Fw, PtCfg2, GPU_FW_CFG_OFFSET2, &Fw->Cfg);
  GPU_LOG (("gpu-probe: page tables: PC %llx [%x] -> PD [%x] main, [%x] [%x] config\n", Fw->Pt.Pa, PcIdx, PdMain, PdCfg,
    PdCfg2));
  return TRUE;
}

STATIC BOOLEAN
GpuFwReadLayout (GPU_FW *Fw, CONST IMG_UINT8 *Img, IMG_UINT32 Len)
{
  CONST RGX_FW_INFO_HEADER *Hdr;

  if (Len <= FW_BLOCK_SIZE * 2) {
    return FALSE;
  }
  Hdr = (CONST RGX_FW_INFO_HEADER *)(Img + Len - FW_BLOCK_SIZE);
  GPU_LOG (("gpu-probe: rgx.fw: %u bytes, info v%u, %u sections, BVNC %u.%u.%u.%u\n", Len, Hdr->ui32InfoVersion,
    Hdr->ui32LayoutEntryNum, (IMG_UINT32)(Hdr->ui64BVNC >> 48), (IMG_UINT32)(Hdr->ui64BVNC >> 32) & 0xFFFF,
    (IMG_UINT32)(Hdr->ui64BVNC >> 16) & 0xFFFF, (IMG_UINT32)Hdr->ui64BVNC & 0xFFFF));
  if (Hdr->ui32InfoVersion != FW_INFO_VERSION || Hdr->ui32HeaderLen != sizeof (RGX_FW_INFO_HEADER) ||
      Hdr->ui32LayoutEntrySize != sizeof (RGX_FW_LAYOUT_ENTRY) || Hdr->ui32LayoutEntryNum > GPU_FW_MAX_LAYOUT ||
      (Hdr->ui64BVNC >> 48) != RGX_BVNC_KM_B || ((Hdr->ui64BVNC >> 16) & 0xFFFF) != RGX_BVNC_KM_N) {
    GPU_LOG (("gpu-probe: rgx.fw does not fit this GPU / driver\n"));
    return FALSE;
  }
  Fw->NumLayout = Hdr->ui32LayoutEntryNum;
  GPU_MEMCPY (Fw->Layout, (CONST IMG_UINT8 *)Hdr + Hdr->ui32HeaderLen, Fw->NumLayout * sizeof (RGX_FW_LAYOUT_ENTRY));
  for (IMG_UINT32 i = 0; i < Fw->NumLayout; i++) {
    RGX_FW_LAYOUT_ENTRY *E = &Fw->Layout[i];
    IMG_UINT32 Type = (IMG_UINT32)E->eType;
    if (Type >= FW_CODE && Type <= FW_COREMEM_DATA) {
      IMG_UINT32 k = Type - FW_CODE;
      IMG_UINT32 End = E->ui32AllocOffset + E->ui32AllocSize;
      if (End > Fw->Size[k]) {
        Fw->Size[k] = End;
      }
    }
  }
  return Fw->Size[GPU_FW_CODE] != 0 && Fw->Size[GPU_FW_DATA] != 0;
}

STATIC IMG_UINT8 *
GpuFwHostAddr (GPU_FW *Fw, IMG_UINT32 Addr, IMG_UINT32 Len)
{
  for (IMG_UINT32 i = 0; i < Fw->NumLayout; i++) {
    RGX_FW_LAYOUT_ENTRY *E = &Fw->Layout[i];
    if (Addr >= E->ui32BaseAddr && Addr < E->ui32BaseAddr + E->ui32AllocSize) {
      IMG_UINT32 k = (IMG_UINT32)E->eType - FW_CODE;
      IMG_UINT32 o = Addr - E->ui32BaseAddr + E->ui32AllocOffset;
      if (k > GPU_FW_CMDATA || o + Len > Fw->Size[k]) {
        return NULL;
      }
      return Fw->Main.Va + Fw->Off[k] + o;
    }
  }
  return NULL;
}

STATIC IMG_UINT32 *
GpuFwBootSeg (IMG_UINT32 *p, IMG_UINT64 Out, IMG_UINT32 Base, IMG_UINT32 Limit, IMG_UINT32 Id)
{
  IMG_UINT32 LimitOff = ((Limit < RGXFW_SEGMMU_ALIGN) ? RGXFW_SEGMMU_ALIGN : Limit) - 1;

  *p++ = META_CR_MMCU_SEGMENTn_BASE (Id);  *p++ = Base | RGXFW_SEGMMU_ALLTHRS_WRITEABLE;
  *p++ = META_CR_MMCU_SEGMENTn_LIMIT (Id); *p++ = LimitOff;
  *p++ = META_CR_MMCU_SEGMENTn_OUTA0 (Id); *p++ = (IMG_UINT32)Out;
  *p++ = META_CR_MMCU_SEGMENTn_OUTA1 (Id); *p++ = (IMG_UINT32)(Out >> 32);
  return p;
}

STATIC BOOLEAN
GpuFwProcessLdr (GPU_FW *Fw, CONST IMG_UINT8 *Img, IMG_UINT32 Len, IMG_UINT32 **pBoot, IMG_UINT32 *BootEnd)
{
  CONST RGX_META_LDR_BLOCK_HDR *Hdr = (CONST RGX_META_LDR_BLOCK_HDR *)Img;
  IMG_UINT32 Pos = Hdr->ui32SLData;
  IMG_UINT32 *Boot = *pBoot;
  IMG_UINT32 Blocks = 0;

  while (Pos + sizeof (RGX_META_LDR_L1_DATA_BLK) <= Len) {
    CONST RGX_META_LDR_L1_DATA_BLK *L1 = (CONST RGX_META_LDR_L1_DATA_BLK *)(Img + Pos);

    Blocks++;
    if (!RGX_META_LDR_BLK_IS_COMMENT (L1->ui16Cmd)) {
      switch (L1->ui16Cmd & RGX_META_LDR_CMD_MASK) {
      case RGX_META_LDR_CMD_LOADMEM: {
        CONST RGX_META_LDR_L2_DATA_BLK *L2 = (CONST RGX_META_LDR_L2_DATA_BLK *)(Img + L1->aui32CmdData[1]);
        IMG_UINT32 Addr = L1->aui32CmdData[0];
        IMG_UINT32 Size = L2->ui16Length - 6u;
        IMG_UINT8  *Dst;
        if (!RGX_META_IS_COREMEM_CODE (Addr, GPU_FW_COREMEM_SIZE) && !RGX_META_IS_COREMEM_DATA (Addr, GPU_FW_COREMEM_SIZE)) {
          Addr &= ~META_MEM_GLOBAL_RANGE_BIT;
        }
        Dst = GpuFwHostAddr (Fw, Addr, Size);
        if (Dst == NULL || L1->aui32CmdData[1] + 4 + Size > Len) {
          GPU_LOG (("gpu-probe: LDR LOADMEM %x (%x bytes) outside the image layout\n", Addr, Size));
          return FALSE;
        }
        GPU_MEMCPY (Dst, L2->aui32BlockData, Size);
        break;
      }
      case RGX_META_LDR_CMD_ZEROMEM: {
        IMG_UINT32 Addr = L1->aui32CmdData[0];
        IMG_UINT32 Size = L1->aui32CmdData[1];
        IMG_UINT8  *Dst;
        if (RGX_META_IS_COREMEM_DATA (Addr, GPU_FW_COREMEM_SIZE)) {
          break;
        }
        Addr &= ~META_MEM_GLOBAL_RANGE_BIT;
        Dst = GpuFwHostAddr (Fw, Addr, Size);
        if (Dst == NULL) {
          GPU_LOG (("gpu-probe: LDR ZEROMEM %x (%x bytes) outside the image layout\n", Addr, Size));
          return FALSE;
        }
        GPU_MEMSET (Dst, 0, Size);
        break;
      }
      case RGX_META_LDR_CMD_CONFIG: {
        CONST RGX_META_LDR_L2_DATA_BLK *L2 = (CONST RGX_META_LDR_L2_DATA_BLK *)(Img + L1->aui32CmdData[0]);
        CONST IMG_UINT8 *c = (CONST IMG_UINT8 *)L2->aui32BlockData;
        IMG_UINT32 Left = L2->ui16Length - 6u;
        while (Left >= 12) {
          CONST RGX_META_LDR_CFG_BLK *Cfg = (CONST RGX_META_LDR_CFG_BLK *)c;
          if (Cfg->ui32Type != RGX_META_LDR_CFG_WRITE || Boot + 2 > BootEnd) {
            GPU_LOG (("gpu-probe: LDR config type %u not supported\n", Cfg->ui32Type));
            return FALSE;
          }
          *Boot++ = Cfg->aui32BlockData[0];
          *Boot++ = Cfg->aui32BlockData[1];
          c += 12;
          Left -= 12;
        }
        break;
      }
      case RGX_META_LDR_CMD_START_THREADS:
        break;
      default:
        GPU_LOG (("gpu-probe: LDR command %x not supported\n", L1->ui16Cmd));
        return FALSE;
      }
    }
    if (L1->ui32Next == 0xFFFFFFFFu) {
      *pBoot = Boot;
      GPU_LOG (("gpu-probe: LDR: %u blocks processed\n", Blocks));
      return TRUE;
    }
    Pos = L1->ui32Next;
  }
  GPU_LOG (("gpu-probe: LDR stream runs off the image\n"));
  return FALSE;
}

STATIC BOOLEAN
GpuFwLoadImage (GPU_FW *Fw, CONST IMG_UINT8 *Img, IMG_UINT32 Len)
{
  IMG_UINT32 *Boot0 = (IMG_UINT32 *)(Fw->Main.Va + Fw->Off[GPU_FW_CODE]) + RGXFW_BOOTLDR_CONF_OFFSET;
  IMG_UINT32 *Boot  = Boot0;
  IMG_UINT32 *BootEnd = (IMG_UINT32 *)(Fw->Main.Va + Fw->Off[GPU_FW_CODE] + Fw->Size[GPU_FW_CODE]);
  IMG_UINT64 SegTop = RGXFW_SEGMMU_OUTADDR_TOP_VIVT_SLC_CACHED (MMU_CONTEXT_MAPPING_FWPRIV);

  *Boot++ = META_CR_SYSC_JTAG_THREAD;
  *Boot++ = META_CR_SYSC_JTAG_THREAD_PRIV_EN;

  for (IMG_UINT32 i = 0; i < Fw->NumLayout; i++) {
    if (Fw->Layout[i].eType == FW_DATA) {
      Boot = GpuFwBootSeg (Boot, (GpuFwDevVa (Fw->Off[GPU_FW_DATA]) | SegTop) + Fw->Layout[i].ui32AllocOffset,
                           Fw->Layout[i].ui32BaseAddr, Fw->Layout[i].ui32AllocSize, RGXFW_SEGMMU_DATA_ID);
      break;
    }
  }

  if (!GpuFwProcessLdr (Fw, Img, Len, &Boot, BootEnd - 40)) {
    return FALSE;
  }

  *Boot++ = 0x04830600; *Boot++ = (0x3u << 14) | (0x3u << 6);
  *Boot++ = 0x04830200; *Boot++ = (0x1u << 31) | 0xF;
  *Boot++ = 0x04830208; *Boot++ = 0x1u << 31;
  *Boot++ = 0x04830210; *Boot++ = 0x1u << 31;
  *Boot++ = 0x04830218; *Boot++ = 0x1u << 31;
  *Boot++ = 0x04830018; *Boot++ = 1;
  *Boot++ = 0x04830220; *Boot++ = 0xF;
  *Boot++ = 0x04830228; *Boot++ = 0;
  *Boot++ = 0x04830230; *Boot++ = 0;
  *Boot++ = 0x04830238; *Boot++ = 0;
  *Boot++ = 0x04830020; *Boot++ = 1;
  *Boot++ = 0x040000C0; *Boot++ = 0;

  *Boot++ = 0; *Boot++ = 0;
  if (Fw->Size[GPU_FW_CMCODE] != 0) {
    *Boot++ = GpuFwAddrCached (Fw->Off[GPU_FW_CMCODE]);
    *Boot++ = Fw->Size[GPU_FW_CMCODE];
  } else {
    *Boot++ = 0; *Boot++ = 0;
  }
  *Boot++ = (IMG_UINT32)(GpuFwDevVa (Fw->Off[GPU_FW_CMCODE]) >> 32);
  *Boot++ = (IMG_UINT32)GpuFwDevVa (Fw->Off[GPU_FW_CMCODE]);
  Fw->BootConfWords = (IMG_UINT32)(Boot - Boot0);
  GPU_LOG (("gpu-probe: bootloader config: %u words\n", Fw->BootConfWords));
  return TRUE;
}

STATIC BOOLEAN
GpuFwSetupCcb (GPU_FW *Fw, RGXFWIF_CCB_CTL **Ctl, IMG_UINT8 **Ccb, PRGXFWIF_CCB_CTL *CtlFw, PRGXFWIF_CCB *CcbFw,
               IMG_UINT32 Log2, IMG_UINT32 CmdSize)
{
  IMG_UINT32 OffCtl = GpuFwAlloc (Fw, sizeof (RGXFWIF_CCB_CTL), 64, (void **)Ctl);
  IMG_UINT32 OffCcb = GpuFwAlloc (Fw, (1u << Log2) * CmdSize, 64, (void **)Ccb);

  if (OffCtl == 0 || OffCcb == 0) {
    return FALSE;
  }
  CtlFw->ui32Addr = GpuFwAddrUc (OffCtl);
  CcbFw->ui32Addr = GpuFwAddrUc (OffCcb);
  (*Ctl)->ui32WriteOffset = 0;
  (*Ctl)->ui32ReadOffset  = 0;
  (*Ctl)->ui32WrapMask    = (1u << Log2) - 1;
  (*Ctl)->ui32CmdSize     = CmdSize;
  return TRUE;
}

STATIC CONST IMG_UINT32 *
GpuFwFindAlignTable (CONST IMG_UINT8 *Img, IMG_UINT32 Len, CONST IMG_UINT32 *Km, IMG_UINT32 N)
{
  CONST IMG_UINT32 Head = 14;

  for (IMG_UINT32 o = 0; o + N * 4 <= Len; o += 4) {
    CONST IMG_UINT32 *t = (CONST IMG_UINT32 *)(Img + o);
    IMG_UINT32 i;
    for (i = 0; i < Head && t[i] == Km[i]; i++) {
    }
    if (i == Head) {
      return t;
    }
  }
  return NULL;
}

STATIC BOOLEAN
GpuFwSetupInterface (GPU_FW *Fw, CONST IMG_UINT8 *Img, IMG_UINT32 Len)
{
  RGXFWIF_OSINIT  Os;
  RGXFWIF_SYSINIT Sys;
  IMG_UINT32      Off;
  void            *p;
  CONST IMG_UINT32 AlignKm[] = { RGXFW_ALIGN_CHECKS_INIT_KM };

  GPU_MEMSET (&Os, 0, sizeof (Os));
  GPU_MEMSET (&Sys, 0, sizeof (Sys));
  GPU_MEMSET (Fw->Cfg.Va, 0, Fw->Cfg.Size);
  Fw->Conn    = (RGXFWIF_CONNECTION_CTL *)(Fw->Cfg.Va);
  Fw->OsInit  = (RGXFWIF_OSINIT *)(Fw->Cfg.Va + RGX_FIRMWARE_CONFIG_HEAP_ALLOC_GRANULARITY);
  Fw->SysInit = (RGXFWIF_SYSINIT *)(Fw->Cfg.Va + 2 * RGX_FIRMWARE_CONFIG_HEAP_ALLOC_GRANULARITY);

  if ((Off = GpuFwAlloc (Fw, sizeof (RGXFWIF_HWRINFOBUF), 64, (void **)&Fw->HwrInfo)) == 0) return FALSE;
  Os.sRGXFWIfHWRInfoBufCtl.ui32Addr = GpuFwAddrUc (Off);
  if (!GpuFwSetupCcb (Fw, &Fw->KccbCtl, &Fw->Kccb, &Os.psKernelCCBCtl, &Os.psKernelCCB, PVRSRV_APPHINT_KCCB_SIZE_LOG2,
                      sizeof (RGXFWIF_KCCB_CMD))) return FALSE;
  if ((Off = GpuFwAlloc (Fw, (1u << PVRSRV_APPHINT_KCCB_SIZE_LOG2) * sizeof (IMG_UINT32), 64, &p)) == 0) return FALSE;
  Fw->KccbRtn = (volatile IMG_UINT32 *)p;
  Os.psKernelCCBRtnSlots.ui32Addr = GpuFwAddrUc (Off);
  if (!GpuFwSetupCcb (Fw, &Fw->FwccbCtl, &Fw->Fwccb, &Os.psFirmwareCCBCtl, &Os.psFirmwareCCB, 5,
                      sizeof (RGXFWIF_FWCCB_CMD))) return FALSE;
  if ((Off = GpuFwAlloc (Fw, sizeof (RGXFWIF_OSDATA), 64, (void **)&Fw->OsData)) == 0) return FALSE;
  Os.sFwOsData.ui32Addr = GpuFwAddrUc (Off);
  Fw->OsData->ui32FwOsConfigFlags = PVRSRV_APPHINT_ENABLEFWCONTEXTSWITCH & RGXFWIF_INICFG_OS_ALL;
  if ((Off = GpuFwAlloc (Fw, 64, 64, &p)) == 0) return FALSE;
  Fw->PowSync = (volatile IMG_UINT32 *)p;
  if ((Off = GpuFwAlloc (Fw, 64, 64, &p)) == 0) return FALSE;
  Fw->MmuSync = (volatile IMG_UINT32 *)p;
  Fw->MmuSyncAddr = GpuFwAddrUc (Off);
  Fw->MmuSyncNext = 1;
  Fw->FwccbMsgs = 0;
  Fw->OsData->sPowerSync.ui32Addr = GpuFwAddrUc (Off);
  Os.ui32HWRDebugDumpLimit = 1;
  RGXFWIF_COMPCHECKS_BVNC_INIT (Os.sRGXCompChecks.sFWBVNC);
  RGXFWIF_COMPCHECKS_BVNC_INIT (Os.sRGXCompChecks.sHWBVNC);

  if ((Off = GpuFwAlloc (Fw, sizeof (RGXFWIF_TRACEBUF), 64, (void **)&Fw->TraceBuf)) == 0) return FALSE;
  Sys.sTraceBufCtl.ui32Addr = GpuFwAddrUc (Off);
  for (IMG_UINT32 t = 0; t < RGXFW_THREAD_NUM; t++) {
    if ((Off = GpuFwAlloc (Fw, GPU_FW_TRACE_DWORDS * sizeof (IMG_UINT32), 64, &p)) == 0) return FALSE;
    Fw->Trace[t] = (volatile IMG_UINT32 *)p;
    Fw->TraceBuf->sTraceBuf[t].pui32RGXFWIfTraceBuffer.ui32Addr = GpuFwAddrUc (Off);
  }
  Fw->TraceBuf->ui32TraceBufSizeInDWords = GPU_FW_TRACE_DWORDS;
  Fw->TraceBuf->ui32LogType = GPU_FW_TRACE_START;
  if ((Off = GpuFwAlloc (Fw, sizeof (RGXFWIF_SYSDATA), 64, (void **)&Fw->SysData)) == 0) return FALSE;
  Sys.sFwSysData.ui32Addr = GpuFwAddrUc (Off);
  if ((Off = GpuFwAlloc (Fw, sizeof (RGXFWIF_GPU_UTIL_FWCB), 64, &p)) == 0) return FALSE;
  Sys.sGpuUtilFWCbCtl.ui32Addr = GpuFwAddrUc (Off);
  ((RGXFWIF_GPU_UTIL_FWCB *)p)->ui64LastWord = RGXFWIF_GPU_UTIL_MAKE_WORD (0, RGXFWIF_GPU_UTIL_STATE_IDLE);
  if ((Off = GpuFwAlloc (Fw, sizeof (RGXFWIF_RUNTIME_CFG), 64, (void **)&Fw->RuntimeCfg)) == 0) return FALSE;
  Sys.sRuntimeCfg.ui32Addr = GpuFwAddrUc (Off);
  if ((Off = GpuFwAlloc (Fw, sizeof (RGXFWIF_HWPERF_CTL), 64, NULL)) == 0) return FALSE;
  Sys.sHWPerfCtl.ui32Addr = GpuFwAddrUc (Off);
  if ((Off = GpuFwAlloc (Fw, sizeof (AlignKm) + (RGXFW_ALIGN_CHECKS_UM_MAX + 2) * sizeof (IMG_UINT32), 64, &p)) == 0)
    return FALSE;
  {
    CONST IMG_UINT32 N = sizeof (AlignKm) / sizeof (AlignKm[0]);
    CONST IMG_UINT32 *FwT = GpuFwFindAlignTable (Img, Len, AlignKm, N);
    IMG_UINT32 *A = (IMG_UINT32 *)p;
    A[0] = N;
    GPU_MEMCPY (A + 1, FwT != NULL ? FwT : AlignKm, sizeof (AlignKm));
    A[1 + N] = 0;
    if (FwT == NULL) {
      GPU_LOG (("gpu-probe: alignment table not found in rgx.fw, using the driver's\n"));
    }
    for (IMG_UINT32 i = 0; FwT != NULL && i < N; i++) {
      if (FwT[i] != AlignKm[i]) {
        GPU_LOG (("gpu-probe: alignment check %u: driver %u, firmware %u (using the firmware's)\n", i, AlignKm[i], FwT[i]));
      }
    }
  }
  Sys.sAlignChecks.ui32Addr = GpuFwAddrUc (Off);
  if ((Off = GpuFwAlloc (Fw, RGX_FEATURE_SLC_CACHE_LINE_SIZE_BITS / 8, RGX_FEATURE_SLC_CACHE_LINE_SIZE_BITS / 8, NULL)) == 0)
    return FALSE;
  Sys.sSLC3FenceDevVAddr.uiAddr = GpuFwDevVa (Off);

  Sys.ui32FilterFlags                 = 0;
  Sys.sPDSExecBase.uiAddr             = RGX_PDSCODEDATA_HEAP_BASE;
  Sys.sUSCExecBase.uiAddr             = RGX_USCCODE_HEAP_BASE;
  Sys.sFBCDCStateTableBase.uiAddr     = RGX_FBCDC_HEAP_BASE;
  Sys.sFBCDCLargeStateTableBase.uiAddr = RGX_FBCDC_LARGE_HEAP_BASE;
  Sys.sTextureHeapBase.uiAddr         = RGX_TEXTURE_STATE_HEAP_BASE;
  Sys.sPDSIndirectHeapBase.uiAddr     = RGX_PDS_INDIRECT_STATE_HEAP_BASE;
  Sys.ui32JonesDisableMask            = 0;
  Sys.bFirmwareStarted                = IMG_FALSE;
  Sys.ui32MarkerVal                   = 1;
  Sys.ui32InitialCoreClockSpeed       = GPU_FW_CLOCK_HZ;
  Sys.ui32InitialActivePMLatencyms    = GPU_FW_APM_MS;
  Sys.eFirmwarePerf                   = FW_PERF_CONF_NONE;
  Sys.eGPIOValidationMode             = RGXFWIF_GPIO_VAL_OFF;
  if (Fw->Size[GPU_FW_CMDATA] != 0) {
    Sys.sCorememDataStore.pbyFWAddr.ui32Addr  = GpuFwAddrCached (Fw->Off[GPU_FW_CMDATA]);
    Sys.sCorememDataStore.psDevVirtAddr.uiAddr = GpuFwDevVa (Fw->Off[GPU_FW_CMDATA]);
  }

  Fw->RuntimeCfg->ui32CoreClockSpeed          = GPU_FW_CLOCK_HZ;
  Fw->RuntimeCfg->ui32ActivePMLatencyms       = GPU_FW_APM_MS;
  Fw->RuntimeCfg->bActivePMLatencyPersistant  = IMG_TRUE;
  Fw->RuntimeCfg->ui32WdgPeriodUs             = RGXFW_SAFETY_WATCHDOG_PERIOD_IN_US;
  Fw->RuntimeCfg->ui32HCSDeadlineMS           = RGX_HCS_DEFAULT_DEADLINE_MS;
  Fw->RuntimeCfg->aui32OSidPriority[RGXFW_HOST_OS] = 0;
  Fw->RuntimeCfg->ui32PHRMode                 = 0;
  Fw->RuntimeCfg->ui32PowUnitsStateMask       = (1u << RGX_FEATURE_NUM_SPU) - 1;

  Fw->SysData->ui32ConfigFlags    = ((PVRSRV_APPHINT_ISPSCHEDULINGLATENCYMODE << RGXFWIF_INICFG_ISPSCHEDMODE_SHIFT) &
                                     RGXFWIF_INICFG_ISPSCHEDMODE_MASK) & RGXFWIF_INICFG_ALL;
  Fw->SysData->ui32ConfigFlagsExt = 0;

  GPU_MEMCPY (Fw->OsInit, &Os, sizeof (Os));
  GPU_MEMCPY (Fw->SysInit, &Sys, sizeof (Sys));
  GPU_LOG (("gpu-probe: firmware interface set up: %x bytes of the heap used, SYSINIT %u OSINIT %u bytes\n", Fw->Next,
    (IMG_UINT32)sizeof (Sys), (IMG_UINT32)sizeof (Os)));
  return TRUE;
}

STATIC BOOLEAN
GpuFwPrepare (GPU_FW *Fw, CONST IMG_UINT8 *Img, IMG_UINT32 Len)
{
  Fw->Dead = FALSE;
  mGpuFwNJobs = 0;
  Fw->NumLayout = 0;
  GPU_MEMSET (Fw->Off, 0, sizeof (Fw->Off));
  GPU_MEMSET (Fw->Size, 0, sizeof (Fw->Size));
  if (!GpuFwBuildPageTables (Fw) || !GpuFwReadLayout (Fw, Img, Len)) {
    return FALSE;
  }

  Fw->Next = 0;
  Fw->NFree = 0;
  Fw->NHold = 0;
  Fw->HoldNext = 0;
  GPU_MEMSET (Fw->Main.Va, 0, Fw->Main.Size);
  Fw->Off[GPU_FW_CODE] = 0;
  Fw->Next = (Fw->Size[GPU_FW_CODE] + 0xFFF) & ~0xFFFu;
  for (IMG_UINT32 k = GPU_FW_DATA; k <= GPU_FW_CMDATA; k++) {
    if (Fw->Size[k] != 0 && (Fw->Off[k] = GpuFwAlloc (Fw, Fw->Size[k], 0x1000, NULL)) == 0) {
      return FALSE;
    }
  }
  GPU_LOG (("gpu-probe: heap: code %x+%x data %x+%x coremem code %x+%x coremem data %x+%x\n",
    Fw->Off[0], Fw->Size[0], Fw->Off[1], Fw->Size[1], Fw->Off[2], Fw->Size[2], Fw->Off[3], Fw->Size[3]));

  if (!GpuFwLoadImage (Fw, Img, Len) || !GpuFwSetupInterface (Fw, Img, Len)) {
    return FALSE;
  }
  GPU_BARRIER ();
  return TRUE;
}

STATIC UINT64
GpuFwRangeValue (UINT64 Base, UINT64 Size)
{
  UINT64 End = Base + Size - (1ULL << RGX_CR_MMU_PAGE_SIZE_RANGE_ONE_END_ADDR_ALIGNSHIFT);
  return ((End >> RGX_CR_MMU_PAGE_SIZE_RANGE_ONE_END_ADDR_ALIGNSHIFT) << RGX_CR_MMU_PAGE_SIZE_RANGE_ONE_END_ADDR_SHIFT) |
         ((Base >> RGX_CR_MMU_PAGE_SIZE_RANGE_ONE_BASE_ADDR_ALIGNSHIFT) << RGX_CR_MMU_PAGE_SIZE_RANGE_ONE_BASE_ADDR_SHIFT);
}

STATIC BOOLEAN
GpuFwMetaCoreRead (UINT32 Reg, UINT32 *Val)
{
  UINT32 Rq = 0;

  *Val = 0;
  if (!GpuMetaWrite (META_CR_TXUXXRXRQ_OFFSET, Reg | META_CR_TXUXXRXRQ_RDnWR_BIT)) {
    return FALSE;
  }
  for (UINT32 i = 0; i < 100; i++) {
    if (!GpuMetaRead (META_CR_TXUXXRXRQ_OFFSET, &Rq)) {
      return FALSE;
    }
    if (Rq & META_CR_TXUXXRXRQ_DREADY_BIT) {
      return GpuMetaRead (META_CR_TXUXXRXDT_OFFSET, Val);
    }
  }
  return FALSE;
}

STATIC BOOLEAN
GpuFwMetaCoreWrite (UINT32 Reg, UINT32 Val)
{
  UINT32 Rq = 0;

  if (!GpuMetaWrite (META_CR_TXUXXRXDT_OFFSET, Val) ||
      !GpuMetaWrite (META_CR_TXUXXRXRQ_OFFSET, Reg & ~META_CR_TXUXXRXRQ_RDnWR_BIT)) {
    return FALSE;
  }
  for (UINT32 i = 0; i < 1000; i++) {
    if (GpuMetaRead (META_CR_TXUXXRXRQ_OFFSET, &Rq) && (Rq & META_CR_TXUXXRXRQ_DREADY_BIT)) {
      return TRUE;
    }
  }
  return FALSE;
}

STATIC UINT64
GpuFwR64 (UINT32 Off)
{
  UINT32 Lo = GPU_R32 (GPU_RGX + Off);
  return ((UINT64)GPU_R32 (GPU_RGX + Off + 4) << 32) | Lo;
}

STATIC VOID
GpuFwLogBoot (GPU_FW *Fw, CONST CHAR8 *When)
{
  UINT32 Id = 0, En = 0, St = 0, Defr = 0, Pc = 0, Pcx = 0, Txc = 0;
  BOOLEAN Sp = GpuMetaRead (GM_CORE_ID, &Id);

  if (Sp) {
    GpuMetaRead (META_CR_T0ENABLE_OFFSET, &En);
    GpuMetaRead (META_CR_T0STATUS_OFFSET, &St);
    GpuMetaRead (META_CR_T0DEFR_OFFSET, &Defr);
    GpuMetaRead (GM_TXCLKCTRL, &Txc);
    GpuFwMetaCoreRead (META_CR_THR0_PC, &Pc);
    GpuFwMetaCoreRead (META_CR_THR0_PCX, &Pcx);
  }
  GPU_LOG (("gpu-probe: %a: boot stage (SCRATCH14) %x, FirmwareStarted %u, META_BOOT %x, SOFT_RESET %llx, SP_CTRL1 %08x\n",
    When, GPU_R32 (GPU_RGX + RGX_CR_SCRATCH14), Fw->SysInit->bFirmwareStarted, GPU_R32 (GPU_RGX + RGX_CR_META_BOOT),
    GpuFwR64 (RGX_CR_SOFT_RESET), GPU_R32 (GPU_RGX + GR_META_SP_CTRL1)));
  GPU_LOG (("gpu-probe:   META%a CORE_ID %08x T0ENABLE %08x T0STATUS %08x T0DEFR %08x TXCLKCTRL %08x PC %08x PCX %08x\n",
    Sp ? "" : " (slave port not ready)", Id, En, St, Defr, Txc, Pc, Pcx));
  GPU_LOG (("gpu-probe:   MMU fault 1 %llx 2 %llx META %llx, EVENT_STATUS %08x IRQ_OS0 %08x MSLVIRQ %08x GARTEN %llx\n",
    GpuFwR64 (RGX_CR_MMU_FAULT_STATUS1), GpuFwR64 (RGX_CR_MMU_FAULT_STATUS2), GpuFwR64 (RGX_CR_MMU_FAULT_STATUS_META),
    GPU_R32 (GPU_RGX + RGX_CR_EVENT_STATUS), GPU_R32 (GPU_RGX + RGX_CR_IRQ_OS0_EVENT_STATUS),
    GPU_R32 (GPU_RGX + RGX_CR_META_SP_MSLVIRQSTATUS), GpuFwR64 (RGX_CR_MTS_GARTEN_WRAPPER_CONFIG)));
}

#ifndef GPU_MFG_TOP
#define GPU_MFG_TOP 0x13FBF000ULL
#endif

STATIC VOID
GpuFwMfgTopInit (VOID)
{
  UINT32 Dcm = GPU_R32 (GPU_MFG_TOP + 0x10), Async = GPU_R32 (GPU_MFG_TOP + 0x20), Glb = GPU_R32 (GPU_MFG_TOP + 0xB0);
  UINT32 Mr = GPU_R32 (GPU_MFG_TOP + 0x8A0), Mw = GPU_R32 (GPU_MFG_TOP + 0x8B0);

  GPU_W32 (GPU_MFG_TOP + 0x10, (Dcm | 0x3F | (1u << 15)) & ~(1u << 6));
  GPU_W32 (GPU_MFG_TOP + 0x20, Async | (1u << 23) | (1u << 25));
  GPU_W32 (GPU_MFG_TOP + 0xB0, (Glb | (1u << 13) | (1u << 14)) & ~((1u << 8) | (1u << 10) | (1u << 21)));
  GPU_W32 (GPU_MFG_RPC + 0x1034, GPU_R32 (GPU_MFG_RPC + 0x1034) & ~1u);
  GPU_W32 (GPU_MFG_TOP + 0x8A0, 0x1818F783);
  GPU_W32 (GPU_MFG_TOP + 0x8B0, 0x1818F783);
  GPU_W32 (GPU_MFG_TOP + 0x700, 0);
  GPU_W32 (GPU_MFG_TOP + 0x704, 0xA0000020);
  GPU_W32 (GPU_MFG_TOP + 0x708, 0xA0000020);
  GPU_W32 (GPU_MFG_TOP + 0x70C, 0x00400400);
  for (UINT32 o = 0x710; o <= 0x724; o += 4) {
    GPU_W32 (GPU_MFG_TOP + o, 0);
  }
  GPU_LOG (("gpu-probe: MFG_TOP: DCM %08x -> %08x, ASYNC %08x -> %08x, GLOBAL %08x -> %08x, merge %08x/%08x -> %08x, "
            "CG_CON %08x; bus prot EN CA0 %08x C60 %08x\n", Dcm, GPU_R32 (GPU_MFG_TOP + 0x10), Async,
    GPU_R32 (GPU_MFG_TOP + 0x20), Glb, GPU_R32 (GPU_MFG_TOP + 0xB0), Mr, Mw, GPU_R32 (GPU_MFG_TOP + 0x8A0),
    GPU_R32 (GPU_MFG_TOP), GPU_R32 (GPU_INFRA_AO + 0xCA0), GPU_R32 (GPU_INFRA_AO + 0xC60)));
}

STATIC VOID
GpuFwBusState (CONST CHAR8 *When, BOOLEAN Clear)
{
  UINT32 En = GPU_R32 (GPU_MFG_RPC + 0x1048);

  GPU_LOG (("gpu-probe: bus %a: MFG_RPC SLP_PROT 1040 %08x 1044 %08x EN %08x RDY %08x; EMI GALS dbg %08x %08x, M6M7 idle "
            "%08x %08x; EMI MPU secure range 0 %08x %08x %08x\n", When, GPU_R32 (GPU_MFG_RPC + 0x1040),
    GPU_R32 (GPU_MFG_RPC + 0x1044), En, GPU_R32 (GPU_MFG_RPC + 0x104C), GPU_R32 (0x1021C82CULL), GPU_R32 (0x1021C830ULL),
    GPU_R32 (0x10270228ULL), GPU_R32 (0x1027022CULL), GPU_R32 (0x103511D8ULL), GPU_R32 (0x103513D8ULL),
    GPU_R32 (0x103515D8ULL)));
  if (Clear && En != 0) {
    GPU_W32 (GPU_MFG_RPC + 0x1044, En);
    GPU_STALL (10);
    GPU_LOG (("gpu-probe: bus: MFG_RPC SLP_PROT EN %08x -> %08x after clearing, RDY %08x\n", En,
      GPU_R32 (GPU_MFG_RPC + 0x1048), GPU_R32 (GPU_MFG_RPC + 0x104C)));
  }
}

STATIC VOID
GpuFwMemProbe (GPU_FW *Fw)
{
  UINT32 B = 0, L = 0, O0 = 0, O1 = 0, W0 = 0, W1 = 0;
  BOOLEAN Ok;

  GpuMetaRead (META_CR_MMCU_SEGMENTn_BASE (6), &B);
  GpuMetaRead (META_CR_MMCU_SEGMENTn_LIMIT (6), &L);
  GpuMetaRead (META_CR_MMCU_SEGMENTn_OUTA0 (6), &O0);
  GpuMetaRead (META_CR_MMCU_SEGMENTn_OUTA1 (6), &O1);
  GPU_LOG (("gpu-probe: probe: META segment 6 base %08x limit %08x out %08x%08x\n", B, L, O1, O0));
  Ok = GpuMetaRead (RGXFW_BOOTLDR_META_ADDR | META_MEM_GLOBAL_RANGE_BIT, &W0);
  Ok = Ok && GpuMetaRead ((RGXFW_BOOTLDR_META_ADDR | META_MEM_GLOBAL_RANGE_BIT) + 4, &W1);
  GPU_LOG (("gpu-probe: probe: bootloader code via META: %08x %08x (%a; in RAM: %08x %08x), SP_CTRL1 %08x, MMU fault %llx\n",
    W0, W1, Ok ? "read ok" : "slave port timeout", ((UINT32 *)Fw->Main.Va)[0], ((UINT32 *)Fw->Main.Va)[1],
    GPU_R32 (GPU_RGX + GR_META_SP_CTRL1), GpuFwR64 (RGX_CR_MMU_FAULT_STATUS1)));
}

STATIC VOID
GpuFwLogFileInfo (CONST CHAR8 *What, CONST RGXFWIF_FILE_INFO_BUF *B)
{
  CHAR8 Path[RGXFW_TRACE_BUFFER_ASSERT_SIZE + 1], Info[RGXFW_TRACE_BUFFER_ASSERT_SIZE + 1];

  if (B->ui32LineNum == 0 && B->szPath[0] == 0 && B->szInfo[0] == 0) {
    return;
  }
  GPU_MEMCPY (Path, (CONST VOID *)B->szPath, RGXFW_TRACE_BUFFER_ASSERT_SIZE);
  GPU_MEMCPY (Info, (CONST VOID *)B->szInfo, RGXFW_TRACE_BUFFER_ASSERT_SIZE);
  Path[RGXFW_TRACE_BUFFER_ASSERT_SIZE] = 0;
  Info[RGXFW_TRACE_BUFFER_ASSERT_SIZE] = 0;
  for (UINT32 i = 0; i < RGXFW_TRACE_BUFFER_ASSERT_SIZE; i++) {
    if (Path[i] != 0 && (Path[i] < 0x20 || Path[i] > 0x7E)) Path[i] = '?';
    if (Info[i] != 0 && (Info[i] < 0x20 || Info[i] > 0x7E)) Info[i] = '?';
  }
  GPU_LOG (("gpu-probe:   firmware %a: %a:%u \"%a\"\n", What, Path, B->ui32LineNum, Info));
}

STATIC VOID
GpuFwLogShared (GPU_FW *Fw)
{
  CONST UINT32 *Conn = (CONST UINT32 *)Fw->Conn;
  CONST UINT32 *Si = (CONST UINT32 *)Fw->SysInit;

  GPU_LOG (("gpu-probe:   shared: log type %x, FW faults %u, HWR state %x, pow state %u, CR poll addr %08x mask %08x count %u, "
            "CONN %08x %08x %08x %08x, OSINIT compat updated %u, SYSINIT[0..3] %08x %08x %08x %08x\n",
    Fw->TraceBuf->ui32LogType, Fw->SysData->ui32FWFaults, Fw->SysData->ui32HWRStateFlags, (UINT32)Fw->SysData->ePowState,
    Fw->SysData->aui32CrPollAddr[0], Fw->SysData->aui32CrPollMask[0], Fw->SysData->aui32CrPollCount[0],
    Conn[0], Conn[1], Conn[2], Conn[3], (UINT32)Fw->OsInit->sRGXCompChecks.bUpdated, Si[0], Si[1], Si[2], Si[3]));
  GpuFwLogFileInfo ("assert", &Fw->TraceBuf->sTraceBuf[0].sAssertBuf);
  for (UINT32 i = 0; i < RGXFWIF_FWFAULTINFO_MAX && i < Fw->SysData->ui32FWFaults; i++) {
    GpuFwLogFileInfo ("fault", &Fw->SysData->sFaultInfo[i].sFaultBuf);
  }
}

STATIC BOOLEAN
GpuFwStart (GPU_FW *Fw, UINT32 TimeoutMs, BOOLEAN Slave)
{
  UINT32 PcVal = (UINT32)(Fw->Pt.Pa >> RGX_CR_MMU_CBASE_MAPPING_BASE_ADDR_ALIGNSHIFT) << RGX_CR_MMU_CBASE_MAPPING_BASE_ADDR_SHIFT;

  GPU_LOG (("gpu-probe: starting the firmware, %a boot\n", Slave ? "slave" : "master"));
  GpuFwMfgTopInit ();
  GpuFwBusState ("before start", TRUE);
  GPU_W32 (GPU_RGX + RGX_CR_SYS_BUS_SECURE, 0);
  (VOID)GPU_R32 (GPU_RGX + RGX_CR_SYS_BUS_SECURE);
  GpuRgxResetSequence ();
  GPU_W32 (GPU_RGX + RGX_CR_META_BOOT, Slave ? 0 : RGX_CR_META_BOOT_MODE_EN);
  GpuRgxW64 (RGX_CR_MTS_GARTEN_WRAPPER_CONFIG, RGX_CR_MTS_GARTEN_WRAPPER_CONFIG_IDLE_CTRL_META);
  for (UINT32 i = 0; i < 3; i++) {
    GpuRgxW64 (RGX_CR_MMU_PAGE_SIZE_RANGE_ONE + i * 8, GpuFwRangeValue (0, 1ULL << 21));
  }
  GpuRgxW64 (RGX_CR_MMU_PAGE_SIZE_RANGE_ONE + 3 * 8, GpuFwRangeValue (0, 1ULL << 40));
  GpuRgxW64 (RGX_CR_ACE_CTRL, RGX_CR_ACE_CTRL_MMU_AWCACHE_WRITE_BACK_WRITE_ALLOCATE |
                              RGX_CR_ACE_CTRL_MMU_ARCACHE_WRITE_BACK_READ_ALLOCATE |
                              (0xFULL << RGX_CR_ACE_CTRL_PM_MMU_AXCACHE_SHIFT) |
                              RGX_CR_ACE_CTRL_COH_DOMAIN_OUTER_SHAREABLE | RGX_CR_ACE_CTRL_NON_COH_DOMAIN_NON_SHAREABLE);
  GPU_W32 (GPU_RGX + RGX_CR_MMU_CBASE_MAPPING_CONTEXT, 0);
  (VOID)GPU_R32 (GPU_RGX + RGX_CR_MMU_CBASE_MAPPING_CONTEXT);
  GPU_W32 (GPU_RGX + RGX_CR_MMU_CBASE_MAPPING, PcVal);
  GPU_W32 (GPU_RGX + RGX_CR_MMU_CBASE_MAPPING_CONTEXT, 7);
  (VOID)GPU_R32 (GPU_RGX + RGX_CR_MMU_CBASE_MAPPING_CONTEXT);
  GPU_W32 (GPU_RGX + RGX_CR_MMU_CBASE_MAPPING, PcVal);
  GPU_LOG (("gpu-probe: start: page catalogue %08x, SYS_BUS_SECURE %08x, range %llx / %llx, ACE %llx\n",
    GPU_R32 (GPU_RGX + RGX_CR_MMU_CBASE_MAPPING), GPU_R32 (GPU_RGX + RGX_CR_SYS_BUS_SECURE),
    GpuFwR64 (RGX_CR_MMU_PAGE_SIZE_RANGE_ONE), GpuFwR64 (RGX_CR_MMU_PAGE_SIZE_RANGE_ONE + 24), GpuFwR64 (RGX_CR_ACE_CTRL)));
  GPU_BARRIER ();

  GPU_STALL (10);
  GpuRgxW64 (RGX_CR_SOFT_RESET, 0);
  GPU_STALL (10);

  if (Slave) {
    GpuFwMemProbe (Fw);
    BOOLEAN Ok = GpuMetaWrite (GM_SYSC_JTAG_THREAD, META_CR_SYSC_JTAG_THREAD_PRIV_EN);
    Ok = Ok && GpuFwMetaCoreWrite (PC_ACCESS (0), RGXFW_BOOTLDR_META_ADDR | META_MEM_GLOBAL_RANGE_BIT);
    Ok = Ok && GpuMetaWrite (META_CR_TXPRIVEXT, META_CR_TXPRIVEXT_MINIM_EN);
    Ok = Ok && GpuMetaWrite (META_CR_T0ENABLE_OFFSET, META_CR_TXENABLE_ENABLE_BIT);
    GPU_LOG (("gpu-probe: slave boot: PC set and thread 0 enabled: %a\n", Ok ? "ok" : "slave port timeout"));
  }
  GpuFwLogBoot (Fw, "just started");

  for (UINT32 t = 0; t < TimeoutMs; t++) {
    if (*(volatile IMG_BOOL *)&Fw->SysInit->bFirmwareStarted) {
      GpuFwLogBoot (Fw, "firmware started");
      GPU_LOG (("gpu-probe: after %u ms; compat checks updated %u, FW BVNC %llx, build options %08x\n", t,
        Fw->OsInit->sRGXCompChecks.bUpdated, Fw->OsInit->sRGXCompChecks.sFWBVNC.ui64BVNC,
        Fw->OsInit->sRGXCompChecks.ui32BuildOptions));
      return TRUE;
    }
    if (t == 10 || t == 200) {
      GpuFwLogBoot (Fw, "waiting");
    }
    GPU_STALL (1000);
  }
  GpuFwLogBoot (Fw, "timeout");
  GpuFwLogShared (Fw);
  GpuFwBusState ("after timeout", FALSE);
  return FALSE;
}

STATIC VOID
GpuFwLogStopped (GPU_FW *Fw)
{
  STATIC CONST CHAR8 *CONST Name[] = { "D0", "D1", "A0", "A1" };
  STATIC CONST UINT32 Unit[] = { META_CR_TXUD0_ID, META_CR_TXUD1_ID, META_CR_TXUA0_ID, META_CR_TXUA1_ID };
  GpuFwLogShared (Fw);
  for (UINT32 i = 24; i-- > 0;) {
    IMG_UINT32 At = (Fw->KccbCtl->ui32WriteOffset - 1 - i) & Fw->KccbCtl->ui32WrapMask;
    CONST volatile IMG_UINT32 *W = (CONST volatile IMG_UINT32 *)(Fw->Kccb + At * Fw->KccbCtl->ui32CmdSize);
    GPU_LOG (("gpu-probe:   command %u: %08x %08x %08x %08x %08x %08x, answer %x\n", At, W[0], W[1], W[2], W[3], W[4], W[5],
              Fw->KccbRtn[At]));
  }
  for (UINT32 u = 0; u < 4; u++) {
    for (UINT32 b = 0; b < (u < 2 ? 16u : 8u); b += 8) {
      UINT32 V[8];
      for (UINT32 i = 0; i < 8; i++) {
        GpuFwMetaCoreRead (META_CR_CORE_REG (0, b + i, Unit[u]), &V[i]);
      }
      GPU_LOG (("gpu-probe:   stopped %a.%u: %08x %08x %08x %08x %08x %08x %08x %08x\n", Name[u], b,
                V[0], V[1], V[2], V[3], V[4], V[5], V[6], V[7]));
    }
  }
}

STATIC VOID
GpuFwLogMeta (CONST CHAR8 *What, UINT32 Addr, UINT32 Words)
{
  for (UINT32 i = 0; i < Words; i += 8) {
    UINT32 V[8];
    for (UINT32 k = 0; k < 8; k++) {
      V[k] = 0xDEADDEAD;
      GpuMetaRead (Addr + (i + k) * 4, &V[k]);
    }
    GPU_LOG (("gpu-probe:   %a %08x: %08x %08x %08x %08x %08x %08x %08x %08x\n", What, Addr + i * 4,
              V[0], V[1], V[2], V[3], V[4], V[5], V[6], V[7]));
  }
}

STATIC UINT32 mGpuFwResumes = 0;
STATIC UINT32 mGpuFwNoResume = 0;
STATIC volatile UINT32 *(*mGpuFwRecipe) (VOID) = NULL;

STATIC VOID
GpuFwStep (UINT32 Op, UINT32 A, UINT32 B)
{
  STATIC UINT32 Pc[64], Ev[64];
  switch (Op) {
  case 1: GpuFwMetaCoreWrite (A, B); break;
  case 2: GpuMetaWrite (A, B); break;
  case 3: GPU_W32 (GPU_RGX + (A & 0xFFFFC), B); break;
  case 4: GpuFwMetaCoreWrite (A, GPU_R32 (GPU_RGX + RGX_CR_EVENT_STATUS)); break;
  case 5: GPU_STALL (B > 1000 ? 1000 : B); break;
  case 6: GPU_W32 (GPU_RGX + RGX_CR_MTS_SCHEDULE, B); break;
  case 7:
    B = B > 64 ? 64 : B;
    for (UINT32 i = 0; i < B; i++) {
      Pc[i] = ~0u;
      GpuFwMetaCoreRead (META_CR_THR0_PC, &Pc[i]);
      Ev[i] = GPU_R32 (GPU_RGX + RGX_CR_EVENT_STATUS);
    }
    for (UINT32 i = 0; i + 4 <= B; i += 4) {
      GPU_LOG (("gpu-probe:   went %08x/%08x %08x/%08x %08x/%08x %08x/%08x\n", Pc[i], Ev[i], Pc[i + 1], Ev[i + 1],
                Pc[i + 2], Ev[i + 2], Pc[i + 3], Ev[i + 3]));
    }
    break;
  case 8: GpuFwLogMeta ("step", A, B > 256 ? 256 : B); break;
  default: break;
  }
}

STATIC BOOLEAN
GpuFwResume (GPU_FW *Fw)
{
  UINT32 Pc = ~0u, Pcx = 0, Rtp = 0, St = 0, En = 0;

  if (mGpuFwNoResume || !GpuFwMetaCoreRead (META_CR_THR0_PC, &Pc) || !GpuFwMetaCoreRead (META_CR_THR0_PCX, &Pcx) ||
      !GpuFwMetaCoreRead (META_CR_CORE_REG (0, 4, META_CR_TXUD1_ID), &Rtp) || !GpuMetaRead (META_CR_T0STATUS_OFFSET, &St)) {
    return FALSE;
  }
  if (mGpuFwResumes < 6) {
    GpuFwLogMeta ("sees", 0x82000000, 80);
    GpuFwLogMeta ("sees", 0x38883000, 16);
    GpuFwLogMeta ("sees", META_CR_CTRLREG_BASE (0U), 64);
  }
  if (Pc != 0 || (St & 0x10000) == 0 || (Rtp & 1) != 0 || Rtp < RGXFW_BOOTLDR_META_ADDR ||
      Rtp >= RGXFW_BOOTLDR_META_ADDR + Fw->Size[GPU_FW_CODE]) {
    GPU_LOG (("gpu-probe: stopped at %08x, status %08x, return address %08x: can't go on from there\n", Pc, St, Rtp));
    return FALSE;
  }
  volatile UINT32 *Do = mGpuFwRecipe != NULL ? mGpuFwRecipe () : NULL;
  GPU_LOG (("gpu-probe: stopped with events %08x, triggers %08x\n", GPU_R32 (GPU_RGX + RGX_CR_EVENT_STATUS), St));
  if (Do != NULL && Do[0] != 0) {
    for (UINT32 i = 0; i < Do[0] && i < 32; i++) {
      GpuFwStep (Do[1 + i * 3], Do[2 + i * 3], Do[3 + i * 3]);
    }
  } else if (!GpuFwMetaCoreWrite (META_CR_THR0_PC, Rtp) || !GpuMetaWrite (META_CR_T0STATUS_OFFSET, St & ~0x00FC0000u) ||
      !GpuMetaWrite (META_CR_T0ENABLE_OFFSET, META_CR_TXENABLE_ENABLE_BIT)) {
    GPU_LOG (("gpu-probe: resume: the slave port doesn't answer\n"));
    return FALSE;
  }
  GPU_STALL (50);
  GPU_W32 (GPU_RGX + RGX_CR_MTS_SCHEDULE, RGXFWIF_DM_GP & ~RGX_CR_MTS_SCHEDULE_DM_CLRMSK);
  GPU_BARRIER ();
  for (UINT32 i = 0; i < 100 && Fw->KccbCtl->ui32ReadOffset != Fw->KccbCtl->ui32WriteOffset; i++) {
    GPU_STALL (10);
  }
  GpuMetaRead (META_CR_T0ENABLE_OFFSET, &En);
  GpuMetaRead (META_CR_T0STATUS_OFFSET, &St);
  GpuFwMetaCoreRead (META_CR_THR0_PC, &Pc);
  mGpuFwResumes++;
  GPU_LOG (("gpu-probe: RESUME %u at %08x: %a; T0ENABLE %08x T0STATUS %08x PC %08x PCX was %08x, kCCB write %u read %u, events %08x\n",
            mGpuFwResumes, Rtp, (En & META_CR_TXENABLE_ENABLE_BIT) ? "running" : "stopped again", En, St, Pc, Pcx,
            Fw->KccbCtl->ui32WriteOffset, Fw->KccbCtl->ui32ReadOffset, GPU_R32 (GPU_RGX + RGX_CR_EVENT_STATUS)));
  return (En & META_CR_TXENABLE_ENABLE_BIT) != 0;
}

STATIC BOOLEAN
GpuFwStopped (GPU_FW *Fw)
{
  for (UINT32 i = 0; i < 2 && !Fw->Dead; i++) {
    UINT32 En = META_CR_TXENABLE_ENABLE_BIT;
    if (!GpuMetaRead (META_CR_T0ENABLE_OFFSET, &En) || (En & META_CR_TXENABLE_ENABLE_BIT)) {
      return FALSE;
    }
    if (i == 1) {
      GPU_LOG (("gpu-probe: the firmware's processor STOPPED (T0ENABLE %08x): kCCB write %u read %u\n", En,
                Fw->KccbCtl->ui32WriteOffset, Fw->KccbCtl->ui32ReadOffset));
      if (mGpuFwResumes < 6) {
        GpuFwLogStopped (Fw);
      }
      if (GpuFwResume (Fw)) {
        return FALSE;
      }
      Fw->Dead = TRUE;
    }
    GPU_STALL (10);
  }
  return Fw->Dead;
}

STATIC UINT32 mGpuFwNoWait = 0;

STATIC VOID
GpuFwJobKicked (volatile IMG_UINT32 *Sync, UINT32 Val)
{
  for (UINT32 i = 0; i < mGpuFwNJobs;) {
    if ((INT32)(*mGpuFwJobs[i].Sync - mGpuFwJobs[i].Val) >= 0 || mGpuFwJobs[i].Sync == Sync) {
      mGpuFwJobs[i] = mGpuFwJobs[--mGpuFwNJobs];
    } else {
      i++;
    }
  }
  if (mGpuFwNJobs < 64) {
    mGpuFwJobs[mGpuFwNJobs].Sync = Sync;
    mGpuFwJobs[mGpuFwNJobs++].Val = Val;
  }
}

STATIC BOOLEAN (*mGpuFwYield) (VOID) = NULL;

STATIC BOOLEAN
GpuFwJobsIdle (VOID)
{
  UINT32 Us = 0, Spin = 0;

  if (mGpuFwNoWait) {
    mGpuFwNJobs = 0;
  }
  while (mGpuFwNJobs != 0) {
    if ((INT32)(*mGpuFwJobs[0].Sync - mGpuFwJobs[0].Val) >= 0) {
      mGpuFwJobs[0] = mGpuFwJobs[--mGpuFwNJobs];
    } else if (Us >= 300000) {
      GPU_LOG (("gpu-probe: cleanup: %u jobs still running after 300 ms, not waited for (first: sync %u, wanted %u)\n",
                mGpuFwNJobs, *mGpuFwJobs[0].Sync, mGpuFwJobs[0].Val));
      mGpuFwNJobs = 0;
    } else if (Spin == 200 && mGpuFwYield != NULL) {
      if (!mGpuFwYield ()) {
        return FALSE;
      }
      Us  += 1000;
      Spin = 0;
    } else {
      GPU_STALL (10);
      Us += 10;
      Spin++;
    }
  }
  return TRUE;
}

STATIC IMG_UINT32
GpuFwSendCmd (GPU_FW *Fw, CONST RGXFWIF_KCCB_CMD *Cmd)
{
  RGXFWIF_CCB_CTL *Ctl = Fw->KccbCtl;
  IMG_UINT32 Woff = Ctl->ui32WriteOffset;
  IMG_UINT32 Next = (Woff + 1) & Ctl->ui32WrapMask;

  if (Fw->Dead) {
    return ~0u;
  }
  if (Next == Ctl->ui32ReadOffset) {
    GPU_LOG (("gpu-probe: kernel CCB full (write %u read %u)\n", Woff, Ctl->ui32ReadOffset));
    return ~0u;
  }
  GPU_MEMCPY (Fw->Kccb + Woff * Ctl->ui32CmdSize, Cmd, sizeof (*Cmd));
  Fw->KccbRtn[Woff] = RGXFWIF_KCCB_RTN_SLOT_NO_RESPONSE;
  GPU_BARRIER ();
  Ctl->ui32WriteOffset = Next;
  (VOID)Ctl->ui32WriteOffset;
  GPU_BARRIER ();
  GPU_W32 (GPU_RGX + RGX_CR_MTS_SCHEDULE, RGXFWIF_DM_GP & ~RGX_CR_MTS_SCHEDULE_DM_CLRMSK);
  GPU_BARRIER ();
  return Woff;
}

STATIC BOOLEAN
GpuFwWaitCmd (GPU_FW *Fw, IMG_UINT32 Slot, BOOLEAN WantSlot, UINT32 TimeoutMs, CONST CHAR8 *What)
{
  UINT32 t;

  for (t = 0; t <= TimeoutMs * 100; t++) {
    if (Fw->KccbCtl->ui32ReadOffset == Fw->KccbCtl->ui32WriteOffset &&
        (!WantSlot || (Fw->KccbRtn[Slot] & RGXFWIF_KCCB_RTN_SLOT_CMD_EXECUTED))) {
      break;
    }
    if (t % 500 == 499 && GpuFwStopped (Fw)) {
      return FALSE;
    }
    GPU_STALL (10);
  }
  if (What == NULL && t <= TimeoutMs * 100) {
    return TRUE;
  }
  GPU_LOG (("gpu-probe: %a: %a after %u us; kCCB write %u read %u, return slot %x, IRQ_OS0 %08x, FW interrupts %u\n",
            What != NULL ? What : "command", t <= TimeoutMs * 100 ? "done" : "TIMEOUT", t * 10, Fw->KccbCtl->ui32WriteOffset,
            Fw->KccbCtl->ui32ReadOffset, Fw->KccbRtn[Slot], GPU_R32 (GPU_RGX + RGX_CR_IRQ_OS0_EVENT_STATUS),
            Fw->OsData->aui32InterruptCount[0]));
  return t <= TimeoutMs * 100;
}

STATIC BOOLEAN
GpuFwHealthCheck (GPU_FW *Fw)
{
  RGXFWIF_KCCB_CMD Cmd;
  IMG_UINT32 Slot;

  GPU_LOG (("gpu-probe: connection fw %u os %u, FWCCB write %u read %u\n", Fw->Conn->eConnectionFwState,
            Fw->Conn->eConnectionOsState, Fw->FwccbCtl->ui32WriteOffset, Fw->FwccbCtl->ui32ReadOffset));
  GPU_MEMSET (&Cmd, 0, sizeof (Cmd));
  Cmd.eCmdType = RGXFWIF_KCCB_CMD_HEALTH_CHECK;
  if ((Slot = GpuFwSendCmd (Fw, &Cmd)) == ~0u) {
    return FALSE;
  }
  return GpuFwWaitCmd (Fw, Slot, FALSE, 500, "health check");
}

STATIC BOOLEAN
GpuFwMmuInvalidate (GPU_FW *Fw, IMG_UINT32 Flags)
{
  RGXFWIF_KCCB_CMD Cmd;
  IMG_UINT32 Slot, Val = Fw->MmuSyncNext++;
  UINT32 t;

  GPU_MEMSET (&Cmd, 0, sizeof (Cmd));
  Cmd.eCmdType = RGXFWIF_KCCB_CMD_MMUCACHE;
  Cmd.uCmdData.sMMUCacheData.ui32CacheFlags = Flags;
  Cmd.uCmdData.sMMUCacheData.sMMUCacheSync.ui32Addr = Fw->MmuSyncAddr;
  Cmd.uCmdData.sMMUCacheData.ui32MMUCacheSyncUpdateValue = Val;
  if ((Slot = GpuFwSendCmd (Fw, &Cmd)) == ~0u) {
    return FALSE;
  }
  GpuFwWaitCmd (Fw, Slot, FALSE, 500, NULL);
  for (t = 0; t < 50000 && *Fw->MmuSync != Val && !Fw->Dead; t++) {
    GPU_STALL (10);
  }
  if (*Fw->MmuSync != Val || t > 100) {
    GPU_LOG (("gpu-probe: MMU cache invalidate (flags %x): sync %u, wanted %u, after %u us\n", Flags, *Fw->MmuSync, Val,
              t * 10));
  }
  return *Fw->MmuSync == Val;
}

STATIC IMG_UINT32
GpuFwDrainFwccb (GPU_FW *Fw)
{
  RGXFWIF_CCB_CTL *Ctl = Fw->FwccbCtl;
  IMG_UINT32 n = 0;

  while (Ctl->ui32ReadOffset != Ctl->ui32WriteOffset && n < 64) {
    CONST RGXFWIF_FWCCB_CMD *Cmd = (CONST RGXFWIF_FWCCB_CMD *)(Fw->Fwccb + Ctl->ui32ReadOffset * Ctl->ui32CmdSize);
    GPU_LOG (("gpu-probe: firmware message %u (type %x)\n", (IMG_UINT32)Cmd->eCmdType & 0xFFFF, (IMG_UINT32)Cmd->eCmdType));
    Ctl->ui32ReadOffset = (Ctl->ui32ReadOffset + 1) & Ctl->ui32WrapMask;
    n++;
  }
  GPU_BARRIER ();
  Fw->FwccbMsgs += n;
  return n;
}

STATIC VOID
GpuFwDumpTrace (GPU_FW *Fw, IMG_UINT32 MaxEntries)
{
  GpuFwLogBoot (Fw, "dump");
  if (Fw->HwrInfo != NULL) {
    CONST RGXFWIF_HWRINFOBUF *H = Fw->HwrInfo;
    GPU_LOG (("gpu-probe: HWR counter %u, write index %u, per DM lockups/overruns/false: %u/%u/%u %u/%u/%u %u/%u/%u %u/%u/%u\n",
      H->ui32HwrCounter, H->ui32WriteIndex,
      H->aui32HwrDmLockedUpCount[0], H->aui32HwrDmOverranCount[0], H->aui32HwrDmFalseDetectCount[0],
      H->aui32HwrDmLockedUpCount[1], H->aui32HwrDmOverranCount[1], H->aui32HwrDmFalseDetectCount[1],
      H->aui32HwrDmLockedUpCount[2], H->aui32HwrDmOverranCount[2], H->aui32HwrDmFalseDetectCount[2],
      H->aui32HwrDmLockedUpCount[3], H->aui32HwrDmOverranCount[3], H->aui32HwrDmFalseDetectCount[3]));
    for (IMG_UINT32 i = 0; i < RGXFWIF_HWINFO_MAX; i++) {
      CONST RGX_HWRINFO *R = &H->sHWRInfo[i];
      if (R->eHWRType == 0 && R->ui32HWRNumber == 0) continue;
      GPU_LOG (("gpu-probe: HWR %u: type %u DM %u, HWRT data %08x, event status %08x, flags %x, MMU status %llx %llx, PC %llx\n",
        R->ui32HWRNumber, (UINT32)R->eHWRType, (UINT32)R->eDM, R->ui32ActiveHWRTData, R->ui32EventStatus,
        R->ui32HWRRecoveryFlags, R->uHWRData.sMMUInfo.aui64MMUStatus[0], R->uHWRData.sMMUInfo.aui64MMUStatus[1],
        R->uHWRData.sMMUInfo.ui64PCAddress));
    }
  }
  for (IMG_UINT32 t = 0; t < RGXFW_THREAD_NUM; t++) {
    volatile IMG_UINT32 *W = Fw->Trace[t];
    IMG_UINT32 Ptr = Fw->TraceBuf->sTraceBuf[t].ui32TracePointer % GPU_FW_TRACE_DWORDS;
    IMG_UINT32 Total = 0, Skip, i, n;

    if (W == NULL) {
      continue;
    }
    for (i = 0, n = 0; n < GPU_FW_TRACE_DWORDS; ) {
      IMG_UINT32 Id = W[(Ptr + n) % GPU_FW_TRACE_DWORDS];
      if ((Id & 0xFFF00000u) != 0x70000000u) { n++; continue; }
      Total++;
      n += 3 + ((Id >> 16) & 0xF);
    }
    GPU_LOG (("gpu-probe: firmware trace thread %u: pointer %u, %u entries\n", t, Ptr, Total));
    Skip = Total > MaxEntries ? Total - MaxEntries : 0;
    for (i = 0, n = 0; n < GPU_FW_TRACE_DWORDS; ) {
      IMG_UINT32 Id = W[(Ptr + n) % GPU_FW_TRACE_DWORDS], Np = (Id >> 16) & 0xF, a[15], k;
      if ((Id & 0xFFF00000u) != 0x70000000u) { n++; continue; }
      if (i++ >= Skip) {
        for (k = 0; k < 15; k++) {
          a[k] = k < Np ? W[(Ptr + n + 3 + k) % GPU_FW_TRACE_DWORDS] : 0;
        }
        GPU_LOG (("gpu-probe: fwtrace %u %08x %08x%08x %x %x %x %x %x %x %x %x\n", t, Id,
                  W[(Ptr + n + 1) % GPU_FW_TRACE_DWORDS], W[(Ptr + n + 2) % GPU_FW_TRACE_DWORDS],
                  a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]));
      }
      n += 3 + Np;
    }
  }
}

STATIC BOOLEAN
GpuFwPowerOffReq (GPU_FW *Fw)
{
  RGXFWIF_KCCB_CMD Cmd;
  IMG_UINT32 Slot;
  UINT32 t;

  *Fw->PowSync = 0;
  GPU_MEMSET (&Cmd, 0, sizeof (Cmd));
  Cmd.eCmdType = RGXFWIF_KCCB_CMD_POW;
  Cmd.uCmdData.sPowData.ePowType = RGXFWIF_POW_OFF_REQ;
  Cmd.uCmdData.sPowData.uPowerReqData.bForced = IMG_FALSE;
  GPU_LOG (("gpu-probe: power-off request, pow state before %u\n", (UINT32)Fw->SysData->ePowState));
  if ((Slot = GpuFwSendCmd (Fw, &Cmd)) == ~0u) {
    return FALSE;
  }
  GpuFwWaitCmd (Fw, Slot, FALSE, 500, "power-off request");
  for (t = 0; t < 5000 && *Fw->PowSync != 1 && Fw->SysData->ePowState != RGXFWIF_POW_OFF; t++) {
    GPU_STALL (100);
  }
  GPU_LOG (("gpu-probe: power-off ack: sync %u after %u us, pow state %u (OFF is %u), JONES_IDLE %08x SLC_IDLE %08x\n",
            *Fw->PowSync, t * 100, Fw->SysData->ePowState, RGXFWIF_POW_OFF, GPU_R32 (GPU_RGX + RGX_CR_JONES_IDLE),
            GPU_R32 (GPU_RGX + RGX_CR_SLC_IDLE)));
  return Fw->SysData->ePowState == RGXFWIF_POW_OFF;
}

STATIC VOID
GpuFwStop (VOID)
{
  GpuRgxW64 (RGX_CR_SOFT_RESET, GR_SR_JONES_ALL | GR_SR_EXTRA);
  GPU_W32 (GPU_MFG_RPC + 0x1040, 0x00050005);
}

STATIC BOOLEAN
GpuFwCleanup (GPU_FW *Fw, RGXFWIF_CLEANUP_TYPE Type, IMG_UINT32 Addr)
{
  RGXFWIF_KCCB_CMD Cmd;
  IMG_UINT32 Slot, Rtn = 0, Try;

  for (Try = 0; Try < 200 && !Fw->Dead; Try++) {
    if (!GpuFwJobsIdle ()) {
      return FALSE;
    }
    if (mGpuFwSettle & 2) {
      return FALSE;
    }
    if (mGpuFwSettle & 1) {
      for (UINT32 Us = 0; Us < 2000 && GPU_R32 (GPU_RGX + RGX_CR_EVENT_STATUS) != 0; Us += 10) {
        GPU_STALL (10);
      }
      GPU_STALL (100);
      GPU_MEMSET (&Cmd, 0, sizeof (Cmd));
      Cmd.eCmdType = RGXFWIF_KCCB_CMD_HEALTH_CHECK;
      if ((Slot = GpuFwSendCmd (Fw, &Cmd)) != ~0u) {
        GpuFwWaitCmd (Fw, Slot, FALSE, 100, NULL);
      }
    }
    GPU_MEMSET (&Cmd, 0, sizeof (Cmd));
    Cmd.eCmdType = RGXFWIF_KCCB_CMD_CLEANUP;
    Cmd.uCmdData.sCleanupData.eCleanupType = Type;
    Cmd.uCmdData.sCleanupData.uCleanupData.psContext.ui32Addr = Addr;
    if ((Slot = GpuFwSendCmd (Fw, &Cmd)) != ~0u) {
      GpuFwWaitCmd (Fw, Slot, TRUE, 100, NULL);
      Rtn = Fw->KccbRtn[Slot];
      if ((Rtn & RGXFWIF_KCCB_RTN_SLOT_CMD_EXECUTED) && !(Rtn & RGXFWIF_KCCB_RTN_SLOT_CLEANUP_BUSY)) {
        return TRUE;
      }
    }
    GPU_STALL (1000);
  }
  GPU_LOG (("gpu-probe: cleanup of %x (type %u) not done: return slot %x\n", Addr, (IMG_UINT32)Type, Rtn));
  return FALSE;
}
