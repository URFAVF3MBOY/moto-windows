/**
  MwRamDiskDxe - boot a disk image that Android preloaded into RAM.

  Android runs with mem=7G, so it never touches the "WinPE RamDisk" region. A root script
  writes this header at the start of the region, followed by a disk image (FAT, with
  \EFI\BOOT\BOOTAA64.EFI) at DataOffset, then sets the one-shot UEFI flag and reboots:

    struct { CHAR8 Magic[8] = "MWRAMDSK"; UINT64 DataOffset; UINT64 DataSize; UINT64 Reserved; }

  If the header is valid, we register the image with RamDiskDxe and point BootNext at it.
  BDS then expands the device path and starts the removable-media default loader on it.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <Uefi.h>
#include <Guid/GlobalVariable.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/PcdLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/RamDisk.h>

#pragma pack(1)
typedef struct {
  CHAR8  Magic[8];
  UINT64 DataOffset;
  UINT64 DataSize;
  UINT64 Reserved;
} MW_RAMDISK_HEADER;
#pragma pack()

STATIC
VOID
MwColourBands (VOID)
{
  STATIC CONST UINT32 Colours[] = { 0xFFFFFFFF, 0x00FFFFFF, 0xFFFF0000, 0x00FF0000, 0xFF0000FF, 0x80FFFFFF };
  EFI_MEMORY_REGION_DESCRIPTOR Fb;
  UINT32                      *Pixels;
  UINTN                        Width  = FixedPcdGet32 (PcdFrameBufferWidth);
  UINTN                        Height = FixedPcdGet32 (PcdFrameBufferHeight);
  UINTN                        Band   = Height / ARRAY_SIZE (Colours);

  if (EFI_ERROR (LocateMemoryRegionByName ("Display Reserved", &Fb))) {
    return;
  }

  Pixels = (UINT32 *)(UINTN)Fb.Address;
  for (UINTN y = 0; y < Band * ARRAY_SIZE (Colours); y++) {
    for (UINTN x = 0; x < Width; x++) {
      Pixels[y * Width + x] = Colours[y / Band];
    }
  }

  WriteBackDataCacheRange (Pixels, Width * Height * 4);
}

#define OVL_SRC_CON          0x02C
#define OVL_DATAPATH_EXT_CON 0x324
#define OVL_L_CON(n)         (0x030 + 0x20 * (n))
#define OVL_L_ADDR(n)        (0xF40 + 0x20 * (n))
#define OVL_CON_AEN          BIT8

STATIC
VOID
MwOvlDisableAlpha (VOID)
{
  STATIC CONST CHAR8 *Names[] = { "Display OVL0", "Display OVL1_2L" };
  EFI_MEMORY_REGION_DESCRIPTOR Fb;

  if (EFI_ERROR (LocateMemoryRegionByName ("Display Reserved", &Fb))) {
    return;
  }

  for (UINTN i = 0; i < ARRAY_SIZE (Names); i++) {
    EFI_MEMORY_REGION_DESCRIPTOR R;
    if (EFI_ERROR (LocateMemoryRegionByName ((CHAR8 *)Names[i], &R))) {
      continue;
    }

    UINTN  B   = (UINTN)R.Address;
    UINT32 Src = MmioRead32 (B + OVL_SRC_CON);
    UINT32 Ext = MmioRead32 (B + OVL_DATAPATH_EXT_CON);
    DEBUG ((EFI_D_WARN, "MwOvl: %a @%lx SRC_CON=%08x EXT_CON=%08x\n", Names[i], R.Address, Src, Ext));

    for (UINTN n = 0; n < 4; n++) {
      UINT32 Con  = MmioRead32 (B + OVL_L_CON (n));
      UINT32 Addr = MmioRead32 (B + OVL_L_ADDR (n));
      BOOLEAN On  = (Src & (1u << n)) != 0;
      DEBUG ((EFI_D_WARN, "MwOvl:   L%u %a CON=%08x ADDR=%08x\n", (UINT32)n, On ? "on " : "off", Con, Addr));
      if (On && Addr == (UINT32)Fb.Address && (Con & OVL_CON_AEN)) {
        MmioWrite32 (B + OVL_L_CON (n), Con & ~OVL_CON_AEN);
        DEBUG ((EFI_D_WARN, "MwOvl:   L%u alpha off -> CON=%08x\n", (UINT32)n, MmioRead32 (B + OVL_L_CON (n))));
      }
    }
  }
}

EFI_STATUS
EFIAPI
MwRamDiskEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_STATUS                    Status;
  EFI_MEMORY_REGION_DESCRIPTOR  Region;
  MW_RAMDISK_HEADER            *Hdr;
  EFI_RAM_DISK_PROTOCOL        *RamDisk;
  EFI_DEVICE_PATH_PROTOCOL     *DiskPath;
  EFI_BOOT_MANAGER_LOAD_OPTION  Option;
  UINT16                        BootNext;

  MwOvlDisableAlpha ();

  Status = LocateMemoryRegionByName ("WinPE RamDisk", &Region);
  if (EFI_ERROR (Status)) {
    return EFI_SUCCESS;
  }

  Hdr = (MW_RAMDISK_HEADER *)(UINTN)Region.Address;
  if (CompareMem (Hdr->Magic, "MWBANDS1", 8) == 0) {
    ZeroMem (Hdr, sizeof (*Hdr));
    WriteBackDataCacheRange (Hdr, sizeof (*Hdr));
    DEBUG ((EFI_D_WARN, "MwRamDisk: colour band test - hold Power ~10 s to return to Android\n"));
    MwColourBands ();
    for (;;) {
      gBS->Stall (1000 * 1000);
    }
  }

  if (CompareMem (Hdr->Magic, "MWRAMDSK", 8) != 0) {
    DEBUG ((EFI_D_WARN, "MwRamDisk: no preloaded image at 0x%lx\n", Region.Address));
    return EFI_SUCCESS;
  }

  if (Hdr->DataOffset < sizeof (*Hdr) || Hdr->DataSize == 0 ||
      Hdr->DataOffset + Hdr->DataSize > Region.Length) {
    DEBUG ((EFI_D_ERROR, "MwRamDisk: bad header (off 0x%lx size 0x%lx)\n", Hdr->DataOffset, Hdr->DataSize));
    return EFI_SUCCESS;
  }

  Status = gBS->LocateProtocol (&gEfiRamDiskProtocolGuid, NULL, (VOID **)&RamDisk);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "MwRamDisk: RamDisk protocol missing: %r\n", Status));
    return EFI_SUCCESS;
  }

  Status = RamDisk->Register (Region.Address + Hdr->DataOffset, Hdr->DataSize,
                              &gEfiVirtualDiskGuid, NULL, &DiskPath);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "MwRamDisk: Register failed: %r\n", Status));
    return EFI_SUCCESS;
  }

  DEBUG ((EFI_D_WARN, "MwRamDisk: registered %lu MiB image\n", Hdr->DataSize >> 20));

  Status = EfiBootManagerInitializeLoadOption (&Option, LoadOptionNumberUnassigned, LoadOptionTypeBoot,
                                               LOAD_OPTION_ACTIVE, L"WinPE (RAM disk)", DiskPath, NULL, 0);
  if (EFI_ERROR (Status)) {
    return EFI_SUCCESS;
  }

  Status = EfiBootManagerAddLoadOptionVariable (&Option, 0);
  if (!EFI_ERROR (Status) && Hdr->Reserved == 1) {
    EFI_BOOT_MANAGER_LOAD_OPTION Menu;
    if (!EFI_ERROR (EfiBootManagerGetBootManagerMenu (&Menu))) {
      BootNext = (UINT16)Menu.OptionNumber;
      gRT->SetVariable (L"BootNext", &gEfiGlobalVariableGuid,
                        EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS | EFI_VARIABLE_NON_VOLATILE,
                        sizeof (BootNext), &BootNext);
      DEBUG ((EFI_D_WARN, "MwRamDisk: menu flag -> BootNext = Boot%04x (Boot Manager menu)\n", BootNext));
      EfiBootManagerFreeLoadOption (&Menu);
    }
  } else if (!EFI_ERROR (Status)) {
    BootNext = (UINT16)Option.OptionNumber;
    gRT->SetVariable (L"BootNext", &gEfiGlobalVariableGuid,
                      EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS | EFI_VARIABLE_NON_VOLATILE,
                      sizeof (BootNext), &BootNext);
    DEBUG ((EFI_D_WARN, "MwRamDisk: BootNext = Boot%04x\n", BootNext));
  }

  EfiBootManagerFreeLoadOption (&Option);
  return EFI_SUCCESS;
}
