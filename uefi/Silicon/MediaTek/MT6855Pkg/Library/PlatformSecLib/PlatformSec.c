/**
  MT6855 SEC platform init.
  The TOPRGU watchdog on MT6855 is at 0x1C007000 ("mediatek,mt6855-wdt").
  LK leaves it running, so it has to be disabled or the phone resets about 30s into UEFI.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <Library/IoLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/PlatformSecLib.h>

#define WDT_MODE_KEY  0x22000000

VOID
PlatformInitialize ()
{
  EFI_STATUS                   Status;
  EFI_MEMORY_REGION_DESCRIPTOR WDogRegion;

  Status = LocateMemoryRegionByName ("WatchDog Timer", &WDogRegion);
  if (!EFI_ERROR (Status)) {
    MmioWrite32 (WDogRegion.Address, WDT_MODE_KEY);
  }
}
