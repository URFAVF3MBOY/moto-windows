#include <PiDxe.h>

#include <Guid/EventGroup.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/RealTimeClockLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeLib.h>

#define PMIF_BASE       0x1C804000
#define PMIF_SIZE       SIZE_4KB
#define PMIF_CH         0x880
#define PMIF_ACC        (PMIF_CH + 0x00)
#define PMIF_WDATA      (PMIF_CH + 0x04)
#define PMIF_RDATA      (PMIF_CH + 0x14)
#define PMIF_VLD        (PMIF_CH + 0x24)
#define PMIF_STA        (PMIF_CH + 0x28)
#define PMIF_IDLE       0
#define PMIF_WFVLDCLR   6

#define MT6685_SID      9u
#define TOP_DIG_WPK     0x3A8
#define TOP_DIG_WPK_H   0x3A9
#define SCK_CKPDN_SET   0x515
#define SCK_CKPDN_CLR   0x516
#define RTC_MCLK_PDN    0x10

#define RTC_BASE        0x580
#define RTC_BBPU        (RTC_BASE + 0x08)
#define RTC_TC_SEC      (RTC_BASE + 0x12)
#define RTC_WRTGR       (RTC_BASE + 0x42)
#define BBPU_KEY        0x4300
#define BBPU_CBUSY      BIT6
#define BBPU_RELOAD     BIT5

#define RTC_MIN_YEAR    1968
#define RTC_MAX_YEAR    (RTC_MIN_YEAR + 127)

STATIC UINTN      mPmif = PMIF_BASE;
STATIC EFI_EVENT  mVirtualEvent;

STATIC
BOOLEAN
PmifWait (
  UINT32  State
  )
{
  for (UINTN i = 0; i < 20000; i++) {
    if (((MmioRead32 (mPmif + PMIF_STA) >> 1) & 7) == State) {
      return TRUE;
    }

    MicroSecondDelay (1);
  }

  return FALSE;
}

STATIC
EFI_STATUS
PmicRead (
  UINT32  Addr,
  UINT32  Bytes,
  UINT32  *Val
  )
{
  if (!PmifWait (PMIF_IDLE)) {
    return EFI_DEVICE_ERROR;
  }

  MmioWrite32 (mPmif + PMIF_ACC, (3u << 30) | (MT6685_SID << 24) | ((Bytes - 1) << 16) | Addr);
  if (!PmifWait (PMIF_WFVLDCLR)) {
    return EFI_DEVICE_ERROR;
  }

  *Val = MmioRead32 (mPmif + PMIF_RDATA) & (Bytes == 2 ? 0xFFFF : 0xFF);
  MmioWrite32 (mPmif + PMIF_VLD, 1);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
PmicWrite (
  UINT32  Addr,
  UINT32  Bytes,
  UINT32  Val
  )
{
  if (!PmifWait (PMIF_IDLE)) {
    return EFI_DEVICE_ERROR;
  }

  MmioWrite32 (mPmif + PMIF_WDATA, Val);
  MmioWrite32 (mPmif + PMIF_ACC, (3u << 30) | (1u << 29) | (MT6685_SID << 24) | ((Bytes - 1) << 16) | Addr);
  return PmifWait (PMIF_IDLE) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

STATIC
VOID
RtcMclk (
  BOOLEAN  On
  )
{
  PmicWrite (TOP_DIG_WPK, 1, 0x15);
  PmicWrite (TOP_DIG_WPK_H, 1, 0x63);
  PmicWrite (On ? SCK_CKPDN_CLR : SCK_CKPDN_SET, 1, RTC_MCLK_PDN);
  MicroSecondDelay (1000);
}

STATIC
EFI_STATUS
RtcTrigger (
  VOID
  )
{
  UINT32      Bbpu;
  EFI_STATUS  Status;

  Status = PmicWrite (RTC_WRTGR, 2, 1);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (UINTN i = 0; i < 1000; i++) {
    Status = PmicRead (RTC_BBPU, 2, &Bbpu);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    if ((Bbpu & BBPU_CBUSY) == 0) {
      return EFI_SUCCESS;
    }

    MicroSecondDelay (100);
  }

  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
RtcReadCounters (
  UINT32  Tc[7]
  )
{
  UINT32      Bbpu;
  UINT32      Sec;
  EFI_STATUS  Status;

  for (UINTN Try = 0; Try < 3; Try++) {
    RtcMclk (TRUE);
    Status = PmicRead (RTC_BBPU, 2, &Bbpu);
    if (!EFI_ERROR (Status)) {
      Status = PmicWrite (RTC_BBPU, 2, Bbpu | BBPU_KEY | BBPU_RELOAD);
    }

    if (!EFI_ERROR (Status)) {
      Status = RtcTrigger ();
    }

    RtcMclk (FALSE);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    for (UINTN i = 0; i < 7; i++) {
      Status = PmicRead (RTC_TC_SEC + 2 * (UINT32)i, 2, &Tc[i]);
      if (EFI_ERROR (Status)) {
        return Status;
      }
    }

    Status = PmicRead (RTC_TC_SEC, 2, &Sec);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    if ((Sec & 0x3F) >= (Tc[0] & 0x3F)) {
      return EFI_SUCCESS;
    }
  }

  return EFI_SUCCESS;
}

STATIC
BOOLEAN
TimeValid (
  IN EFI_TIME  *T
  )
{
  STATIC CONST UINT8  Days[] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

  if ((T->Year < RTC_MIN_YEAR) || (T->Year > RTC_MAX_YEAR) || (T->Month < 1) || (T->Month > 12) ||
      (T->Day < 1) || (T->Day > Days[T->Month - 1]) || (T->Hour > 23) || (T->Minute > 59) || (T->Second > 59))
  {
    return FALSE;
  }

  if ((T->Month == 2) && (T->Day == 29) && !(((T->Year % 4) == 0) && (((T->Year % 100) != 0) || ((T->Year % 400) == 0)))) {
    return FALSE;
  }

  return TRUE;
}

EFI_STATUS
EFIAPI
LibGetTime (
  OUT EFI_TIME               *Time,
  OUT EFI_TIME_CAPABILITIES  *Capabilities
  )
{
  UINT32      Tc[7];
  EFI_STATUS  Status;

  if (Time == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Status = RtcReadCounters (Tc);
  if (EFI_ERROR (Status)) {
    return EFI_DEVICE_ERROR;
  }

  ZeroMem (Time, sizeof (*Time));
  Time->Second   = (UINT8)(Tc[0] & 0x3F);
  Time->Minute   = (UINT8)(Tc[1] & 0x3F);
  Time->Hour     = (UINT8)(Tc[2] & 0x1F);
  Time->Day      = (UINT8)(Tc[3] & 0x1F);
  Time->Month    = (UINT8)(Tc[5] & 0x0F);
  Time->Year     = (UINT16)(RTC_MIN_YEAR + (Tc[6] & 0x7F));
  Time->TimeZone = 0;
  Time->Daylight = 0;

  if (Capabilities != NULL) {
    Capabilities->Resolution = 1;
    Capabilities->Accuracy   = 50000000;
    Capabilities->SetsToZero = FALSE;
  }

  return TimeValid (Time) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

EFI_STATUS
EFIAPI
LibSetTime (
  IN EFI_TIME  *Time
  )
{
  UINT32      Tc[7];
  EFI_STATUS  Status;

  if ((Time == NULL) || !TimeValid (Time)) {
    return EFI_INVALID_PARAMETER;
  }

  Tc[0] = Time->Second;
  Tc[1] = Time->Minute;
  Tc[2] = Time->Hour;
  Tc[3] = Time->Day;
  Tc[5] = Time->Month;
  Tc[6] = (UINT32)(Time->Year - RTC_MIN_YEAR);

  RtcMclk (TRUE);
  Status = EFI_SUCCESS;
  for (UINTN i = 0; i < 7 && !EFI_ERROR (Status); i++) {
    if (i != 4) {
      Status = PmicWrite (RTC_TC_SEC + 2 * (UINT32)i, 2, Tc[i]);
    }
  }

  if (!EFI_ERROR (Status)) {
    Status = RtcTrigger ();
  }

  RtcMclk (FALSE);
  return EFI_ERROR (Status) ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
LibGetWakeupTime (
  OUT BOOLEAN   *Enabled,
  OUT BOOLEAN   *Pending,
  OUT EFI_TIME  *Time
  )
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
LibSetWakeupTime (
  IN  BOOLEAN   Enabled,
  OUT EFI_TIME  *Time
  )
{
  return EFI_UNSUPPORTED;
}

STATIC
VOID
EFIAPI
VirtualNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EfiConvertPointer (0, (VOID **)&mPmif);
}

EFI_STATUS
EFIAPI
LibRtcInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Desc;
  EFI_TIME                         Now;
  EFI_STATUS                       Status;

  Status = gDS->GetMemorySpaceDescriptor (PMIF_BASE, &Desc);
  if (EFI_ERROR (Status) || (Desc.GcdMemoryType == EfiGcdMemoryTypeNonExistent)) {
    Status = gDS->AddMemorySpace (EfiGcdMemoryTypeMemoryMappedIo, PMIF_BASE, PMIF_SIZE, EFI_MEMORY_UC | EFI_MEMORY_RUNTIME);
  } else {
    Status = gDS->SetMemorySpaceCapabilities (PMIF_BASE, PMIF_SIZE, Desc.Capabilities | EFI_MEMORY_UC | EFI_MEMORY_RUNTIME);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Mt6685Rtc: PMIF memory space: %r\n", Status));
  }

  Status = gDS->SetMemorySpaceAttributes (PMIF_BASE, PMIF_SIZE, EFI_MEMORY_UC | EFI_MEMORY_RUNTIME);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Mt6685Rtc: PMIF runtime attribute: %r\n", Status));
  }

  Status = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_NOTIFY, VirtualNotify, NULL, &gEfiEventVirtualAddressChangeGuid,
                  &mVirtualEvent);
  ASSERT_EFI_ERROR (Status);

  Status = LibGetTime (&Now, NULL);
  DEBUG ((DEBUG_WARN, "Mt6685Rtc: %r, %04u-%02u-%02u %02u:%02u:%02u UTC\n", Status, Now.Year, Now.Month, Now.Day,
    Now.Hour, Now.Minute, Now.Second));
  return EFI_SUCCESS;
}
