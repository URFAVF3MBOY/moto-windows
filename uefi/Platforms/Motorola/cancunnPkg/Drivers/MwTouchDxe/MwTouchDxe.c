/**
  MwTouchDxe - first bring-up of the ILITEK ILI7807S TDDI touch controller on cancunn (MT6855).

  Milestone 1 (this file): prove the whole SPI path works without touching the firmware:
    clocks + pinmux for SPI3 -> DMA SPI transfers -> ILITEK "ICE mode" -> read chip ID (0x4009C).
  Everything is written to the UEFI RAM log (read from Android with readlog.sh).

  Hardware (from the MT6855 kernel DT / drivers, and live register reads in Android, 2026-12-08):
    SPI3 @ 0x11013000 ("mediatek,mt6983-spi": IPM design, enhanced timing), chip-select 1, pad-select 1
    spi_sel mux:   topckgen CLK_CFG_3 (0x10000040) bits 24..26 (1 = univpll_d6_d2, 208 MHz), bit 31 = power down
                   set/clr at +4/+8, latched by CLK_CFG_UPDATE (0x10000004) bit 15
    SPI3 bus gate: pericfg_ao 0x11036000, bit 14, status +0x10 (1 = gated), clear (= clock on) +0x2C
    Pins (GPIO base 0x10005000): GPIO73..76 mode 2 = SPI3 CLK/CSB/MO/MI, GPIO3 = touch reset (out, high),
                   GPIO22 = touch interrupt (in, low = data ready)
  ILITEK v3 framing (Motorola ilitek_v3_mmi): 0x82 = write, 0x83 = read, 0xA3 = ack.
    ICE mode: enter 82 25 62 10 18, register read 82 25 a0 a1 a2 then 83 + 4 bytes, exit 82 1B 62 10 18.

  This is an independent implementation from register documentation; no Linux driver code is copied.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define TOPCKGEN            0x10000000UL
#define   CLK_CFG_UPDATE    0x004
#define   CLK_CFG_3         0x040
#define   CLK_CFG_3_SET     0x044
#define   CLK_CFG_3_CLR     0x048
#define   SPI_SEL_SHIFT     24
#define   SPI_SEL_MASK      (0x7u << SPI_SEL_SHIFT)
#define   SPI_SEL_PDN       BIT31
#define   SPI_SEL_UPD       BIT15
#define PERICFG_AO          0x11036000UL
#define   PERAO0_STA        0x010
#define   PERAO0_CLR        0x02C
#define   SPI3_CG           BIT14
#define GPIO_BASE           0x10005000UL
#define IOCFG_BM            0x11D30000UL
#define   GPIO_DIR(p)       (0x000 + ((p) / 32) * 0x10)
#define   GPIO_DOUT(p)      (0x100 + ((p) / 32) * 0x10)
#define   GPIO_DIN(p)       (0x200 + ((p) / 32) * 0x10)
#define   GPIO_MODE(p)      (0x300 + ((p) / 8) * 0x10)
#define   SET_OFS           0x4
#define   CLR_OFS           0x8
#define SPI3                0x11013000UL
#define   SPI_CFG0          0x00
#define   SPI_CFG1          0x04
#define   SPI_TX_SRC        0x08
#define   SPI_RX_DST        0x0C
#define   SPI_CMD           0x18
#define   SPI_STATUS0       0x1C
#define   SPI_STATUS1       0x20
#define   SPI_PAD_SEL       0x24
#define   SPI_CFG2          0x28
#define   SPI_TX_SRC_64     0x2C
#define   SPI_RX_DST_64     0x30
#define   SPI_CFG3          0x40
#define   CMD_ACT           BIT0
#define   CMD_RST           BIT2
#define   CMD_RX_DMA        BIT10
#define   CMD_TX_DMA        BIT11
#define   CMD_TXMSBF        BIT12
#define   CMD_RXMSBF        BIT13

#define TP_RST_PIN          3
#define TP_INT_PIN          22
STATIC UINT32 SCK_HALF_TICKS = 21;

#define ILI_SPI_WRITE       0x82
#define ILI_SPI_READ        0x83
#define ILI_PID_ADDR        0x4009C

STATIC BOOLEAN IntLow (VOID);
STATIC UINT8 *mTx;
STATIC UINT8 *mRx;
STATIC UINT32 mPad = 0;
STATIC BOOLEAN mUsePio = FALSE;

STATIC
VOID
LogPins (CONST CHAR8 *When)
{
  STATIC CONST UINT8 Pins[] = { TP_RST_PIN, TP_INT_PIN, 73, 74, 75, 76 };
  for (UINTN i = 0; i < ARRAY_SIZE (Pins); i++) {
    UINT32 p = Pins[i];
    DEBUG ((EFI_D_WARN, "MwTouch: %a GPIO%u mode=%u dir=%u dout=%u din=%u\n", When, p,
            (MmioRead32 (GPIO_BASE + GPIO_MODE (p)) >> ((p % 8) * 4)) & 0xF,
            (MmioRead32 (GPIO_BASE + GPIO_DIR (p)) >> (p % 32)) & 1,
            (MmioRead32 (GPIO_BASE + GPIO_DOUT (p)) >> (p % 32)) & 1,
            (MmioRead32 (GPIO_BASE + GPIO_DIN (p)) >> (p % 32)) & 1));
  }
}

STATIC
VOID
Spi3PowerUp (VOID)
{
  UINT32 Cfg3 = MmioRead32 (TOPCKGEN + CLK_CFG_3);
  UINT32 Cg   = MmioRead32 (PERICFG_AO + PERAO0_STA);
  DEBUG ((EFI_D_WARN, "MwTouch: before: CLK_CFG_3=%08x (spi src %u pdn %u) PERAO0_CG=%08x (spi3 gated %u)\n",
          Cfg3, (Cfg3 >> SPI_SEL_SHIFT) & 7, (Cfg3 >> 31) & 1, Cg, (Cg >> 14) & 1));
  LogPins ("before");

  MmioWrite32 (TOPCKGEN + CLK_CFG_3_CLR, SPI_SEL_MASK | SPI_SEL_PDN);
  MmioWrite32 (TOPCKGEN + CLK_CFG_3_SET, 1u << SPI_SEL_SHIFT);
  MmioWrite32 (TOPCKGEN + CLK_CFG_UPDATE, SPI_SEL_UPD);
  MmioWrite32 (PERICFG_AO + PERAO0_CLR, SPI3_CG);
  gBS->Stall (10);

  for (UINT32 p = 73; p <= 76; p++) {
    MmioWrite32 (GPIO_BASE + GPIO_MODE (p) + CLR_OFS, 0xFu << ((p % 8) * 4));
    MmioWrite32 (GPIO_BASE + GPIO_MODE (p) + SET_OFS, 0x2u << ((p % 8) * 4));
  }
  MmioWrite32 (GPIO_BASE + GPIO_MODE (TP_RST_PIN) + CLR_OFS, 0xFu << ((TP_RST_PIN % 8) * 4));
  MmioWrite32 (GPIO_BASE + GPIO_DOUT (TP_RST_PIN) + SET_OFS, 1u << (TP_RST_PIN % 32));
  MmioWrite32 (GPIO_BASE + GPIO_DIR (TP_RST_PIN) + SET_OFS, 1u << (TP_RST_PIN % 32));
  MmioWrite32 (GPIO_BASE + GPIO_MODE (TP_INT_PIN) + CLR_OFS, 0xFu << ((TP_INT_PIN % 8) * 4));
  MmioWrite32 (GPIO_BASE + GPIO_DIR (TP_INT_PIN) + CLR_OFS, 1u << (TP_INT_PIN % 32));

  DEBUG ((EFI_D_WARN, "MwTouch: GPIO22 pad before: IES60=%u A0=%u 80=%u F0=%u\n",
          (MmioRead32 (IOCFG_BM + 0x60) >> 31) & 1, (MmioRead32 (IOCFG_BM + 0xA0) >> 31) & 1,
          (MmioRead32 (IOCFG_BM + 0x80) >> 31) & 1, (MmioRead32 (IOCFG_BM + 0xF0) >> 29) & 1));
  MmioWrite32 (IOCFG_BM + 0x60 + SET_OFS, BIT31);
  MmioWrite32 (IOCFG_BM + 0xA0 + SET_OFS, BIT31);
  MmioWrite32 (IOCFG_BM + 0x80 + CLR_OFS, BIT31);
  MmioWrite32 (IOCFG_BM + 0xF0 + SET_OFS, BIT29);
  DEBUG ((EFI_D_WARN, "MwTouch: GPIO22 pad after:  IES60=%u A0=%u 80=%u F0=%u  DIN=%u\n",
          (MmioRead32 (IOCFG_BM + 0x60) >> 31) & 1, (MmioRead32 (IOCFG_BM + 0xA0) >> 31) & 1,
          (MmioRead32 (IOCFG_BM + 0x80) >> 31) & 1, (MmioRead32 (IOCFG_BM + 0xF0) >> 29) & 1,
          (MmioRead32 (GPIO_BASE + GPIO_DIN (TP_INT_PIN)) >> (TP_INT_PIN % 32)) & 1));

  Cfg3 = MmioRead32 (TOPCKGEN + CLK_CFG_3);
  Cg   = MmioRead32 (PERICFG_AO + PERAO0_STA);
  DEBUG ((EFI_D_WARN, "MwTouch: after:  CLK_CFG_3=%08x (spi src %u pdn %u) PERAO0_CG=%08x (spi3 gated %u)\n",
          Cfg3, (Cfg3 >> SPI_SEL_SHIFT) & 7, (Cfg3 >> 31) & 1, Cg, (Cg >> 14) & 1));
  LogPins ("after ");
}

STATIC
VOID
Spi3Init (VOID)
{
  MmioWrite32 (SPI3 + SPI_CMD, CMD_RST);
  MmioWrite32 (SPI3 + SPI_CMD, 0);
  MmioWrite32 (SPI3 + SPI_CFG2, ((SCK_HALF_TICKS - 1) << 16) | (SCK_HALF_TICKS - 1));
  MmioWrite32 (SPI3 + SPI_CFG0, ((SCK_HALF_TICKS * 2 - 1) << 16) | (SCK_HALF_TICKS * 2 - 1));
  MmioWrite32 (SPI3 + SPI_CFG1, (SCK_HALF_TICKS * 2 - 1));
  MmioWrite32 (SPI3 + SPI_CMD, CMD_TXMSBF | CMD_RXMSBF);
  MmioWrite32 (SPI3 + SPI_PAD_SEL, mPad);
  MmioWrite32 (SPI3 + SPI_CFG3, 0);
  DEBUG ((EFI_D_WARN, "MwTouch: SPI3 CFG0=%08x CFG1=%08x CFG2=%08x CMD=%08x PAD=%08x\n",
          MmioRead32 (SPI3 + SPI_CFG0), MmioRead32 (SPI3 + SPI_CFG1), MmioRead32 (SPI3 + SPI_CFG2),
          MmioRead32 (SPI3 + SPI_CMD), MmioRead32 (SPI3 + SPI_PAD_SEL)));
}

STATIC
EFI_STATUS
Spi3XferPio (CONST UINT8 *Tx, UINT8 *Rx, UINTN Len)
{
  UINT32 W;
  if (Len == 0 || Len > 32) {
    return EFI_INVALID_PARAMETER;
  }
  MmioWrite32 (SPI3 + SPI_CFG1, ((UINT32)(Len - 1) << 16) | (SCK_HALF_TICKS * 2 - 1));
  for (UINTN i = 0; i < Len; i += 4) {
    W = 0;
    for (UINTN b = 0; b < 4 && i + b < Len; b++) {
      W |= (UINT32)Tx[i + b] << (8 * b);
    }
    MmioWrite32 (SPI3 + 0x10 , W);
  }
  (VOID)MmioRead32 (SPI3 + SPI_STATUS0);
  UINT32 Cmd = MmioRead32 (SPI3 + SPI_CMD) & ~(CMD_TX_DMA | CMD_RX_DMA);
  MmioWrite32 (SPI3 + SPI_CMD, Cmd | CMD_ACT);
  for (UINTN t = 0; t < 100000; t++) {
    if (MmioRead32 (SPI3 + SPI_STATUS0) & BIT0) {
      MmioWrite32 (SPI3 + SPI_CMD, Cmd & ~CMD_ACT);
      for (UINTN i = 0; i < Len; i += 4) {
        W = MmioRead32 (SPI3 + 0x14 );
        for (UINTN b = 0; b < 4 && i + b < Len; b++) {
          if (Rx != NULL) {
            Rx[i + b] = (UINT8)(W >> (8 * b));
          }
        }
      }
      return EFI_SUCCESS;
    }
    gBS->Stall (1);
  }
  DEBUG ((EFI_D_ERROR, "MwTouch: PIO timeout STATUS1=%08x\n", MmioRead32 (SPI3 + SPI_STATUS1)));
  MmioWrite32 (SPI3 + SPI_CMD, CMD_RST);
  MmioWrite32 (SPI3 + SPI_CMD, CMD_TXMSBF | CMD_RXMSBF);
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
Spi3Xfer (CONST UINT8 *Tx, UINT8 *Rx, UINTN Len)
{
  UINT32 Cmd;

  if (Len == 0 || Len > SIZE_4KB) {
    return EFI_INVALID_PARAMETER;
  }

  if (mUsePio) {
    return Spi3XferPio (Tx, Rx, Len);
  }

  ZeroMem (mTx, SIZE_4KB);
  SetMem (mRx, SIZE_4KB, 0xA5);
  CopyMem (mTx, Tx, Len);
  WriteBackDataCacheRange (mTx, SIZE_4KB);
  WriteBackInvalidateDataCacheRange (mRx, SIZE_4KB);

  MmioWrite32 (SPI3 + SPI_CFG1, ((UINT32)(Len - 1) << 16) | (SCK_HALF_TICKS * 2 - 1));
  MmioWrite32 (SPI3 + SPI_TX_SRC, (UINT32)(UINTN)mTx);
  MmioWrite32 (SPI3 + SPI_RX_DST, (UINT32)(UINTN)mRx);
  MmioWrite32 (SPI3 + SPI_TX_SRC_64, (UINT32)((UINT64)(UINTN)mTx >> 32));
  MmioWrite32 (SPI3 + SPI_RX_DST_64, (UINT32)((UINT64)(UINTN)mRx >> 32));

  (VOID)MmioRead32 (SPI3 + SPI_STATUS0);
  Cmd = MmioRead32 (SPI3 + SPI_CMD) | CMD_TX_DMA | CMD_RX_DMA;
  MmioWrite32 (SPI3 + SPI_CMD, Cmd);
  MmioWrite32 (SPI3 + SPI_CMD, Cmd | CMD_ACT);

  for (UINTN t = 0; t < 100000; t++) {
    if (MmioRead32 (SPI3 + SPI_STATUS0) & BIT0) {
      MmioWrite32 (SPI3 + SPI_CMD, Cmd & ~(CMD_TX_DMA | CMD_RX_DMA | CMD_ACT));
      InvalidateDataCacheRange (mRx, SIZE_4KB);
      if (Rx != NULL) {
        CopyMem (Rx, mRx, Len);
      }
      return EFI_SUCCESS;
    }
    gBS->Stall (1);
  }

  DEBUG ((EFI_D_ERROR, "MwTouch: SPI3 transfer timeout (STATUS1=%08x CMD=%08x)\n",
          MmioRead32 (SPI3 + SPI_STATUS1), MmioRead32 (SPI3 + SPI_CMD)));
  MmioWrite32 (SPI3 + SPI_CMD, CMD_RST);
  MmioWrite32 (SPI3 + SPI_CMD, CMD_TXMSBF | CMD_RXMSBF);
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
IceWrite (CONST UINT8 *Payload, UINTN Len)
{
  UINT8 Buf[64];
  Buf[0] = ILI_SPI_WRITE;
  CopyMem (&Buf[1], Payload, Len);
  return Spi3Xfer (Buf, NULL, Len + 1);
}

STATIC
EFI_STATUS
IceReadReg (UINT32 Addr, UINT32 *Value)
{
  UINT8      Cmd[4] = { 0x25, (UINT8)Addr, (UINT8)(Addr >> 8), (UINT8)(Addr >> 16) };
  UINT8      Tx[5]  = { ILI_SPI_READ, 0, 0, 0, 0 };
  UINT8      Rx[5];
  EFI_STATUS Status;

  Status = IceWrite (Cmd, sizeof (Cmd));
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = Spi3Xfer (Tx, Rx, sizeof (Tx));
  if (EFI_ERROR (Status)) {
    return Status;
  }
  *Value = Rx[1] | (Rx[2] << 8) | (Rx[3] << 16) | ((UINT32)Rx[4] << 24);
  return EFI_SUCCESS;
}

STATIC
VOID
TpReset (VOID)
{
  MmioWrite32 (GPIO_BASE + GPIO_DOUT (TP_RST_PIN) + SET_OFS, 1u << (TP_RST_PIN % 32));
  gBS->Stall (1000);
  MmioWrite32 (GPIO_BASE + GPIO_DOUT (TP_RST_PIN) + CLR_OFS, 1u << (TP_RST_PIN % 32));
  gBS->Stall (5000);
  MmioWrite32 (GPIO_BASE + GPIO_DOUT (TP_RST_PIN) + SET_OFS, 1u << (TP_RST_PIN % 32));
  gBS->Stall (50000);
}

STATIC
VOID
TryChipId (CONST CHAR8 *Label)
{
  STATIC CONST UINT8 IceEnter[] = { 0x25, 0x62, 0x10, 0x18 };
  STATIC CONST UINT8 IceExit[]  = { 0x1B, 0x62, 0x10, 0x18 };
  UINT32     Pid = 0;
  EFI_STATUS Status;

  Spi3Init ();
  Status = IceWrite (IceEnter, sizeof (IceEnter));
  gBS->Stall (1000);
  if (!EFI_ERROR (Status)) {
    Status = IceReadReg (ILI_PID_ADDR, &Pid);
  }
  DEBUG ((EFI_D_WARN, "MwTouch: [%a] pad=%u %a: chip ID %08x (%r)%a\n", Label, mPad, mUsePio ? "PIO" : "DMA",
          Pid, Status, ((Pid >> 16) == 0x7807) ? "  <== ILI7807 FOUND" : ""));
  IceWrite (IceExit, sizeof (IceExit));
  gBS->Stall (1000);
}

STATIC
EFI_STATUS
IceWriteReg (UINT32 Addr, UINT32 Data, UINTN Len)
{
  UINT8 Cmd[8] = { 0x25, (UINT8)Addr, (UINT8)(Addr >> 8), (UINT8)(Addr >> 16) };
  for (UINTN i = 0; i < Len; i++) {
    Cmd[4 + i] = (UINT8)(Data >> (8 * i));
  }
  return IceWrite (Cmd, 4 + Len);
}

STATIC
EFI_STATUS
IramProgram (UINT32 MemStart, CONST UINT8 *Data, UINT32 Len)
{
  STATIC UINT8 Buf[5 + 2048 + 4];
  for (UINT32 Off = 0; Off < Len; Off += 2048) {
    UINT32 Chunk = (Len - Off > 2048) ? 2048 : (Len - Off);
    UINT32 Addr  = MemStart + Off;
    UINT32 Pad   = (4 - (Chunk % 4)) % 4;
    Buf[0] = ILI_SPI_WRITE; Buf[1] = 0x25;
    Buf[2] = (UINT8)Addr; Buf[3] = (UINT8)(Addr >> 8); Buf[4] = (UINT8)(Addr >> 16);
    CopyMem (&Buf[5], Data + Off, Chunk);
    SetMem (&Buf[5 + Chunk], Pad, 0xFF);
    EFI_STATUS Status = Spi3Xfer (Buf, NULL, 5 + Chunk + Pad);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "MwTouch: IRAM write @%x failed: %r\n", Addr, Status));
      return Status;
    }
  }
  return EFI_SUCCESS;
}

STATIC
UINT32
HwDmaCrc (UINT32 Start, UINT32 Size)
{
  UINT32 Busy = 0, Crc = 0;
  IceWriteReg (0x072104, Start, 4);
  IceWriteReg (0x072108, 0x80000001, 4);
  IceWriteReg (0x072114, 0x0002725C, 4);
  IceWriteReg (0x072118, 0x80000000, 4);
  IceWriteReg (0x07211C, Size, 4);
  IceWriteReg (0x041016, 0x00, 1);
  IceWriteReg (0x041017, 0x03, 1);
  IceWriteReg (0x041016, 0x01, 1);
  IceWriteReg (0x072100, 0x02000000, 4);
  IceWriteReg (0x048006, 0x2, 1);
  IceWriteReg (0x072100, 0x01000000, 4);
  for (UINTN i = 0; i < 50; i++) {
    gBS->Stall (1000);
    IceReadReg (0x048006, &Busy);
    if (Busy & 0x02) {
      break;
    }
  }
  IceReadReg (0x04101C, &Crc);
  return Crc;
}

#pragma pack(1)
typedef struct { CHAR8 Magic[8]; UINT32 Count; UINT32 Rsvd; } TPFW_HDR;
typedef struct { UINT32 MemStart; UINT32 Len; UINT32 Crc; UINT32 Offset; } TPFW_BLK;
#pragma pack()

STATIC
BOOLEAN
UploadFirmware (CONST UINT8 *Blob)
{
  STATIC CONST UINT8 IceEnter[] = { 0x25, 0x62, 0x10, 0x18 };
  STATIC CONST UINT8 IceExit[]  = { 0x1B, 0x62, 0x10, 0x18 };
  CONST TPFW_HDR *H = (CONST TPFW_HDR *)Blob;
  CONST TPFW_BLK *B = (CONST TPFW_BLK *)(Blob + sizeof (TPFW_HDR));
  UINT32          Dma1[5];
  STATIC CONST UINT32 Dma1Regs[5] = { 0x072104, 0x072108, 0x072114, 0x072118, 0x07211C };
  BOOLEAN         Ok = TRUE;

  if (CompareMem (H->Magic, "MWTPFW01", 8) != 0 || H->Count == 0 || H->Count > 8) {
    DEBUG ((EFI_D_ERROR, "MwTouch: no firmware blob (MWTPFW01) in RAM\n"));
    return FALSE;
  }

  TpReset ();
  Spi3Init ();
  IceWrite (IceEnter, sizeof (IceEnter));
  gBS->Stall (1000);

  for (UINTN i = 0; i < 5; i++) {
    IceReadReg (Dma1Regs[i], &Dma1[i]);
  }

  for (UINT32 i = 0; i < H->Count; i++) {
    if (EFI_ERROR (IramProgram (B[i].MemStart, Blob + B[i].Offset, B[i].Len))) {
      Ok = FALSE;
      break;
    }
    UINT32 Crc = HwDmaCrc (B[i].MemStart, B[i].Len - 4);
    DEBUG ((EFI_D_WARN, "MwTouch: block %u -> IRAM %06x len %x: crc file %08x chip %08x %a\n", i, B[i].MemStart,
            B[i].Len, B[i].Crc, Crc, (Crc == B[i].Crc) ? "OK" : "MISMATCH"));
    if (Crc != B[i].Crc) {
      Ok = FALSE;
    }
  }

  for (UINTN i = 0; i < 5; i++) {
    IceWriteReg (Dma1Regs[i], Dma1[i], 4);
  }
  IceWriteReg (0x041014, 0x0, 4);
  IceWriteReg (0x072100, 0x02040000, 4);
  IceWriteReg (0x048006, 0x2, 1);
  IceWriteReg (0x072100, 0x01040000, 4);

  if (Ok) {
    IceWriteReg (0x40050, 0xA0009878, 4);
    IceWriteReg (0x40050, 0xA0019878, 4);
    gBS->Stall (10000);
  } else {
    IceWrite (IceExit, sizeof (IceExit));
  }
  return Ok;
}

STATIC
BOOLEAN
IntLow (VOID)
{
  return ((MmioRead32 (GPIO_BASE + GPIO_DIN (TP_INT_PIN)) >> (TP_INT_PIN % 32)) & 1) == 0;
}

STATIC
UINT64
NowUs (VOID)
{
  return GetTimeInNanoSecond (GetPerformanceCounter ()) / 1000;
}

STATIC
BOOLEAN
WaitIntPulse (UINT64 TimeoutUs)
{
  UINT64 End = NowUs () + TimeoutUs;
  if (IntLow ()) {
    return TRUE;
  }
  while (NowUs () < End) {
    for (UINTN i = 0; i < 256; i++) {
      if (IntLow ()) {
        return TRUE;
      }
    }
  }
  return FALSE;
}

STATIC
UINTN
CountIntPulses (UINT64 WindowUs)
{
  UINT64  End = NowUs () + WindowUs;
  UINTN   Edges = 0;
  BOOLEAN Prev = IntLow ();
  while (NowUs () < End) {
    for (UINTN i = 0; i < 256; i++) {
      BOOLEAN Low = IntLow ();
      if (Low && !Prev) {
        Edges++;
      }
      Prev = Low;
    }
  }
  return Edges;
}

STATIC
EFI_STATUS
CmdWrite (CONST UINT8 *Payload, UINTN Len)
{
  UINT8 Buf[64];
  Buf[0] = ILI_SPI_WRITE; Buf[1] = (UINT8)(Len >> 8); Buf[2] = (UINT8)Len;
  CopyMem (&Buf[3], Payload, Len);
  EFI_STATUS Status = Spi3Xfer (Buf, NULL, Len + 3);
  gBS->Stall (1000);
  return Status;
}

STATIC
EFI_STATUS
CmdRead (UINT8 *Out, UINTN Len, UINT8 *Ack)
{
  UINT8      Tx[128] = { ILI_SPI_READ };
  UINT8      Rx[128];
  EFI_STATUS Status;
  if (Len + 3 > sizeof (Rx)) {
    return EFI_INVALID_PARAMETER;
  }
  Status = Spi3Xfer (Tx, Rx, Len + 3);
  if (!EFI_ERROR (Status)) {
    *Ack = Rx[1];
    CopyMem (Out, &Rx[3], Len);
  }
  return Status;
}

STATIC
VOID
FillScreen (UINT32 Colour)
{
  UINT32 *Fb = (UINT32 *)(UINTN)0xFE0D0000;
  for (UINTN i = 0; i < 1088 * 2400; i++) {
    Fb[i] = Colour;
  }
  WriteBackDataCacheRange (Fb, 1088 * 2400 * 4);
}

STATIC
VOID
TouchTalk (VOID)
{
  UINT8 Buf[96], Ack = 0;

  DEBUG ((EFI_D_WARN, "MwTouch: INT pulses in 200 ms after start: %u\n", (UINT32)CountIntPulses (200000)));

  SCK_HALF_TICKS = 10;
  Spi3Init ();
  STATIC CONST UINT8 Plug[] = { 0x01, 0x11, 0x00 };
  CmdWrite (Plug, sizeof (Plug));
  DEBUG ((EFI_D_WARN, "MwTouch: sent plug cmd, INT pulses in 200 ms: %u\n", (UINT32)CountIntPulses (200000)));

  FillScreen (0xFF00A000);
  DEBUG ((EFI_D_WARN, "MwTouch: touch window 20 s (screen is green) - touch the screen\n"));
  UINTN  Reports = 0;
  UINT64 WinEnd  = NowUs () + 20000000;
  for (;;) {
    UINT64 Now = NowUs ();
    if (Now >= WinEnd || !WaitIntPulse (WinEnd - Now)) {
      break;
    }
    ZeroMem (Buf, sizeof (Buf));
    CmdRead (Buf, 72, &Ack);
    Reports++;
    if (Reports <= 40) {
      DEBUG ((EFI_D_WARN, "MwTouch: rpt %u ack %02x: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
              (UINT32)Reports, Ack, Buf[0], Buf[1], Buf[2], Buf[3], Buf[4], Buf[5], Buf[6], Buf[7],
              Buf[8], Buf[9], Buf[10], Buf[11], Buf[12], Buf[13], Buf[14], Buf[15]));
    }
    for (UINTN i = 0; i < 100000 && IntLow (); i++) {
    }
  }
  FillScreen (0xFF000000);
  DEBUG ((EFI_D_WARN, "MwTouch: touch window done, %u reports\n", (UINT32)Reports));
}

STATIC
VOID
TouchMilestone2 (CONST UINT8 *Blob)
{
  if (!UploadFirmware (Blob)) {
    DEBUG ((EFI_D_ERROR, "MwTouch: firmware upload FAILED\n"));
    return;
  }
  DEBUG ((EFI_D_WARN, "MwTouch: firmware uploaded, INT=%u\n", IntLow () ? 0 : 1));
  TouchTalk ();
}

EFI_STATUS
EFIAPI
MwTouchEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable)
{
  UINT8  *Mark = (UINT8 *)(UINTN)0x200000000ULL;
  UINTN   Mode;
  UINT64  FwAddr = 0;
  if (CompareMem (Mark, "MWTOUCH1", 8) == 0) {
    Mode = 1;
  } else if (CompareMem (Mark, "MWTOUCH3", 8) == 0) {
    Mode = 3;
  } else if (CompareMem (Mark, "MWTOUCH2", 8) == 0) {
    Mode = 2;
    CopyMem (&FwAddr, Mark + 8, 8);
  } else if (CompareMem ((VOID *)(UINTN)0x23C000000ULL, "MWTPFW01", 8) == 0) {
    Mode = 4;
    FwAddr = 0x23C000000ULL;
  } else {
    return EFI_SUCCESS;
  }
  if (Mode != 4) {
    ZeroMem (Mark, 16);
  }
  WriteBackDataCacheRange (Mark, 16);

  EFI_PHYSICAL_ADDRESS A = 0xFFFFFFFF;
  if (EFI_ERROR (gBS->AllocatePages (AllocateMaxAddress, EfiBootServicesData, 2, &A))) {
    return EFI_SUCCESS;
  }
  mTx = (UINT8 *)(UINTN)A;
  mRx = mTx + SIZE_4KB;

  Spi3PowerUp ();

  if (Mode == 3) {
    mPad = 0; mUsePio = FALSE;
    Spi3Init ();
    DEBUG ((EFI_D_WARN, "MwTouch: mode 3 (talk to the firmware Android left running), INT=%u\n", IntLow () ? 0 : 1));
    TouchTalk ();
    return EFI_SUCCESS;
  }

  if (Mode == 4) {
    mPad = 0; mUsePio = FALSE;
    BOOLEAN Ok = FALSE;
    for (UINTN Try = 0; Try < 3 && !Ok; Try++) {
      Ok = UploadFirmware ((CONST UINT8 *)(UINTN)FwAddr);
      if (!Ok) {
        DEBUG ((EFI_D_ERROR, "MwTouch: firmware upload try %u failed\n", (UINT32)(Try + 1)));
      }
    }
    if (!Ok) {
      DEBUG ((EFI_D_ERROR, "MwTouch: firmware upload FAILED\n"));
      return EFI_SUCCESS;
    }
    SCK_HALF_TICKS = 10;
    Spi3Init ();
    STATIC CONST UINT8 Plug4[] = { 0x01, 0x11, 0x00 };
    CmdWrite (Plug4, sizeof (Plug4));
    DEBUG ((EFI_D_WARN, "MwTouch: firmware running for Windows, INT pulses in 200 ms: %u\n", (UINT32)CountIntPulses (200000)));
    return EFI_SUCCESS;
  }

  if (Mode == 2) {
    mPad = 0; mUsePio = FALSE;
    DEBUG ((EFI_D_WARN, "MwTouch: milestone 2, firmware blob at %lx\n", FwAddr));
    if (FwAddr >= 0x200000000ULL && FwAddr < 0x23D000000ULL) {
      TouchMilestone2 ((CONST UINT8 *)(UINTN)FwAddr);
    }
    return EFI_SUCCESS;
  }

  STATIC CONST UINT32 Pads[] = { 1, 0 };
  for (UINTN r = 0; r < 2; r++) {
    if (r == 1) {
      DEBUG ((EFI_D_WARN, "MwTouch: --- after TP reset pulse ---\n"));
      TpReset ();
    }
    for (UINTN p = 0; p < ARRAY_SIZE (Pads); p++) {
      mPad = Pads[p];
      mUsePio = FALSE; TryChipId (r ? "reset" : "as-is");
      mUsePio = TRUE;  TryChipId (r ? "reset" : "as-is");
    }
  }
  mPad = 0; mUsePio = FALSE;

  DEBUG ((EFI_D_WARN, "MwTouch: INT pin (GPIO22) = %u\n", (MmioRead32 (GPIO_BASE + GPIO_DIN (TP_INT_PIN)) >> (TP_INT_PIN % 32)) & 1));
  return EFI_SUCCESS;
}
