/**
  MT6855 RAM ranges. DRAM is one contiguous block starting at 0x40000000.
  The cancunn 8GB model reports memory reg <0x0 0x40000000 0x2 0x00000000>.
  TODO: read the size from the LK-provided DTB so 12GB/16GB variants work too.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <Uefi.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/RamManagerLib.h>

#define MT6855_RAM_SIZE  0x200000000ULL

EFI_STATUS
GetUsableMemoryRanges (
  OUT EFI_MEMORY_RANGE **Range,
  OUT UINT8             *RangeCount)
{
  EFI_MEMORY_RANGE *LocalRange = AllocateZeroPool (sizeof (EFI_MEMORY_RANGE));
  if (LocalRange == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  LocalRange->Address = FixedPcdGet64 (PcdSystemMemoryBase);
  LocalRange->Length  = MT6855_RAM_SIZE;

  *Range      = LocalRange;
  *RangeCount = 1;
  return EFI_SUCCESS;
}
