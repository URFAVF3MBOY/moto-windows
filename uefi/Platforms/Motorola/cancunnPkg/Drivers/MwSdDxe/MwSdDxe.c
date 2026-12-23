/** @file
  MwSdDxe - SD card (MSDC1) probe in UEFI.

  Every boot: card power on (MT6369 VMCH + VMC at 2.9 V) and the MSDC1 clocks, for MwSd.sys in Windows, which
  doesn't touch the PMIC (MwWifiCx uses the same PMIF channel).
  Probe: when Android left the marker "MWSDPRB1" at 0x200000000 (tools/sd/sdprobe.sh): powers the card,
  initialises it (SdCore.c, shared with the Windows driver MwSd.sys), reads the MBR and the first partition's boot
  sector, measures the read rate (4 MiB) and powers the card off again. "MWSDPRB2" adds a write test in the MBR
  gap (LBA 1-8, saved and restored; the partition starts at 63). The marker becomes "MWSDDONE"; MwUfsDxe then
  warm-resets to Android and readlog.sh shows the log.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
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
  SD_LOG (("MwSd: speed: %u x 64 KiB in %u ms = %u KiB/s (st %d, bus %u Hz)\n", n, Ms,
    Ms ? (UINT32)(n * 64 * 1000 / Ms) : 0, St, mSd.ClockHz));
}

STATIC
BOOLEAN
Same (CONST UINT32 *A, CONST UINT32 *B, UINT32 Words, CONST CHAR8 *What)
{
  for (UINT32 i = 0; i < Words; i++) {
    if (A[i] != B[i]) {
      SD_LOG (("MwSd: %a: MISMATCH at word %u: %08x != %08x\n", What, i, A[i], B[i]));
      return FALSE;
    }
  }
  SD_LOG (("MwSd: %a: ok (%u words)\n", What, Words));
  return TRUE;
}

STATIC
VOID
WriteTest (VOID)
{
  INT32 St;
  if ((St = SdRead (1, 8, mOrig)) != SD_OK) {
    SD_LOG (("MwSd: write test: can't read LBA 1-8 (%d), skipped\n", St));
    return;
  }
  SD_LOG (("MwSd: write test: LBA 1-8 saved (first words %08x %08x)\n", mOrig[0], mOrig[1]));
  for (UINT32 i = 0; i < 128 * 8; i++) {
    mPat[i] = 0x5D000000u | (i << 4) | (i & 0xF);
  }
  St = SdWrite (1, 8, mPat);
  SD_LOG (("MwSd: CMD25 write LBA 1+8: st %d\n", St));
  if (St == SD_OK && SdRead (1, 8, mBuf) == SD_OK) {
    Same (mPat, mBuf, 128 * 8, "multi-block write read back");
  }
  for (UINT32 i = 0; i < 128; i++) {
    mPat[i] = ~(0xA5000000u | i);
  }
  St = SdWrite (2, 1, mPat);
  SD_LOG (("MwSd: CMD24 write LBA 2: st %d\n", St));
  if (St == SD_OK && SdRead (2, 1, mBuf) == SD_OK) {
    Same (mPat, mBuf, 128, "single-block write read back");
  }
  St = SdWrite (1, 8, mOrig);
  SD_LOG (("MwSd: restore LBA 1-8: st %d\n", St));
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
    SD_LOG (("MwSd: %u+%03x: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n", Lba, o,
      B[o], B[o + 1], B[o + 2], B[o + 3], B[o + 4], B[o + 5], B[o + 6], B[o + 7], B[o + 8], B[o + 9], B[o + 10],
      B[o + 11], B[o + 12], B[o + 13], B[o + 14], B[o + 15]));
  }
}

STATIC
VOID
Probe (BOOLEAN Writes)
{
  INT32 St = SdInit (TRUE);
  SD_LOG (("MwSd: init st %d\n", St));
  if (St != SD_OK) {
    SdLogState (2);
    SdPowerOff ();
    return;
  }

  St = SdRead (0, 1, mBuf);
  SD_LOG (("MwSd: read LBA 0: st %d\n", St));
  if (St == SD_OK) {
    UINT8 *B = (UINT8 *)mBuf;
    CopyMem (mMbr, mBuf, 512);
    DumpSector (0, 0, 16);
    DumpSector (0, 0x1B0, 0x200);
    SD_LOG (("MwSd: MBR signature %02x%02x, partition 1 type %02x start %u size %u\n", B[510], B[511], B[0x1C2],
      ReadUnaligned32 ((UINT32 *)(B + 0x1C6)), ReadUnaligned32 ((UINT32 *)(B + 0x1CA))));
    UINT32 Start = ReadUnaligned32 ((UINT32 *)(B + 0x1C6));
    if (B[510] == 0x55 && B[511] == 0xAA && Start != 0) {
      St = SdRead (Start, 1, mBuf);
      SD_LOG (("MwSd: read LBA %u: st %d\n", Start, St));
      if (St == SD_OK) {
        DumpSector (Start, 0, 96);
      }
      St = SdRead (Start, 8, mBuf);
      SD_LOG (("MwSd: read LBA %u x8: st %d, last word %08x\n", Start, St, mBuf[128 * 8 - 1]));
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
    DEBUG ((EFI_D_WARN, "MwSd: card power on (VMCH/VMC 2.9 V)\n"));
    return EFI_SUCCESS;
  }
  CopyMem (Mark, "MWSDDONE", 8);
  WriteBackDataCacheRange (Mark, 32);
  DEBUG ((EFI_D_WARN, "MwSd: SD card probe%a\n", Writes ? " with write test (MBR gap)" : ""));
  Probe (Writes);
  DEBUG ((EFI_D_WARN, "MwSd: done\n"));
  return EFI_SUCCESS;
}
