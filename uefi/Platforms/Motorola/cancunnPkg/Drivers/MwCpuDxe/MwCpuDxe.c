/** @file
  MwCpuDxe - CPU frequency (MediaTek cpufreq-hw) for Windows.

  On MT6855 the CPU clocks and voltages are run by the MCUPM firmware; the OS only picks an entry of a table in
  CSRAM (Linux drivers/cpufreq/mediatek-cpufreq-hw.c). Two performance domains: L = cpu0-5 (Cortex-A55) at
  0x0011BC10, B = cpu6-7 (Cortex-A78) at 0x0011BD30. Per domain: frequency table at +0 (32 x u32, bits 11:0 MHz,
  index 0 fastest, ends where an entry repeats), ENABLE +0x84 (write 1), PERF_STATE +0x88 (table index),
  HW_STATE +0x8C (bit 0 cpufreq hw on, bit 1 SVS on).

  LK leaves the L domain enabled at its top entry (2000 MHz) but the B domain disabled at 1250 MHz (index 10).
  Every boot this driver enables B and puts it at BIG_INDEX (0 = 2200 MHz; the CCI clock follows, 1340 ->
  1540 MHz). Windows has no CPU frequency control of its own, so the speed stays fixed from here on.
  CPU PLLs (MCUSYS 0x1000C000 +0x20C L, +0x21C B, +0x23C CCI): MHz = 26 * pcw[21:0] / 2^14 >> postdiv[26:24].

  Probe: when Android left "MWCPUPRB" at 0x200000000 (tools/cpu/cpuprobe.sh): logs both domains as LK left them,
  measures cpu0's clock with a countdown loop timed by the generic timer, enables the hardware, then steps the L
  domain through a few table entries and measures each, sets B too and reads it back, and puts everything back the
  way it was. The marker becomes "MWCPUDNE"; MwUfsDxe then warm-resets to Android and readlog.sh shows the log.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>

#define DOM_L        0x0011BC10UL
#define DOM_B        0x0011BD30UL
#define LUT_MAX      32
#define REG_ENABLE   0x84
#define REG_PERF     0x88
#define REG_HW       0x8C
#define REG_LATENCY  0x114
#define MCUSYS_PLL   0x1000C000UL

#define BIG_INDEX    0

#define LOG(...)  DEBUG ((EFI_D_WARN, __VA_ARGS__))

STATIC
UINT32
PllMhz (
  UINT32  Off
  )
{
  UINT32  Con = MmioRead32 (MCUSYS_PLL + Off);

  return (UINT32)(((26ULL * (Con & 0x3FFFFF) + 8192) >> 14) >> ((Con >> 24) & 7));
}

typedef struct {
  CONST CHAR8  *Name;
  UINTN        Base;
  UINT32       Mhz[LUT_MAX];
  UINT32       Count;
} DOMAIN;

STATIC DOMAIN  mDom[2] = { { "L", DOM_L }, { "B", DOM_B } };

STATIC
VOID
ReadTable (
  DOMAIN  *D
  )
{
  UINT32  Prev = 0xFFFFFFFF;

  D->Count = 0;
  for (UINT32 i = 0; i < LUT_MAX; i++) {
    UINT32  F = MmioRead32 (D->Base + 4 * i) & 0xFFF;
    if (F == Prev) {
      break;
    }

    D->Mhz[D->Count++] = F;
    Prev               = F;
  }
}

STATIC
VOID
LogDomain (
  CONST CHAR8  *When,
  DOMAIN       *D
  )
{
  LOG ("MwCpu: %a %a: enable %x perf %u hw %x latency %u us, %u entries:", When, D->Name,
    MmioRead32 (D->Base + REG_ENABLE), MmioRead32 (D->Base + REG_PERF), MmioRead32 (D->Base + REG_HW),
    MmioRead32 (D->Base + REG_LATENCY), D->Count);
  for (UINT32 i = 0; i < D->Count; i++) {
    LOG (" %u", D->Mhz[i]);
  }

  LOG ("\n");
}

STATIC
UINT32
MeasureMhz (
  VOID
  )
{
  UINT64  Loops = 20000000;
  UINT64  T0    = GetPerformanceCounter ();
  UINT64  N     = Loops;

  __asm__ volatile ("1: subs %0, %0, #1\n b.ne 1b\n" : "+r" (N) :: "cc");
  UINT64  Ns = GetTimeInNanoSecond (GetPerformanceCounter () - T0);

  return Ns ? (UINT32)(Loops * 2000 / Ns) : 0;
}

STATIC
BOOLEAN
Enable (
  DOMAIN  *D
  )
{
  MmioWrite32 (D->Base + REG_ENABLE, 1);
  for (UINT32 i = 0; i < 300; i++) {
    if ((MmioRead32 (D->Base + REG_HW) & 3) == 3) {
      return TRUE;
    }

    MicroSecondDelay (1000);
  }

  LOG ("MwCpu: %a: hw state %x after enable (want 3)\n", D->Name, MmioRead32 (D->Base + REG_HW));
  return (MmioRead32 (D->Base + REG_HW) & 1) != 0;
}

STATIC
VOID
SetIndex (
  DOMAIN  *D,
  UINT32  Index
  )
{
  MmioWrite32 (D->Base + REG_PERF, Index);
  MicroSecondDelay (5000);
}

STATIC
VOID
Probe (
  VOID
  )
{
  UINT32  OrigEnable[2], OrigPerf[2];

  for (UINT32 d = 0; d < 2; d++) {
    ReadTable (&mDom[d]);
    LogDomain ("as found", &mDom[d]);
    OrigEnable[d] = MmioRead32 (mDom[d].Base + REG_ENABLE);
    OrigPerf[d]   = MmioRead32 (mDom[d].Base + REG_PERF);
  }

  LOG ("MwCpu: PLL L %u B %u CCI %u MHz\n", PllMhz (0x20C), PllMhz (0x21C), PllMhz (0x23C));
  LOG ("MwCpu: cpu0 as found: %u MHz (loop)\n", MeasureMhz ());

  if ((mDom[0].Count < 2) || (mDom[0].Count > LUT_MAX) || (mDom[0].Mhz[0] < 500) || (mDom[0].Mhz[0] > 3500)) {
    LOG ("MwCpu: L table doesn't look valid, not touching anything\n");
    return;
  }

  for (UINT32 d = 0; d < 2; d++) {
    LOG ("MwCpu: %a enable: %a\n", mDom[d].Name, Enable (&mDom[d]) ? "ok" : "FAILED");
  }

  UINT32  Steps[3] = { mDom[0].Count - 1, mDom[0].Count / 2, 0 };
  for (UINT32 s = 0; s < 3; s++) {
    SetIndex (&mDom[0], Steps[s]);
    LOG ("MwCpu: L index %u (%u MHz): perf reads %u, cpu0 %u MHz (loop)\n", Steps[s], mDom[0].Mhz[Steps[s]],
      MmioRead32 (mDom[0].Base + REG_PERF), MeasureMhz ());
  }

  if (mDom[1].Count >= 2) {
    SetIndex (&mDom[1], 0);
    LOG ("MwCpu: B index 0 (%u MHz): perf reads %u, hw %x\n", mDom[1].Mhz[0], MmioRead32 (mDom[1].Base + REG_PERF),
      MmioRead32 (mDom[1].Base + REG_HW));
  }

  LOG ("MwCpu: PLL L %u B %u CCI %u MHz (fastest)\n", PllMhz (0x20C), PllMhz (0x21C), PllMhz (0x23C));

  for (UINT32 d = 0; d < 2; d++) {
    MmioWrite32 (mDom[d].Base + REG_PERF, OrigPerf[d]);
    MicroSecondDelay (5000);
    MmioWrite32 (mDom[d].Base + REG_ENABLE, OrigEnable[d]);
    LogDomain ("restored", &mDom[d]);
  }

  LOG ("MwCpu: cpu0 restored: %u MHz (loop)\n", MeasureMhz ());
}

EFI_STATUS
EFIAPI
MwCpuEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  UINT8  *Mark = (UINT8 *)(UINTN)0x200000000ULL;

  if (CompareMem (Mark, "MWCPUPRB", 8) != 0) {
    ReadTable (&mDom[1]);
    if ((mDom[1].Count < 2) || (mDom[1].Mhz[0] < 1000) || (mDom[1].Mhz[0] > 3500)) {
      LOG ("MwCpu: B table doesn't look valid, leaving the big cores at %u MHz\n", PllMhz (0x21C));
      return EFI_SUCCESS;
    }

    UINT32  Before = PllMhz (0x21C);
    BOOLEAN On     = Enable (&mDom[1]);
    SetIndex (&mDom[1], BIG_INDEX);
    LOG ("MwCpu: big cores %u -> %u MHz (table %u MHz, enable %a), little %u MHz, CCI %u MHz\n", Before,
      PllMhz (0x21C), mDom[1].Mhz[BIG_INDEX], On ? "ok" : "FAILED", PllMhz (0x20C), PllMhz (0x23C));
    return EFI_SUCCESS;
  }

  CopyMem (Mark, "MWCPUDNE", 8);
  WriteBackDataCacheRange (Mark, 32);
  LOG ("MwCpu: CPU frequency probe\n");
  Probe ();
  LOG ("MwCpu: done\n");
  return EFI_SUCCESS;
}
