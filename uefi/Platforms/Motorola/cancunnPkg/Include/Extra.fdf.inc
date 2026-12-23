## cancunn copy of SiliciumPkg/Extra.fdf.inc (Mu-Silicium f00902f) without the BGRT driver and boot logo.
  #
  # Remaining UEFI Drivers
  #
  # cancunn: no BootGraphicsResourceTableDxe -> no BGRT -> Windows draws its own Windows logo at boot
  INF MdeModulePkg/Universal/SetupBrowserDxe/SetupBrowserDxe.inf

  #
  # UEFI Applications
  #
  INF MdeModulePkg/Application/BootManagerMenuApp/BootManagerMenuApp.inf
  INF PcBdsPkg/MsBootPolicy/MsBootPolicy.inf
  INF SiliciumPkg/Applications/UFPLoader/UFPLoader.inf
  INF SiliciumPkg/Applications/UFP/ufpdevicefw.inf
  INF SiliciumPkg/Applications/MassStorage/MassStorage.inf

  #
  # RAW Files
  #
!if $(ENABLE_SECUREBOOT) == 1
  FILE FREEFORM = PCD (gSiliciumPkgTokenSpaceGuid.PcdSiPolicyFile) {
    SECTION RAW = SiliciumPkg/Include/Resources/SecureBoot/SiPolicy.p7b
    SECTION UI = "SiPolicy.p7b"
  }
!endif

  # cancunn: no Silicium boot logo (screen stays black until Windows shows its logo)

  FILE FREEFORM = PCD (gSiliciumPkgTokenSpaceGuid.PcdNoBootOSFile) {
    SECTION RAW = SiliciumPkg/Include/Resources/NoBootOS.bmp
    SECTION UI = "NoBootOS.bmp"
  }

  FILE FREEFORM = PCD (gSiliciumPkgTokenSpaceGuid.PcdMassStorageBmpFile) {
    SECTION RAW = SiliciumPkg/Include/Resources/MassStorage.bmp
    SECTION UI = "MassStorage.bmp"
  }
