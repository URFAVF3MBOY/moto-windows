/** @file
  MwUfsDxe - UFS host preparation for Windows on cancunn (MT6855).

  LK leaves the UFS link up with the device in high-speed mode. A host reset followed by DME_LINKSTARTUP fails
  unless the UFS device itself was reset first (RST_n, through the MediaTek SiP SMC, like Linux
  ufs_mtk_device_reset). This driver hooks that into edk2's UFS stack for UEFI, and does it again at
  ExitBootServices so Windows (MwUfs.sys) can bring the link up itself. At EndOfDxe the link goes from PWM-G1
  to HS-G3 (UfsSetFastMode), so the boot loader reads Windows at full speed.

  "MWUFSEXP" at 0x200000000 (tools/winpe/ufsexp.sh) runs the link experiment instead and logs the results.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <Uefi.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Guid/EventGroup.h>
#include <Guid/GlobalVariable.h>
#include <Guid/Acpi.h>
#include <IndustryStandard/Acpi.h>
#include <Protocol/SimpleFileSystem.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/DmaLib.h>
#include <Protocol/DevicePath.h>
#include <Protocol/UfsHostController.h>
#include <Protocol/BlockIo.h>
#include <Protocol/UfsHostControllerPlatform.h>

#define UFS_BASE        0x112B0000
#define UFS_IS          0x20
#define UFS_HCS         0x30
#define UFS_HCE         0x34
#define UFS_UICCMD      0x90
#define UFS_ARG1        0x94
#define UFS_ARG2        0x98
#define UFS_ARG3        0x9C
#define UFS_XOUFS_CTRL  0x140
#define IS_UCCS         (1u << 10)
#define HCS_DP          (1u << 0)
#define HCS_UCRDY       (1u << 3)

STATIC UINT32 UfsR (UINTN o) { return MmioRead32 (UFS_BASE + o); }
STATIC VOID   UfsW (UINTN o, UINT32 v) { MmioWrite32 (UFS_BASE + o, v); }

STATIC
UINT32
UicCmd (UINT32 Cmd, UINT32 Arg1, UINT32 Arg2, UINT32 Arg3, UINT32 *Out)
{
  for (UINTN t = 0; t < 1000 && !(UfsR (UFS_HCS) & HCS_UCRDY); t++) {
    MicroSecondDelay (100);
  }
  UfsW (UFS_IS, IS_UCCS);
  UfsW (UFS_ARG1, Arg1);
  UfsW (UFS_ARG2, Arg2);
  UfsW (UFS_ARG3, Arg3);
  UfsW (UFS_UICCMD, Cmd);
  for (UINTN t = 0; t < 5000; t++) {
    if (UfsR (UFS_IS) & IS_UCCS) {
      UfsW (UFS_IS, IS_UCCS);
      if (Out != NULL) {
        *Out = UfsR (UFS_ARG3);
      }
      return UfsR (UFS_ARG2) & 0xFF;
    }
    MicroSecondDelay (100);
  }
  return 0xFFFF;
}

STATIC UINT32 DmeSet (UINT32 Attr, UINT32 Val) { return UicCmd (0x02, Attr << 16, 0, Val, NULL); }
STATIC UINT32 DmeGet (UINT32 Attr, UINT32 *Val) { return UicCmd (0x01, Attr << 16, 0, 0, Val); }

STATIC
BOOLEAN
HostEnable (VOID)
{
  UfsW (UFS_HCE, 0);
  for (UINTN t = 0; t < 100 && (UfsR (UFS_HCE) & 1); t++) {
    MicroSecondDelay (100);
  }
  UfsW (UFS_HCE, 1);
  for (UINTN t = 0; t < 1000; t++) {
    if ((UfsR (UFS_HCE) & 1) && (UfsR (UFS_HCS) & HCS_UCRDY)) {
      return TRUE;
    }
    MicroSecondDelay (100);
  }
  return FALSE;
}

STATIC
VOID
UfsTry (CONST CHAR8 *Name, BOOLEAN Cg, BOOLEAN Lpm, BOOLEAN Stall)
{
  UINT32 r, v = 0;
  if (Cg) {
    UfsW (UFS_XOUFS_CTRL, UfsR (UFS_XOUFS_CTRL) | 0x80);
  }
  BOOLEAN En = HostEnable ();
  DEBUG ((EFI_D_WARN, "UFSEXP %a: HCE on %u, HCS %08x, XOUFS %08x\n", Name, En, UfsR (UFS_HCS), UfsR (UFS_XOUFS_CTRL)));
  if (!En) {
    return;
  }
  if (Lpm) {
    r = DmeGet (0xD0A8, &v);
    DEBUG ((EFI_D_WARN, "UFSEXP   get VS_UnipPowerDownControl r=%x v=%x, set 0 r=%x\n", r, v, DmeSet (0xD0A8, 0)));
  }
  DEBUG ((EFI_D_WARN, "UFSEXP   TX LCC off r=%x %x\n", DmeSet (0x155E, 0), DmeSet (0x155F, 0)));
  if (Stall) {
    r = DmeGet (0xD0A6, &v);
    DEBUG ((EFI_D_WARN, "UFSEXP   VS_SavePowerControl r=%x v=%x, clear bit 6 r=%x\n", r, v, DmeSet (0xD0A6, v & ~0x40u)));
  }
  for (UINTN i = 0; i < 3; i++) {
    r = UicCmd (0x16, 0, 0, 0, NULL);
    DEBUG ((EFI_D_WARN, "UFSEXP   LINKSTARTUP %u: r=%x HCS %08x IS %08x\n", (UINT32)i, r, UfsR (UFS_HCS), UfsR (UFS_IS)));
    if (UfsR (UFS_HCS) & HCS_DP) {
      DEBUG ((EFI_D_WARN, "UFSEXP   *** link up, device present ***\n"));
      return;
    }
  }
}

STATIC
UINTN
UfsDeviceResetCtrl (UINTN High)
{
  ARM_SMC_ARGS Args;
  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = 0xC2000276;
  Args.Arg1 = BIT1;
  Args.Arg2 = High;
  ArmCallSmc (&Args);
  return Args.Arg0;
}

STATIC
VOID
UfsDeviceReset (VOID)
{
  UfsW (UFS_HCE, 0);
  MicroSecondDelay (1000);
  UINTN r0 = UfsDeviceResetCtrl (0);
  MicroSecondDelay (15);
  UINTN r1 = UfsDeviceResetCtrl (1);
  MicroSecondDelay (15000);
  DEBUG ((EFI_D_WARN, "UFSEXP device reset: smc low %lx high %lx\n", (UINT64)r0, (UINT64)r1));
}

STATIC
VOID
UfsExperiment (VOID)
{
  DEBUG ((EFI_D_WARN, "UFSEXP start: HCE %08x HCS %08x XOUFS %08x\n", UfsR (UFS_HCE), UfsR (UFS_HCS), UfsR (UFS_XOUFS_CTRL)));
  UfsTry ("A storufs-like", FALSE, FALSE, FALSE);
  UfsDeviceReset ();
  UfsTry ("E dev reset + storufs-like", FALSE, FALSE, FALSE);
  UfsDeviceReset ();
  UfsTry ("F dev reset + mtk pre-link", FALSE, TRUE, TRUE);
  DEBUG ((EFI_D_WARN, "UFSEXP done\n"));
}

STATIC EFI_HANDLE mUfsHandle;
STATIC EFI_EVENT  mExitBs;
STATIC EFI_EVENT  mReadyToBoot;
STATIC VOID MpBridgePrepare (VOID);
STATIC VOID MpBridgePatch (VOID);

STATIC
EFI_STATUS
EFIAPI
MwUfsGetMmioBar (
  IN  EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This,
  OUT UINTN                               *MmioBar)
{
  *MmioBar = UFS_BASE;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MwUfsAllocateBuffer (
  IN  EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This,
  IN  EFI_ALLOCATE_TYPE                   Type,
  IN  EFI_MEMORY_TYPE                     MemoryType,
  IN  UINTN                               Pages,
  OUT VOID                                **HostAddress,
  IN  UINT64                              Attributes)
{
  return DmaAllocateBuffer (EfiRuntimeServicesData, Pages, HostAddress);
}

STATIC
EFI_STATUS
EFIAPI
MwUfsFreeBuffer (
  IN  EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This,
  IN  UINTN                               Pages,
  IN  VOID                                *HostAddress)
{
  return DmaFreeBuffer (Pages, HostAddress);
}

STATIC
EFI_STATUS
EFIAPI
MwUfsMap (
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL   *This,
  IN     EDKII_UFS_HOST_CONTROLLER_OPERATION  Operation,
  IN     VOID                                 *HostAddress,
  IN OUT UINTN                                *NumberOfBytes,
  OUT    EFI_PHYSICAL_ADDRESS                 *DeviceAddress,
  OUT    VOID                                 **Mapping)
{
  return DmaMap ((DMA_MAP_OPERATION)Operation, HostAddress, NumberOfBytes, 0, 0, DeviceAddress, Mapping);
}

STATIC
EFI_STATUS
EFIAPI
MwUfsUnmap (
  IN  EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This,
  IN  VOID                                *Mapping)
{
  return DmaUnmap (Mapping);
}

STATIC
EFI_STATUS
EFIAPI
MwUfsFlush (
  IN  EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This)
{
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
MwUfsMmio (
  IN     BOOLEAN                                   IsWrite,
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL_WIDTH  Width,
  IN     UINT64                                    Offset,
  IN     UINTN                                     Count,
  IN OUT VOID                                      *Buffer)
{
  UINTN  Addr = UFS_BASE + (UINTN)Offset;
  UINT8  *B   = (UINT8 *)Buffer;

  for (UINTN i = 0; i < Count; i++) {
    switch (Width) {
      case EfiUfsHcWidthUint8:
        if (IsWrite) { MmioWrite8 (Addr, *B); } else { *B = MmioRead8 (Addr); }
        Addr += 1; B += 1;
        break;
      case EfiUfsHcWidthUint16:
        if (IsWrite) { MmioWrite16 (Addr, *(UINT16 *)B); } else { *(UINT16 *)B = MmioRead16 (Addr); }
        Addr += 2; B += 2;
        break;
      case EfiUfsHcWidthUint32:
        if (IsWrite) { MmioWrite32 (Addr, *(UINT32 *)B); } else { *(UINT32 *)B = MmioRead32 (Addr); }
        Addr += 4; B += 4;
        break;
      case EfiUfsHcWidthUint64:
        if (IsWrite) { MmioWrite64 (Addr, *(UINT64 *)B); } else { *(UINT64 *)B = MmioRead64 (Addr); }
        Addr += 8; B += 8;
        break;
      default:
        return EFI_INVALID_PARAMETER;
    }
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MwUfsRead (
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL        *This,
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL_WIDTH  Width,
  IN     UINT64                                    Offset,
  IN     UINTN                                     Count,
  IN OUT VOID                                      *Buffer)
{
  return MwUfsMmio (FALSE, Width, Offset, Count, Buffer);
}

STATIC
EFI_STATUS
EFIAPI
MwUfsWrite (
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL        *This,
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL_WIDTH  Width,
  IN     UINT64                                    Offset,
  IN     UINTN                                     Count,
  IN OUT VOID                                      *Buffer)
{
  return MwUfsMmio (TRUE, Width, Offset, Count, Buffer);
}

STATIC EDKII_UFS_HOST_CONTROLLER_PROTOCOL  mUfsHc = {
  MwUfsGetMmioBar,
  MwUfsAllocateBuffer,
  MwUfsFreeBuffer,
  MwUfsMap,
  MwUfsUnmap,
  MwUfsFlush,
  MwUfsRead,
  MwUfsWrite
};

#pragma pack(1)
typedef struct {
  VENDOR_DEVICE_PATH          Vendor;
  EFI_DEVICE_PATH_PROTOCOL    End;
} MW_UFS_DEVICE_PATH;
#pragma pack()

STATIC MW_UFS_DEVICE_PATH  mUfsDevicePath = {
  {
    { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { sizeof (VENDOR_DEVICE_PATH), 0 } },
    { 0x5c1f1a52, 0x2d7e, 0x4a61, { 0xb0, 0xe9, 0x68, 0x55, 0x11, 0x2b, 0x00, 0x00 } }
  },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 } }
};

STATIC
EFI_STATUS
EFIAPI
MwUfsOverrideHcInfo (
  IN     EFI_HANDLE         ControllerHandle,
  IN OUT EDKII_UFS_HC_INFO  *HcInfo)
{
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MwUfsCallback (
  IN     EFI_HANDLE                            ControllerHandle,
  IN     EDKII_UFS_HC_PLATFORM_CALLBACK_PHASE  CallbackPhase,
  IN OUT VOID                                  *CallbackData)
{
  EDKII_UFS_HC_DRIVER_INTERFACE  *Drv = (EDKII_UFS_HC_DRIVER_INTERFACE *)CallbackData;
  EDKII_UIC_COMMAND              Cmd;
  EFI_STATUS                     Status;

  switch (CallbackPhase) {
    case EdkiiUfsHcPreHce:
      UfsDeviceReset ();
      DEBUG ((EFI_D_WARN, "MwUfs: PreHce, device reset, HCE %08x\n", UfsR (UFS_HCE)));
      break;
    case EdkiiUfsHcPreLinkStartup:
      for (UINT32 Attr = 0x155E; Attr <= 0x155F; Attr++) {
        ZeroMem (&Cmd, sizeof (Cmd));
        Cmd.Opcode = 0x02;
        Cmd.Arg1   = Attr << 16;
        Status = Drv->UfsExecUicCommand (Drv, &Cmd);
        DEBUG ((EFI_D_WARN, "MwUfs: DME_SET %x = 0: %r (result %x)\n", Attr, Status, Cmd.Arg2));
      }
      break;
    case EdkiiUfsHcPostLinkStartup:
      DEBUG ((EFI_D_WARN, "MwUfs: link up, HCS %08x\n", UfsR (UFS_HCS)));
      break;
    default:
      break;
  }
  return EFI_SUCCESS;
}

STATIC EDKII_UFS_HC_PLATFORM_PROTOCOL mUfsHcPlatform = {
  EDKII_UFS_HC_PLATFORM_PROTOCOL_VERSION,
  MwUfsOverrideHcInfo,
  MwUfsCallback,
  EdkiiUfsCardRefClkFreqObsolete,
  FALSE,
  FALSE
};

#define WINAREA_SIG  SIGNATURE_32 ('M', 'W', 'W', 'A')

typedef struct {
  UINT32                    Signature;
  EFI_BLOCK_IO_PROTOCOL     BlockIo;
  EFI_BLOCK_IO_MEDIA        Media;
  EFI_BLOCK_IO_PROTOCOL     *Parent;
  EFI_LBA                   Start;
  EFI_DEVICE_PATH_PROTOCOL  *Path;
} WINAREA;

#define WINAREA_FROM_BLOCKIO(a)  CR (a, WINAREA, BlockIo, WINAREA_SIG)

STATIC EFI_GUID   mWinAreaGuid = { 0x5c1f1a52, 0x2d7e, 0x4a61, { 0xb0, 0xe9, 0x68, 0x55, 0x00, 0x00, 0x57, 0x41 } };
STATIC EFI_HANDLE mWinAreaHandle;
STATIC WINAREA    mWinArea;

STATIC
EFI_STATUS
EFIAPI
WinAreaReset (IN EFI_BLOCK_IO_PROTOCOL *This, IN BOOLEAN Extended)
{
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
WinAreaCheck (WINAREA *W, UINT32 MediaId, EFI_LBA Lba, UINTN Size)
{
  if (MediaId != W->Media.MediaId) {
    return EFI_MEDIA_CHANGED;
  }
  if ((Size % W->Media.BlockSize) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }
  if (Lba > W->Media.LastBlock || (Size / W->Media.BlockSize) > (W->Media.LastBlock - Lba + 1)) {
    return EFI_INVALID_PARAMETER;
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
WinAreaRead (IN EFI_BLOCK_IO_PROTOCOL *This, IN UINT32 MediaId, IN EFI_LBA Lba, IN UINTN Size, OUT VOID *Buffer)
{
  WINAREA     *W = WINAREA_FROM_BLOCKIO (This);
  EFI_STATUS  Status = WinAreaCheck (W, MediaId, Lba, Size);
  if (EFI_ERROR (Status) || Size == 0) {
    return Status;
  }
  return W->Parent->ReadBlocks (W->Parent, W->Parent->Media->MediaId, W->Start + Lba, Size, Buffer);
}

STATIC
EFI_STATUS
EFIAPI
WinAreaWrite (IN EFI_BLOCK_IO_PROTOCOL *This, IN UINT32 MediaId, IN EFI_LBA Lba, IN UINTN Size, IN VOID *Buffer)
{
  WINAREA     *W = WINAREA_FROM_BLOCKIO (This);
  EFI_STATUS  Status = WinAreaCheck (W, MediaId, Lba, Size);
  if (EFI_ERROR (Status) || Size == 0) {
    return Status;
  }
  return W->Parent->WriteBlocks (W->Parent, W->Parent->Media->MediaId, W->Start + Lba, Size, Buffer);
}

STATIC
EFI_STATUS
EFIAPI
WinAreaFlush (IN EFI_BLOCK_IO_PROTOCOL *This)
{
  WINAREA *W = WINAREA_FROM_BLOCKIO (This);
  return W->Parent->FlushBlocks (W->Parent);
}

STATIC
INTN
UfsLunOf (EFI_DEVICE_PATH_PROTOCOL *Dp)
{
  INTN Lun = -1;
  for ( ; !IsDevicePathEnd (Dp); Dp = NextDevicePathNode (Dp)) {
    if (DevicePathType (Dp) == MESSAGING_DEVICE_PATH && DevicePathSubType (Dp) == MSG_UFS_DP) {
      Lun = ((UFS_DEVICE_PATH *)Dp)->Lun;
    }
  }
  return Lun;
}

STATIC
EFI_STATUS
FindWinArea (EFI_BLOCK_IO_PROTOCOL *Bio, EFI_LBA *Start, EFI_LBA *End)
{
  UINT32      Bs = Bio->Media->BlockSize;
  UINT8       *Hdr, *Ents;
  EFI_STATUS  Status;
  EFI_LBA     EntLba, UdEnd = 0, FiStart = 0;
  UINT32      N, Esz, EntBytes;

  Hdr = AllocatePool (Bs);
  if (Hdr == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  Status = Bio->ReadBlocks (Bio, Bio->Media->MediaId, 1, Bs, Hdr);
  if (EFI_ERROR (Status) || CompareMem (Hdr, "EFI PART", 8) != 0) {
    FreePool (Hdr);
    return EFI_NOT_FOUND;
  }
  EntLba = *(UINT64 *)(Hdr + 72);
  N      = *(UINT32 *)(Hdr + 80);
  Esz    = *(UINT32 *)(Hdr + 84);
  FreePool (Hdr);
  if (Esz < 128 || N == 0 || N > 256) {
    return EFI_NOT_FOUND;
  }
  EntBytes = ALIGN_VALUE (N * Esz, Bs);
  Ents = AllocatePool (EntBytes);
  if (Ents == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  Status = Bio->ReadBlocks (Bio, Bio->Media->MediaId, EntLba, EntBytes, Ents);
  if (!EFI_ERROR (Status)) {
    for (UINT32 i = 0; i < N; i++) {
      UINT8  *E = Ents + i * Esz;
      CHAR16 *Name = (CHAR16 *)(E + 56);
      if (StrnCmp (Name, L"userdata", 9) == 0) {
        UdEnd = *(UINT64 *)(E + 40);
      } else if (StrnCmp (Name, L"flashinfo", 10) == 0) {
        FiStart = *(UINT64 *)(E + 32);
      }
    }
  }
  FreePool (Ents);
  if (UdEnd == 0 || FiStart <= UdEnd + 1 + 262144) {
    return EFI_NOT_FOUND;
  }
  *Start = UdEnd + 1;
  *End   = FiStart - 1;
  return EFI_SUCCESS;
}

STATIC
VOID
InstallWinArea (VOID)
{
  EFI_HANDLE                *Handles = NULL;
  UINTN                     Count = 0;
  EFI_BLOCK_IO_PROTOCOL     *Bio;
  EFI_DEVICE_PATH_PROTOCOL  *Dp;
  EFI_LBA                   Start, End;
  VENDOR_DEVICE_PATH        Node;

  if (mWinAreaHandle != NULL) {
    return;
  }
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles))) {
    return;
  }
  for (UINTN i = 0; i < Count; i++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[i], &gEfiBlockIoProtocolGuid, (VOID **)&Bio)) ||
        Bio->Media->LogicalPartition) {
      continue;
    }
    Dp = DevicePathFromHandle (Handles[i]);
    if (Dp == NULL || UfsLunOf (Dp) != 2) {
      continue;
    }
    if (EFI_ERROR (FindWinArea (Bio, &Start, &End))) {
      DEBUG ((EFI_D_WARN, "MwUfs: no Windows area on LUN 2\n"));
      break;
    }
    ZeroMem (&mWinArea, sizeof (mWinArea));
    mWinArea.Signature          = WINAREA_SIG;
    mWinArea.Parent             = Bio;
    mWinArea.Start              = Start;
    mWinArea.Media.MediaId      = 0;
    mWinArea.Media.MediaPresent = TRUE;
    mWinArea.Media.BlockSize    = Bio->Media->BlockSize;
    mWinArea.Media.IoAlign      = Bio->Media->IoAlign;
    mWinArea.Media.LastBlock    = End - Start;
    mWinArea.BlockIo.Revision   = EFI_BLOCK_IO_PROTOCOL_REVISION;
    mWinArea.BlockIo.Media      = &mWinArea.Media;
    mWinArea.BlockIo.Reset      = WinAreaReset;
    mWinArea.BlockIo.ReadBlocks = WinAreaRead;
    mWinArea.BlockIo.WriteBlocks = WinAreaWrite;
    mWinArea.BlockIo.FlushBlocks = WinAreaFlush;

    Node.Header.Type    = HARDWARE_DEVICE_PATH;
    Node.Header.SubType = HW_VENDOR_DP;
    SetDevicePathNodeLength (&Node.Header, sizeof (Node));
    CopyGuid (&Node.Guid, &mWinAreaGuid);
    mWinArea.Path = AppendDevicePathNode (Dp, &Node.Header);

    if (!EFI_ERROR (gBS->InstallMultipleProtocolInterfaces (&mWinAreaHandle, &gEfiBlockIoProtocolGuid, &mWinArea.BlockIo,
                                                            &gEfiDevicePathProtocolGuid, mWinArea.Path, NULL))) {
      DEBUG ((EFI_D_WARN, "MwUfs: Windows area LBA %lx-%lx (%lu MiB)\n", Start, End,
              MultU64x32 (End - Start + 1, mWinArea.Media.BlockSize) >> 20));
      gBS->ConnectController (mWinAreaHandle, NULL, NULL, TRUE);
    }
    break;
  }
  FreePool (Handles);
}

STATIC
VOID
BootWindowsFromArea (VOID)
{
  EFI_HANDLE                       *Handles = NULL;
  UINTN                            Count = 0;
  UINTN                            PrefixLen;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Sfs;
  EFI_FILE_PROTOCOL                *Root, *File;
  EFI_DEVICE_PATH_PROTOCOL         *Dp, *FileDp;
  EFI_BOOT_MANAGER_LOAD_OPTION     Option;
  UINT16                           BootNext;
  CHAR16                           *Loader = L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi";

  if (CompareMem ((VOID *)(UINTN)0x200000000ULL, "MWRAMDSK", 8) == 0 || mWinAreaHandle == NULL) {
    return;
  }
  PrefixLen = GetDevicePathSize (mWinArea.Path) - END_DEVICE_PATH_LENGTH;
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles))) {
    return;
  }
  for (UINTN i = 0; i < Count; i++) {
    Dp = DevicePathFromHandle (Handles[i]);
    if (Dp == NULL || GetDevicePathSize (Dp) < PrefixLen || CompareMem (Dp, mWinArea.Path, PrefixLen) != 0) {
      continue;
    }
    if (EFI_ERROR (gBS->HandleProtocol (Handles[i], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Sfs)) ||
        EFI_ERROR (Sfs->OpenVolume (Sfs, &Root))) {
      continue;
    }
    if (EFI_ERROR (Root->Open (Root, &File, Loader, EFI_FILE_MODE_READ, 0))) {
      Root->Close (Root);
      continue;
    }
    File->Close (File);
    Root->Close (Root);
    FileDp = FileDevicePath (Handles[i], Loader);
    if (FileDp != NULL &&
        !EFI_ERROR (EfiBootManagerInitializeLoadOption (&Option, LoadOptionNumberUnassigned, LoadOptionTypeBoot,
                                                        LOAD_OPTION_ACTIVE, L"Windows (UFS)", FileDp, NULL, 0))) {
      if (!EFI_ERROR (EfiBootManagerAddLoadOptionVariable (&Option, 0))) {
        BootNext = (UINT16)Option.OptionNumber;
        gRT->SetVariable (L"BootNext", &gEfiGlobalVariableGuid,
                          EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                          sizeof (BootNext), &BootNext);
        DEBUG ((EFI_D_WARN, "MwUfs: BootNext = Boot%04x (Windows on UFS)\n", BootNext));
      }
      EfiBootManagerFreeLoadOption (&Option);
    }
    break;
  }
  FreePool (Handles);
}

#define PA_ACTIVETXDATALANES   0x1560
#define PA_CONNECTEDTXLANES    0x1561
#define PA_TXGEAR              0x1568
#define PA_TXTERMINATION       0x1569
#define PA_HSSERIES            0x156A
#define PA_PWRMODE             0x1571
#define PA_ACTIVERXDATALANES   0x1580
#define PA_CONNECTEDRXLANES    0x1581
#define PA_RXGEAR              0x1583
#define PA_RXTERMINATION       0x1584
#define PA_MAXRXHSGEAR         0x1587
#define PA_PWRMODEUSERDATA0    0x15B0
#define DME_FC0PROTTIMEOUT     0xD041
#define DME_TC0REPLAYTIMEOUT   0xD042
#define DME_AFC0REQTIMEOUT     0xD043
#define IS_UPMS                (1u << 4)

STATIC
UINT32
DmeGetX (UINT32 Attr, BOOLEAN Peer)
{
  UINT32 V = 0;
  return UicCmd (Peer ? 0x03 : 0x01, Attr << 16, 0, 0, &V) == 0 ? V : 0xFFFFFFFF;
}

STATIC
BOOLEAN
UfsSetFastMode (VOID)
{
  UINT32 Txl = DmeGetX (PA_CONNECTEDTXLANES, FALSE), Rxl = DmeGetX (PA_CONNECTEDRXLANES, FALSE);
  UINT32 Hg = DmeGetX (PA_MAXRXHSGEAR, FALSE), Dg = DmeGetX (PA_MAXRXHSGEAR, TRUE);
  UINT32 Gear, Lanes, R = 0, Hcs;
  UINTN  T;

  DEBUG ((EFI_D_WARN, "MwUfs: link lanes tx %x rx %x, max HS gear host %x device %x\n", Txl, Rxl, Hg, Dg));
  if (Txl == 0xFFFFFFFF || Rxl == 0xFFFFFFFF || Hg == 0xFFFFFFFF || Dg == 0xFFFFFFFF) {
    return FALSE;
  }
  Gear  = MIN (MIN (Hg, Dg), 3);
  Lanes = MIN (Txl, Rxl);
  if (Gear == 0 || Lanes == 0) {
    return FALSE;
  }
  R |= DmeSet (PA_RXGEAR, Gear);
  R |= DmeSet (PA_ACTIVERXDATALANES, Lanes);
  R |= DmeSet (PA_RXTERMINATION, 1);
  R |= DmeSet (PA_TXGEAR, Gear);
  R |= DmeSet (PA_ACTIVETXDATALANES, Lanes);
  R |= DmeSet (PA_TXTERMINATION, 1);
  R |= DmeSet (PA_HSSERIES, 2);
  R |= DmeSet (PA_PWRMODEUSERDATA0 + 0, 8191);
  R |= DmeSet (PA_PWRMODEUSERDATA0 + 1, 65535);
  R |= DmeSet (PA_PWRMODEUSERDATA0 + 2, 32767);
  R |= DmeSet (PA_PWRMODEUSERDATA0 + 3, 8191);
  R |= DmeSet (PA_PWRMODEUSERDATA0 + 4, 65535);
  R |= DmeSet (PA_PWRMODEUSERDATA0 + 5, 32767);
  R |= DmeSet (DME_FC0PROTTIMEOUT, 8191);
  R |= DmeSet (DME_TC0REPLAYTIMEOUT, 65535);
  R |= DmeSet (DME_AFC0REQTIMEOUT, 32767);
  if (R != 0) {
    DEBUG ((EFI_D_ERROR, "MwUfs: setting the HS attributes failed (%x)\n", R));
    return FALSE;
  }
  UfsW (UFS_IS, IS_UPMS);
  R = DmeSet (PA_PWRMODE, 0x11);
  for (T = 0; T < 1000 && !(UfsR (UFS_IS) & IS_UPMS); T++) {
    MicroSecondDelay (1000);
  }
  Hcs = UfsR (UFS_HCS);
  UfsW (UFS_IS, IS_UPMS);
  DEBUG ((EFI_D_WARN, "MwUfs: PA_PWRMODE fast: r %x, UPMS after %u ms, UPMCRS %x -> HS-G%u rate B x%u\n",
          R, (UINT32)T, (Hcs >> 8) & 7, Gear, Lanes));
  if (R != 0 || T == 1000 || ((Hcs >> 8) & 7) != 1) {
    return FALSE;
  }
  DEBUG ((EFI_D_WARN, "MwUfs: now rx gear %x tx gear %x pwrmode %x\n", DmeGetX (PA_RXGEAR, FALSE),
          DmeGetX (PA_TXGEAR, FALSE), DmeGetX (PA_PWRMODE, FALSE)));
  return TRUE;
}

STATIC
VOID
EFIAPI
OnEndOfDxe (IN EFI_EVENT Event, IN VOID *Context)
{
  gBS->CloseEvent (Event);
  MpBridgePrepare ();
  if (mUfsHandle != NULL) {
    DEBUG ((EFI_D_WARN, "MwUfs: connect UFS (EndOfDxe): %r\n", gBS->ConnectController (mUfsHandle, NULL, NULL, TRUE)));
    DEBUG ((EFI_D_WARN, "MwUfs: HS link %a\n", UfsSetFastMode () ? "on" : "FAILED, staying in PWM-G1"));
  }
  if (CompareMem ((VOID *)(UINTN)0x200000000ULL, "MWWIFI", 6) == 0 ||
      CompareMem ((VOID *)(UINTN)0x200000000ULL, "MWSD", 4) == 0 ||
      CompareMem ((VOID *)(UINTN)0x200000000ULL, "MWCPU", 5) == 0 ||
      CompareMem ((VOID *)(UINTN)0x200000000ULL, "MWGPU", 5) == 0) {
    ZeroMem ((VOID *)(UINTN)0x200000000ULL, 16);
    WriteBackDataCacheRange ((VOID *)(UINTN)0x200000000ULL, 16);
    DEBUG ((EFI_D_WARN, "MwUfs: probe run (Wi-Fi / SD / CPU / GPU), warm reset to Android\n"));
    gRT->ResetSystem (EfiResetWarm, EFI_SUCCESS, 0, NULL);
    return;
  }
  InstallWinArea ();
  BootWindowsFromArea ();
}

#define MPB_PAGES  8

STATIC EFI_PHYSICAL_ADDRESS mMpbPages;
STATIC UINT8                *mMpbMap;
STATIC BOOLEAN              mMpbReady;

STATIC CONST UINT8 mMpbStubHead[16] = {
  0x81, 0x00, 0x00, 0x10, 0x21, 0x00, 0x40, 0xF9, 0x20, 0x00, 0x1F, 0xD6, 0x00, 0x00, 0x00, 0x00
};
STATIC CONST UINT8 mMpbStubOrig[56] = {
  0x21, 0x42, 0x3B, 0xD5, 0x41, 0x00, 0x38, 0x37, 0x00, 0x00, 0x00, 0x14, 0xDF, 0x41, 0x03, 0xD5,
  0xE1, 0xFF, 0xFF, 0x10, 0xE2, 0xFF, 0x81, 0xD2, 0x21, 0x00, 0x22, 0x8A, 0x02, 0x80, 0x00, 0x91,
  0x24, 0x04, 0x40, 0xF9, 0x05, 0x00, 0x80, 0xD2, 0x85, 0x00, 0x05, 0xAA, 0xA5, 0x00, 0x20, 0x91,
  0x25, 0x20, 0x18, 0xD5, 0xDF, 0x3F, 0x03, 0xD5
};
STATIC CONST UINT32 mMpbStubNew[14] = {
  0xD53B4221,
  0x36380001,
  0xD50341DF,
  0xD53800A0,
  0xD3482800,
  0xD2800002,
  0xF2A00002,
  0x8B003040,
  0x91008002,
  0x90000001,
  0xF9400424,
  0x91200085,
  0xD5182025,
  0xD5033FDF
};

STATIC
VOID
MpBridgePrepare (VOID)
{
  EFI_ACPI_2_0_ROOT_SYSTEM_DESCRIPTION_POINTER *Rsdp = NULL;
  UINT8                                        *Xsdt, *Madt = NULL;
  UINTN                                        I, N, Off, Cores = 0;
  ARM_SMC_ARGS                                 Smc;
  EFI_STATUS                                   Status;

  mMpbPages = 0xFFFFFFFF;
  Status = gBS->AllocatePages (AllocateMaxAddress, EfiACPIMemoryNVS, MPB_PAGES, &mMpbPages);
  if (EFI_ERROR (Status) || mMpbPages + MPB_PAGES * EFI_PAGE_SIZE > 0x100000000ULL) {
    DEBUG ((EFI_D_WARN, "MpBridge: no parked pages below 4 GiB (%r)\n", Status));
    return;
  }
  ZeroMem ((VOID *)(UINTN)mMpbPages, MPB_PAGES * EFI_PAGE_SIZE);
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)mMpbPages, MPB_PAGES * EFI_PAGE_SIZE);

  if (EFI_ERROR (EfiGetSystemConfigurationTable (&gEfiAcpi20TableGuid, (VOID **)&Rsdp)) || Rsdp == NULL) {
    DEBUG ((EFI_D_WARN, "MpBridge: no ACPI 2.0 tables\n"));
    return;
  }
  Xsdt = (UINT8 *)(UINTN)Rsdp->XsdtAddress;
  N = (*(UINT32 *)(Xsdt + 4) - 36) / 8;
  for (I = 0; I < N && Madt == NULL; I++) {
    UINT8 *T = (UINT8 *)(UINTN)ReadUnaligned64 ((UINT64 *)(Xsdt + 36 + I * 8));
    if (T != NULL && CompareMem (T, "APIC", 4) == 0) Madt = T;
  }
  if (Madt == NULL) {
    DEBUG ((EFI_D_WARN, "MpBridge: no MADT\n"));
    return;
  }
  for (Off = 0x2C; Off + 2 <= *(UINT32 *)(Madt + 4) && Madt[Off + 1] != 0; Off += Madt[Off + 1]) {
    UINT32 Uid;
    if (Madt[Off] != 0x0B || Madt[Off + 1] < 0x50) continue;
    Uid = ReadUnaligned32 ((UINT32 *)(Madt + Off + 8));
    if (Uid >= MPB_PAGES) continue;
    WriteUnaligned32 ((UINT32 *)(Madt + Off + 0x10), 0);
    WriteUnaligned64 ((UINT64 *)(Madt + Off + 0x18), mMpbPages + Uid * EFI_PAGE_SIZE);
    if (ReadUnaligned32 ((UINT32 *)(Madt + Off + 0x0C)) & 1) Cores++;
  }
  Madt[9] = 0;
  Madt[9] = CalculateCheckSum8 (Madt, *(UINT32 *)(Madt + 4));

  for (I = 1; I < 8; I++) {
    ZeroMem (&Smc, sizeof (Smc));
    Smc.Arg0 = 0xC4000004; Smc.Arg1 = I << 8;
    ArmCallSmc (&Smc);
    if (Smc.Arg0 != 1) {
      DEBUG ((EFI_D_WARN, "MpBridge: cpu %u not off (%d)\n", I, (INTN)Smc.Arg0));
      return;
    }
  }
  mMpbMap = AllocatePool (0x10000);
  mMpbReady = mMpbMap != NULL && Cores > 1;
  DEBUG ((EFI_D_WARN, "MpBridge: parked pages at %lx, MADT %p with %u enabled cores, ready %u\n",
          mMpbPages, Madt, Cores, mMpbReady));
}

STATIC
VOID
MpBridgePatch (VOID)
{
  UINTN                 Size = 0x10000, Key, DescSize, I, Found = 0, Patched = 0;
  UINT32                Ver, New[14];
  UINT8                 *P, *End;
  EFI_MEMORY_DESCRIPTOR *D;

  if (!mMpbReady) return;
  if (EFI_ERROR (gBS->GetMemoryMap (&Size, (EFI_MEMORY_DESCRIPTOR *)mMpbMap, &Key, &DescSize, &Ver))) {
    DEBUG ((EFI_D_WARN, "MpBridge: GetMemoryMap failed\n"));
    return;
  }
  CopyMem (New, mMpbStubNew, sizeof (New));
  New[5] |= (UINT32)(mMpbPages & 0xFFFF) << 5;
  New[6] |= (UINT32)((mMpbPages >> 16) & 0xFFFF) << 5;

  for (I = 0; I + DescSize <= Size; I += DescSize) {
    D = (EFI_MEMORY_DESCRIPTOR *)(mMpbMap + I);
    if (D->Type != EfiLoaderCode && D->Type != EfiLoaderData) continue;
    P   = (UINT8 *)(UINTN)D->PhysicalStart;
    End = P + D->NumberOfPages * EFI_PAGE_SIZE - 0x58;
    for (; P <= End; P += 4) {
      if (*(UINT32 *)P != 0x10000081) continue;
      if (CompareMem (P, mMpbStubHead, 16) != 0 || CompareMem (P + 0x20, mMpbStubOrig, 56) != 0) continue;
      Found++;
      if (D->Attribute & (EFI_MEMORY_RO | EFI_MEMORY_WP)) continue;
      CopyMem (P + 0x20, New, sizeof (New));
      WriteBackDataCacheRange (P + 0x20, sizeof (New));
      InvalidateInstructionCacheRange (P + 0x20, sizeof (New));
      if (CompareMem (P + 0x20, New, sizeof (New)) == 0) Patched++;
    }
  }
  DEBUG ((EFI_D_WARN, "MpBridge: startup stub found %u, patched %u (parked %lx)\n", Found, Patched, mMpbPages));
}
STATIC
VOID
EFIAPI
OnReadyToBoot (
  IN EFI_EVENT  Event,
  IN VOID      *Context)
{
  EFI_HANDLE             *Handles = NULL;
  UINTN                  Count = 0;
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;

  gBS->CloseEvent (Event);
  if (mUfsHandle != NULL) {
    EFI_STATUS S = gBS->ConnectController (mUfsHandle, NULL, NULL, TRUE);
    DEBUG ((EFI_D_WARN, "MwUfs: connect UFS: %r\n", S));
  }
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles))) {
    DEBUG ((EFI_D_WARN, "MwUfs: no block devices\n"));
    return;
  }
  for (UINTN i = 0; i < Count; i++) {
    CHAR16 *Text = NULL;
    if (EFI_ERROR (gBS->HandleProtocol (Handles[i], &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo))) {
      continue;
    }
    Text = ConvertDevicePathToText (DevicePathFromHandle (Handles[i]), TRUE, TRUE);
    DEBUG ((EFI_D_WARN, "MwUfs: blk %u %a blocks %lx x %u  %s\n", (UINT32)i,
            BlockIo->Media->LogicalPartition ? "part" : "disk", BlockIo->Media->LastBlock + 1,
            BlockIo->Media->BlockSize, Text != NULL ? Text : L"?"));
    if (Text != NULL) {
      FreePool (Text);
    }
  }
  FreePool (Handles);
}

STATIC
VOID
EFIAPI
OnExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID      *Context)
{
  MpBridgePatch ();
  UfsW (UFS_HCE, 0);
  MicroSecondDelay (1000);
  UfsDeviceResetCtrl (0);
  MicroSecondDelay (15);
  UfsDeviceResetCtrl (1);
  MicroSecondDelay (15000);
}

EFI_STATUS
EFIAPI
MwUfsEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable)
{
  UINT8       *Mark = (UINT8 *)(UINTN)0x200000000ULL;
  EFI_STATUS  Status;
  EFI_HANDLE  Handle = NULL;

  if (CompareMem (Mark, "MWUFSEXP", 8) == 0) {
    ZeroMem (Mark, 16);
    WriteBackDataCacheRange (Mark, 16);
    UfsExperiment ();
    return EFI_SUCCESS;
  }

  Status = gBS->InstallMultipleProtocolInterfaces (&Handle, &gEdkiiUfsHcPlatformProtocolGuid, &mUfsHcPlatform, NULL);
  DEBUG ((EFI_D_WARN, "MwUfs: platform protocol %r\n", Status));
  Status = gBS->InstallMultipleProtocolInterfaces (&mUfsHandle, &gEdkiiUfsHostControllerProtocolGuid, &mUfsHc,
                                                   &gEfiDevicePathProtocolGuid, &mUfsDevicePath, NULL);
  DEBUG ((EFI_D_WARN, "MwUfs: UFS host controller protocol %r\n", Status));

  {
    EFI_EVENT EndOfDxe;
    gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnEndOfDxe, NULL, &gEfiEndOfDxeEventGroupGuid, &EndOfDxe);
  }
  EfiCreateEventReadyToBootEx (TPL_CALLBACK, OnReadyToBoot, NULL, &mReadyToBoot);
  return gBS->CreateEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_NOTIFY, OnExitBootServices, NULL, &mExitBs);
}
