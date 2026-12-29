/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>

#define SD_R32(pa)     MmioRead32 ((UINTN)(pa))
#define SD_W32(pa, v)  MmioWrite32 ((UINTN)(pa), (v))
#define SD_STALL(us)   MicroSecondDelay (us)
#define SD_LOG(x)      DebugPrint (EFI_D_WARN, SD_LOG_ARGS x)
#define SD_LOG_ARGS(...) __VA_ARGS__
#include "SdCore.c"

STATIC UINT32 mBuf[128 * 8];
STATIC UINT32 mMbr[128];
STATIC UINT32 mOrig[128 * 8];
STATIC UINT32 mPat[128 * 8];
STATIC UINT32 mBig[128 * 128];

STATIC
VOID
SpeedTest (UINT32 Start)
{
  UINT64 T0 = GetPerformanceCounter ();
  INT32  St = SD_OK;
  UINT32 n;
  for (n = 0; n < 64 && St == SD_OK; n++) {
    St = SdRead (Start + n * 128, 128, mBig);
  }
  UINT64 Ns = GetTimeInNanoSecond (GetPerformanceCounter () - T0);
  UINT32 Ms = (UINT32)(Ns / 1000000);
  SD_LOG (("sdcard: speed: %u x 64 KiB in %u ms = %u KiB/s (st %d, bus %u Hz)\n", n, Ms,
    Ms ? (UINT32)(n * 64 * 1000 / Ms) : 0, St, mSd.ClockHz));
}

STATIC
BOOLEAN
Same (CONST UINT32 *A, CONST UINT32 *B, UINT32 Words, CONST CHAR8 *What)
{
  for (UINT32 i = 0; i < Words; i++) {
    if (A[i] != B[i]) {
      SD_LOG (("sdcard: %a: MISMATCH at word %u: %08x != %08x\n", What, i, A[i], B[i]));
      return FALSE;
    }
  }
  SD_LOG (("sdcard: %a: ok (%u words)\n", What, Words));
  return TRUE;
}

STATIC
VOID
WriteTest (VOID)
{
  INT32 St;
  if ((St = SdRead (1, 8, mOrig)) != SD_OK) {
    SD_LOG (("sdcard: write test: can't read LBA 1-8 (%d), skipped\n", St));
    return;
  }
  SD_LOG (("sdcard: write test: LBA 1-8 saved (first words %08x %08x)\n", mOrig[0], mOrig[1]));
  for (UINT32 i = 0; i < 128 * 8; i++) {
    mPat[i] = 0x5D000000u | (i << 4) | (i & 0xF);
  }
  St = SdWrite (1, 8, mPat);
  SD_LOG (("sdcard: CMD25 write LBA 1+8: st %d\n", St));
  if (St == SD_OK && SdRead (1, 8, mBuf) == SD_OK) {
    Same (mPat, mBuf, 128 * 8, "multi-block write read back");
  }
  for (UINT32 i = 0; i < 128; i++) {
    mPat[i] = ~(0xA5000000u | i);
  }
  St = SdWrite (2, 1, mPat);
  SD_LOG (("sdcard: CMD24 write LBA 2: st %d\n", St));
  if (St == SD_OK && SdRead (2, 1, mBuf) == SD_OK) {
    Same (mPat, mBuf, 128, "single-block write read back");
  }
  St = SdWrite (1, 8, mOrig);
  SD_LOG (("sdcard: restore LBA 1-8: st %d\n", St));
  if (SdRead (1, 8, mBuf) == SD_OK) {
    Same (mOrig, mBuf, 128 * 8, "restored LBA 1-8");
  }
  if (SdRead (0, 1, mBuf) == SD_OK) {
    Same (mMbr, mBuf, 128, "MBR unchanged");
  }
}

STATIC
VOID
DumpSector (UINT32 Lba, UINT32 From, UINT32 To)
{
  UINT8 *B = (UINT8 *)mBuf;
  for (UINT32 o = From; o < To; o += 16) {
    SD_LOG (("sdcard: %u+%03x: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n", Lba, o,
      B[o], B[o + 1], B[o + 2], B[o + 3], B[o + 4], B[o + 5], B[o + 6], B[o + 7], B[o + 8], B[o + 9], B[o + 10],
      B[o + 11], B[o + 12], B[o + 13], B[o + 14], B[o + 15]));
  }
}

STATIC
VOID
Probe (BOOLEAN Writes)
{
  INT32 St = SdInit (TRUE);
  SD_LOG (("sdcard: init st %d\n", St));
  if (St != SD_OK) {
    SdLogState (2);
    SdPowerOff ();
    return;
  }

  St = SdRead (0, 1, mBuf);
  SD_LOG (("sdcard: read LBA 0: st %d\n", St));
  if (St == SD_OK) {
    UINT8 *B = (UINT8 *)mBuf;
    CopyMem (mMbr, mBuf, 512);
    DumpSector (0, 0, 16);
    DumpSector (0, 0x1B0, 0x200);
    SD_LOG (("sdcard: MBR signature %02x%02x, partition 1 type %02x start %u size %u\n", B[510], B[511], B[0x1C2],
      ReadUnaligned32 ((UINT32 *)(B + 0x1C6)), ReadUnaligned32 ((UINT32 *)(B + 0x1CA))));
    UINT32 Start = ReadUnaligned32 ((UINT32 *)(B + 0x1C6));
    if (B[510] == 0x55 && B[511] == 0xAA && Start != 0) {
      St = SdRead (Start, 1, mBuf);
      SD_LOG (("sdcard: read LBA %u: st %d\n", Start, St));
      if (St == SD_OK) {
        DumpSector (Start, 0, 96);
      }
      St = SdRead (Start, 8, mBuf);
      SD_LOG (("sdcard: read LBA %u x8: st %d, last word %08x\n", Start, St, mBuf[128 * 8 - 1]));
      SpeedTest (Start);
      if (Writes && Start >= 9) {
        WriteTest ();
      }
    }
  }
  SdLogState (3);
  SdPowerOff ();
}

EFI_STATUS
EFIAPI
MwSdEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable)
{
  UINT8 *Mark = (UINT8 *)(UINTN)0x200000000ULL;

  BOOLEAN Writes = CompareMem (Mark, "MWSDPRB2", 8) == 0;
  if (!Writes && CompareMem (Mark, "MWSDPRB1", 8) != 0) {
    SdClocksAndPins ();
    SdPowerCycle ();
    if ((SD_R32 (SD_GPIO + 0x200) & (1u << 14)) == 0) {
      DEBUG ((EFI_D_WARN, "sdcard: no card, power on (VMCH/VMC 2.9 V)\n"));
    } else if (SdSwitch18 ()) {
      DEBUG ((EFI_D_WARN, "sdcard: card power on (VMCH 2.9 V, I/O 1.8 V)\n"));
    } else {
      SdPowerCycle ();
      DEBUG ((EFI_D_WARN, "sdcard: card power on (VMCH/VMC 2.9 V)\n"));
    }
    return EFI_SUCCESS;
  }
  CopyMem (Mark, "MWSDDONE", 8);
  WriteBackDataCacheRange (Mark, 32);
  DEBUG ((EFI_D_WARN, "sdcard: SD card probe%a\n", Writes ? " with write test (MBR gap)" : ""));
  Probe (Writes);
  DEBUG ((EFI_D_WARN, "sdcard: done\n"));
  return EFI_SUCCESS;
}
