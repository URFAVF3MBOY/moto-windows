/** @file
  MwGpuDxe - GPU (PowerVR BXM-8-256) bring-up probe in UEFI.

  Every boot: VGPU (MT6363 VBUCK5) on at 575 mV, for MwGpu.sys in Windows, which doesn't touch the PMIC
  (MwWifiCx uses the same PMIF channel). The rest of the power-on is left to the driver.
  Probe: only when Android left the marker "MWGPUPRB" at 0x200000000 (tools/gpu/gpuprobe.sh). It logs the
  power/clock state as LK left it, powers the GPU on the way GpuCore.c describes (VGPU, AOC, MFG1, MFGPLL at 390 MHz), reads the core id registers and decodes the BVNC (Android's
  driver reports 35.3.408.101), powers MFG2 (shader stacks) and reads again, then switches everything off again.
  The marker becomes "MWGPUDNE"; MwUfsDxe then warm-resets to Android and readlog.sh shows the log.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <Uefi.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>

#define GPU_R32(pa)      MmioRead32 ((UINTN)(pa))
#define GPU_W32(pa, v)   MmioWrite32 ((UINTN)(pa), (v))
#define GPU_STALL(us)    MicroSecondDelay (us)
#define GPU_LOG(x)       DebugPrint (EFI_D_WARN, GPU_LOG_ARGS x)
#define GPU_LOG_ARGS(...) __VA_ARGS__
#include "GpuCore.c"

STATIC
VOID
ReadIds (CONST CHAR8 *When)
{
  UINT32 IdLo  = GPU_R32 (GPU_RGX + 0x18), IdHi = GPU_R32 (GPU_RGX + 0x1C);
  UINT32 PbLo  = GPU_R32 (GPU_RGX + 0x20), PbHi = GPU_R32 (GPU_RGX + 0x24);

  GPU_LOG (("MwGpu: %a: CORE_ID %08x%08x, PBVNC/CORE_REVISION %08x%08x -> BVNC %u.%u.%u.%u, SYS_BUS_SECURE %08x\n",
    When, IdHi, IdLo, PbHi, PbLo, PbHi >> 16, PbHi & 0xFFFF, PbLo >> 16, PbLo & 0xFFFF, GPU_R32 (GPU_RGX + 0xA100)));
  for (UINT32 o = 0; o < 0x40; o += 16) {
    GPU_LOG (("MwGpu:   +%03x: %08x %08x %08x %08x\n", o, GPU_R32 (GPU_RGX + o), GPU_R32 (GPU_RGX + o + 4),
      GPU_R32 (GPU_RGX + o + 8), GPU_R32 (GPU_RGX + o + 12)));
  }
}

STATIC
UINTN
GpuBusSecureSmc (VOID)
{
  ARM_SMC_ARGS Args;
  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = 0xC2000530;
  Args.Arg1 = 1;
  ArmCallSmc (&Args);
  return Args.Arg0;
}

STATIC
VOID
MetaProbe (VOID)
{
  UINT32 Val;

  GPU_LOG (("MwGpu: SYS_BUS_SECURE %08x, writing 0 from the AP\n", GPU_R32 (GPU_RGX + GR_SYS_BUS_SECURE)));
  GPU_W32 (GPU_RGX + GR_SYS_BUS_SECURE, 0);
  GPU_LOG (("MwGpu: SYS_BUS_SECURE after AP write: %08x\n", GPU_R32 (GPU_RGX + GR_SYS_BUS_SECURE)));
  if (GPU_R32 (GPU_RGX + GR_SYS_BUS_SECURE) != 0) {
    UINTN Ret = GpuBusSecureSmc ();
    GPU_LOG (("MwGpu: SMC GPUEB_CONTROL(SET_RGX_BUS_SECURE) = %lx, SYS_BUS_SECURE now %08x\n", (UINT64)Ret,
      GPU_R32 (GPU_RGX + GR_SYS_BUS_SECURE)));
  }

  GpuRgxResetSequence ();
  GPU_W32 (GPU_RGX + GR_META_BOOT, 0);
  GpuRgxW64 (GR_GARTEN_WRAPPER_CFG, 0);
  GPU_STALL (10);
  GpuRgxW64 (GR_SOFT_RESET, 0);
  GPU_STALL (10);
  GPU_LOG (("MwGpu: out of reset: SOFT_RESET %08x%08x META_BOOT %08x SP_CTRL1 %08x\n",
    GPU_R32 (GPU_RGX + GR_SOFT_RESET + 4), GPU_R32 (GPU_RGX + GR_SOFT_RESET), GPU_R32 (GPU_RGX + GR_META_BOOT),
    GPU_R32 (GPU_RGX + GR_META_SP_CTRL1)));

  if (GpuMetaRead (GM_CORE_ID, &Val)) {
    GPU_LOG (("MwGpu: META CORE_ID %08x (version byte %02x, MTP219 = 1e)\n", Val, (Val >> 16) & 0xFF));
  } else {
    GPU_LOG (("MwGpu: META slave port not ready (SP_CTRL1 %08x)\n", GPU_R32 (GPU_RGX + GR_META_SP_CTRL1)));
  }
  if (GpuMetaRead (GM_T0ENABLE, &Val)) {
    GPU_LOG (("MwGpu: META T0ENABLE %08x\n", Val));
  }
  if (GpuMetaRead (GM_TXCLKCTRL, &Val)) {
    GPU_LOG (("MwGpu: META TXCLKCTRL %08x\n", Val));
  }
  if (GpuMetaWrite (GM_SYSC_JTAG_THREAD, 4) && GpuMetaRead (GM_SYSC_JTAG_THREAD, &Val)) {
    GPU_LOG (("MwGpu: META SYSC_JTAG_THREAD after write 4: %08x\n", Val));
  }

  GpuRgxW64 (GR_SOFT_RESET, GR_SR_JONES_ALL | GR_SR_EXTRA);
}

STATIC
VOID
Probe (VOID)
{
  GpuLogState ("as found");
  if (!GpuPowerOn (390)) {
    GpuLogState ("power-on failed");
    GpuPowerOff ();
    GpuLogState ("after off");
    return;
  }
  GpuLogState ("MFG1 on");
  ReadIds ("MFG1 on");

  if (GpuMtcmos (GPU_SPM_MFG2, "MFG2", FALSE, TRUE)) {
    ReadIds ("MFG2 on");
    MetaProbe ();
  }

  GpuPowerOff ();
  GpuLogState ("after off");
}

EFI_STATUS
EFIAPI
MwGpuEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable)
{
  UINT8 *Mark = (UINT8 *)(UINTN)0x200000000ULL;

  if (CompareMem (Mark, "MWGPUPRB", 8) != 0) {
    GpuVgpu (TRUE);
    return EFI_SUCCESS;
  }
  CopyMem (Mark, "MWGPUDNE", 8);
  WriteBackDataCacheRange (Mark, 32);
  DEBUG ((EFI_D_WARN, "MwGpu: GPU probe\n"));
  Probe ();
  DEBUG ((EFI_D_WARN, "MwGpu: done\n"));
  return EFI_SUCCESS;
}
