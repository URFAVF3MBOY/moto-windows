/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define PHYS(pa) ((VOID *)(UINTN)(pa))
#include "ConnsysCore.c"

EFI_STATUS
EFIAPI
MwWifiEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable)
{
  UINT8 *Mark = (UINT8 *)(UINTN)0x200000000ULL;

  UINTN Mode;
  if (CompareMem (Mark, "MWWIFI01", 8) == 0) {
    Mode = 1;
  } else if (CompareMem (Mark, "MWWIFI02", 8) == 0) {
    Mode = 2;
    CopyMem (mPatchSize, Mark + 8, sizeof (mPatchSize));
  } else {
    return EFI_SUCCESS;
  }
  CopyMem (Mark, "MWWIFIDN", 8);
  WriteBackDataCacheRange (Mark, 32);
  DEBUG ((EFI_D_WARN, "wifi-probe: CONNSYS probe, mode %u\n", (UINT32)Mode));
  Probe (Mode);
  DEBUG ((EFI_D_WARN, "wifi-probe: done\n"));
  return EFI_SUCCESS;
}
