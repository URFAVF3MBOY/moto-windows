/* SPDX-License-Identifier: BSD-2-Clause-Patent */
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
