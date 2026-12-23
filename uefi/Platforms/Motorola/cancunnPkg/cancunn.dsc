##
#  moto g power 5G (2024) "cancunn" - Mu-Silicium device package
#  SPDX-License-Identifier: BSD-2-Clause-Patent
##
[Defines]
  PLATFORM_NAME                  = cancunn
  PLATFORM_GUID                  = 3A6E8C1B-5D2F-4E8A-9B7C-68551E0C0A10
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010005
  OUTPUT_DIRECTORY               = Build/cancunnPkg
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = RELEASE|DEBUG
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = cancunnPkg/cancunn.fdf
  USE_CUSTOM_DISPLAY_DRIVER      = 0

!include MT6855Pkg/MT6855Pkg.dsc.inc

[PcdsFixedAtBuild]
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x40000000

  gArmPlatformTokenSpaceGuid.PcdCPUCoresStackBase|0x40200000
  gArmPlatformTokenSpaceGuid.PcdCPUCorePrimaryStackSize|0x40000

  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemManufacturer|"Motorola"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemModel|"moto g power 5G - 2024"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailModel|"cancunn"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailSku|"moto_g_power_5G_2024_cancunn"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemBoardModel|"cancunn"

  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferWidth|1088
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferHeight|2400
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferColorDepth|32

[LibraryClasses]
  MemoryMapLib|cancunnPkg/Library/MemoryMapLib/MemoryMapLib.inf
  UefiScsiLib|MdePkg/Library/UefiScsiLib/UefiScsiLib.inf
!if $(TARGET) == DEBUG
  SerialPortLib|cancunnPkg/Library/MwLogSerialPortLib/MwLogSerialPortLib.inf
!endif

[Components]
  cancunn/AcpiTables.inf
  MdeModulePkg/Universal/Disk/RamDiskDxe/RamDiskDxe.inf {
    <LibraryClasses>
      FileExplorerLib|MdeModulePkg/Library/FileExplorerLib/FileExplorerLib.inf
  }
  cancunnPkg/Drivers/MwRamDiskDxe/MwRamDiskDxe.inf
  cancunnPkg/Drivers/MwTouchDxe/MwTouchDxe.inf
  cancunnPkg/Drivers/MwWifiDxe/MwWifiDxe.inf
  cancunnPkg/Drivers/MwSdDxe/MwSdDxe.inf
  cancunnPkg/Drivers/MwCpuDxe/MwCpuDxe.inf
  cancunnPkg/Drivers/MwGpuDxe/MwGpuDxe.inf
  cancunnPkg/Drivers/MwUfsDxe/MwUfsDxe.inf {
    <LibraryClasses>
      DmaLib|EmbeddedPkg/Library/NonCoherentDmaLib/NonCoherentDmaLib.inf
      IoMmuLib|MdeModulePkg/Library/IoMmuLibNull/IoMmuLibNull.inf
  }

  MdeModulePkg/Bus/Ufs/UfsPassThruDxe/UfsPassThruDxe.inf
  MdeModulePkg/Bus/Scsi/ScsiBusDxe/ScsiBusDxe.inf
  MdeModulePkg/Bus/Scsi/ScsiDiskDxe/ScsiDiskDxe.inf
