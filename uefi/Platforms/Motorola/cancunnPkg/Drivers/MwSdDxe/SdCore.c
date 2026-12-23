/** @file
  SdCore.c - SD card slot (MSDC1) of the MT6855, shared by MwSdDxe (UEFI) and MwSd.sys (Windows).

  The includer provides:
    UINT8 / UINT16 / UINT32 / UINT64 / INT32 / BOOLEAN / TRUE / FALSE / STATIC
    SD_R32(pa)  SD_W32(pa, v)   32-bit register access at a physical address
    SD_STALL(us)                busy wait
    SD_LOG((fmt, ...))          log line, only %u %d %x %02x %08x formats (same in EDK2 and Windows)
  and may define SD_NO_PMIC: no MT6369 access at all (Windows: MwWifiCx uses the same PMIF channel; the card is
  powered by MwSdDxe in UEFI on every boot instead).

  Hardware (Android's device tree, "mediatek,common-mmc-v2", MediaTek's mtk-mmc.c as the reference):
    MSDC1 0x11240000, top registers 0x11C00000, IRQ SPI 0x184, 4-bit, card detect GPIO 14.
    Clocks: topckgen msdc30_1_sel (CLK_CFG_5 bits 8-10, gate bit 15, update bit 21), pericfg_ao gates
    MSDC1 (bit 5) and MSDC1_HCLK (bit 6) of PERAO1. msdc30_1 runs from mainpll_d6_d2 here (182 MHz, always on;
    gives 400 kHz / 22.75 MHz / 45.5 MHz; univpll_d6_d2 is 208 MHz, which only divides to 26 or 52 MHz. Android
    uses msdcpll_d2, a PLL it switches off when the card is idle).
    Power: MT6369 (SPMI SID 5) VMCH = card power (EN 0x1C95 bit 0, VOSEL 0x1DA9), VMC = I/O (EN 0x1CA4 bit 0,
    VOSEL 0x1DAD). VOSEL index: 1.2 1.3 1.5 1.7 1.8 2.0 2.5 2.6 2.7 2.8 2.9 3.0 3.1 3.3 3.4 3.5 V.
    Android runs VMCH 2.9 V and VMC 1.8 V (UHS); this code keeps the I/O at 2.9 V (no UHS, default speed /
    high speed).

  PIO transfers: reads CMD17 / CMD18, writes CMD24 / CMD25, CMD12 after multi-block. High speed via CMD6.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#define SD_MSDC        0x11240000ULL
#define SD_TOP         0x11C00000ULL
#define SD_TOPCKGEN    0x10000000ULL
#define SD_PERI_AO     0x11036000ULL
#define SD_GPIO        0x10005000ULL

#define SD_SRC_HZ      182000000u

#define MSDC_CFG       0x00
#define MSDC_IOCON     0x04
#define MSDC_PS        0x08
#define MSDC_INT       0x0C
#define MSDC_INTEN     0x10
#define MSDC_FIFOCS    0x14
#define MSDC_TXDATA    0x18
#define MSDC_RXDATA    0x1C
#define SDC_CFG        0x30
#define SDC_CMD        0x34
#define SDC_ARG        0x38
#define SDC_STS        0x3C
#define SDC_RESP0      0x40
#define SDC_BLK_NUM    0x50
#define SDC_ADV_CFG0   0x64
#define MSDC_PATCH0    0xB0
#define MSDC_PATCH1    0xB4
#define MSDC_PATCH2    0xB8
#define EMMC50_CFG0    0x208
#define SDC_FIFO_CFG   0x228
#define TOP_CONTROL    0x00
#define TOP_CMD        0x04

#define CFG_MODE       (1u << 0)
#define CFG_CKPDN      (1u << 1)
#define CFG_RST        (1u << 2)
#define CFG_PIO        (1u << 3)
#define CFG_CKSTB      (1u << 7)
#define FIFOCS_CLR     (1u << 31)

#define INT_CMDRDY     (1u << 8)
#define INT_CMDTMO     (1u << 9)
#define INT_RSPCRCERR  (1u << 10)
#define INT_XFER_COMPL (1u << 12)
#define INT_DATTMO     (1u << 14)
#define INT_DATCRCERR  (1u << 15)

#define STS_SDCBUSY    (1u << 0)
#define STS_CMDBUSY    (1u << 1)

#define RSP_NONE 0u
#define RSP_R1   1u
#define RSP_R2   2u
#define RSP_R3   3u
#define RSP_R1B  7u

#define RAW_READ1      ((512u << 16) | (1u << 11))
#define RAW_READN      ((512u << 16) | (2u << 11))

#define SD_OK          0
#define SD_ETIMEOUT    (-1)
#define SD_ECRC        (-2)
#define SD_EDATA       (-3)
#define SD_ENOCARD     (-4)

typedef struct {
  BOOLEAN Present;
  BOOLEAN Ready;
  BOOLEAN HighCapacity;
  UINT32  Rca;
  UINT32  Ocr;
  UINT32  Cid[4];
  UINT32  Csd[4];
  UINT64  Blocks;
  UINT32  ClockHz;
} SD_CARD;

STATIC SD_CARD mSd;

STATIC UINT32 SdR (UINT32 Off)                  { return SD_R32 (SD_MSDC + Off); }
STATIC VOID   SdW (UINT32 Off, UINT32 V)        { SD_W32 (SD_MSDC + Off, V); }
STATIC VOID   SdSet (UINT32 Off, UINT32 Bits)   { SdW (Off, SdR (Off) | Bits); }
STATIC VOID   SdClr (UINT32 Off, UINT32 Bits)   { SdW (Off, SdR (Off) & ~Bits); }
STATIC VOID   SdField (UINT32 Off, UINT32 Mask, UINT32 V)
{
  UINT32 Shift = 0;
  while (((Mask >> Shift) & 1) == 0) {
    Shift++;
  }
  SdW (Off, (SdR (Off) & ~Mask) | ((V << Shift) & Mask));
}

#ifndef SD_NO_PMIC
#define SD_PMIF_ACC    0x1C8048C0ULL
#define SD_PMIF_WDATA  0x1C8048C4ULL
#define SD_PMIF_RDATA  0x1C8048D4ULL
#define SD_PMIF_VLD    0x1C8048E4ULL
#define SD_PMIF_STA    0x1C8048E8ULL
#define SD_PMIC_SID    5u

#define MT6369_VMCH_CON0   0x1C95
#define MT6369_VMCH_EINT   0x1CA3
#define MT6369_VMC_CON0    0x1CA4
#define MT6369_VMCH_STS    0x1C99
#define MT6369_VMC_STS     0x1CA8
#define MT6369_VMCH_VOSEL  0x1DA9
#define MT6369_VMC_VOSEL   0x1DAD
#define VOSEL_2V9          10u

STATIC
BOOLEAN
SdPmifWait (UINT32 State)
{
  for (UINT32 i = 0; i < 10000; i++) {
    if (((SD_R32 (SD_PMIF_STA) >> 1) & 7) == State) {
      return TRUE;
    }
    SD_STALL (1);
  }
  SD_LOG (("MwSd: PMIF timeout (sta %08x, want %u)\n", SD_R32 (SD_PMIF_STA), State));
  return FALSE;
}

STATIC
INT32
SdPmicRead (UINT32 Addr)
{
  if (!SdPmifWait (0)) {
    return -1;
  }
  SD_W32 (SD_PMIF_ACC, (3u << 30) | (SD_PMIC_SID << 24) | Addr);
  if (!SdPmifWait (6)) {
    return -1;
  }
  UINT32 V = SD_R32 (SD_PMIF_RDATA) & 0xFF;
  SD_W32 (SD_PMIF_VLD, 1);
  return (INT32)V;
}

STATIC
VOID
SdPmicWrite (UINT32 Addr, UINT32 Val)
{
  if (!SdPmifWait (0)) {
    return;
  }
  SD_W32 (SD_PMIF_WDATA, Val & 0xFF);
  SD_W32 (SD_PMIF_ACC, (3u << 30) | (1u << 29) | (SD_PMIC_SID << 24) | Addr);
  SdPmifWait (0);
}

STATIC
VOID
SdPmicUpdate (UINT32 Addr, UINT32 Clear, UINT32 Set)
{
  INT32 Old = SdPmicRead (Addr);
  if (Old >= 0) {
    SdPmicWrite (Addr, ((UINT32)Old & ~Clear) | Set);
  }
}

#endif

STATIC
VOID
SdLogState (UINT32 Step)
{
#ifndef SD_NO_PMIC
  SD_LOG (("MwSd: [%u] VMCH en %02x eint %02x sts %02x vosel %02x | VMC en %02x sts %02x vosel %02x\n", Step,
    (UINT32)SdPmicRead (MT6369_VMCH_CON0), (UINT32)SdPmicRead (MT6369_VMCH_EINT), (UINT32)SdPmicRead (MT6369_VMCH_STS),
    (UINT32)SdPmicRead (MT6369_VMCH_VOSEL), (UINT32)SdPmicRead (MT6369_VMC_CON0), (UINT32)SdPmicRead (MT6369_VMC_STS),
    (UINT32)SdPmicRead (MT6369_VMC_VOSEL)));
#endif
  SD_LOG (("MwSd: [%u] CLK_CFG_5 %08x PERAO1 %08x GPIO_MODE10 %08x GPIO_DIN0 %08x\n", Step,
    SD_R32 (SD_TOPCKGEN + 0x60), SD_R32 (SD_PERI_AO + 0x14), SD_R32 (SD_GPIO + 0x3A0), SD_R32 (SD_GPIO + 0x200)));
  SD_LOG (("MwSd: [%u] MSDC CFG %08x PS %08x INT %08x SDC_CFG %08x STS %08x PATCH %08x %08x %08x TOP %08x %08x\n",
    Step, SdR (MSDC_CFG), SdR (MSDC_PS), SdR (MSDC_INT), SdR (SDC_CFG), SdR (SDC_STS), SdR (MSDC_PATCH0),
    SdR (MSDC_PATCH1), SdR (MSDC_PATCH2), SD_R32 (SD_TOP + TOP_CONTROL), SD_R32 (SD_TOP + TOP_CMD)));
}

#ifndef SD_NO_PMIC
STATIC
VOID
SdPowerCycle (VOID)
{
  SdPmicUpdate (MT6369_VMC_CON0, 1, 0);
  SdPmicUpdate (MT6369_VMCH_CON0, 1, 0);
  SdPmicUpdate (MT6369_VMCH_EINT, 1, 0);
  SD_STALL (20000);
  SdPmicUpdate (MT6369_VMCH_VOSEL, 0xF, VOSEL_2V9);
  SdPmicUpdate (MT6369_VMC_VOSEL, 0xF, VOSEL_2V9);
  SdPmicUpdate (MT6369_VMCH_CON0, 1, 1);
  SD_STALL (2000);
  SdPmicUpdate (MT6369_VMC_CON0, 1, 1);
  SD_STALL (10000);
}

STATIC
VOID
SdPowerOff (VOID)
{
  SdPmicUpdate (MT6369_VMC_CON0, 1, 0);
  SdPmicUpdate (MT6369_VMCH_CON0, 1, 0);
}
#endif

STATIC
VOID
SdClocksAndPins (VOID)
{
  SD_W32 (SD_TOPCKGEN + 0x68, (7u << 8) | (1u << 15));
  SD_W32 (SD_TOPCKGEN + 0x64, 2u << 8);
  SD_W32 (SD_TOPCKGEN + 0x04, 1u << 21);
  SD_W32 (SD_PERI_AO + 0x34, (1u << 5) | (1u << 6));
  SD_STALL (10);
  UINT32 Mode = SD_R32 (SD_GPIO + 0x3A0);
  UINT32 Want = (Mode & 0x000000FFu) | 0x11111100u;
  if (Mode != Want) {
    SD_W32 (SD_GPIO + 0x3A0, Want);
  }
}

STATIC
BOOLEAN
SdWaitClear (UINT32 Off, UINT32 Bits, UINT32 Us)
{
  for (UINT32 i = 0; i < Us; i++) {
    if ((SdR (Off) & Bits) == 0) {
      return TRUE;
    }
    SD_STALL (1);
  }
  return FALSE;
}

STATIC
VOID
SdResetHw (VOID)
{
  SdSet (MSDC_CFG, CFG_RST);
  SdWaitClear (MSDC_CFG, CFG_RST, 10000);
  SdSet (MSDC_FIFOCS, FIFOCS_CLR);
  SdWaitClear (MSDC_FIFOCS, FIFOCS_CLR, 10000);
  SdW (MSDC_INT, SdR (MSDC_INT));
}

STATIC
VOID
SdSetClock (UINT32 Hz)
{
  UINT32 Div, Sclk;
  if (Hz >= SD_SRC_HZ / 2) {
    Div  = 0;
    Sclk = SD_SRC_HZ / 2;
  } else {
    Div  = (SD_SRC_HZ + 4 * Hz - 1) / (4 * Hz);
    Sclk = SD_SRC_HZ / 4 / Div;
  }
  SdClr (MSDC_CFG, 1u << 22);
  SdField (MSDC_CFG, 0x3FFF00u, (0u << 12) | Div);
  for (UINT32 i = 0; i < 10000 && (SdR (MSDC_CFG) & CFG_CKSTB) == 0; i++) {
    SD_STALL (1);
  }
  mSd.ClockHz = Sclk;
}

STATIC
VOID
SdInitHost (VOID)
{
  SdSet (MSDC_CFG, CFG_MODE);
  SdResetHw ();
  SdW (MSDC_INTEN, 0);
  SdW (MSDC_INT, SdR (MSDC_INT));
  SdClr (SDC_CFG, 1u << 1);
  SdClr (MSDC_PS, 1u << 0);
  SD_W32 (SD_TOP + TOP_CONTROL, 0);
  SD_W32 (SD_TOP + TOP_CMD, 0);
  SdW (MSDC_IOCON, 0);
  SdW (MSDC_PATCH0, 0x403C0046);
  SdField (MSDC_PATCH0, 0x1Fu << 10, 1);
  SdW (MSDC_PATCH1, 0xFFFF4089);
  SdSet (EMMC50_CFG0, 1u << 4);
  SdField (MSDC_PATCH1, 0xFu << 8, 3);
  SdClr (SDC_FIFO_CFG, (1u << 24) | (1u << 25));
  SdClr (MSDC_PATCH1, 1u << 7);
  SdField (MSDC_PATCH2, 3u << 2, 3);
  SD_W32 (SD_TOP + TOP_CONTROL, SD_R32 (SD_TOP + TOP_CONTROL) | (1u << 15));
  SdClr (MSDC_PATCH2, 1u << 15);
  SdSet (MSDC_PATCH2, 1u << 28);
  SdSet (MSDC_PATCH2, 1u << 1);
  SD_W32 (SD_TOP + TOP_CONTROL, (SD_R32 (SD_TOP + TOP_CONTROL) | (1u << 13)) & ~(1u << 14));
  SD_W32 (SD_TOP + TOP_CMD, SD_R32 (SD_TOP + TOP_CMD) | (1u << 11));
  SdClr (SDC_CFG, 1u << 19);
  SdField (SDC_CFG, 0xFFu << 24, 3);
  SdField (SDC_CFG, 3u << 16, 0);
  SdSet (MSDC_CFG, CFG_PIO);
}

STATIC
INT32
SdCmd (UINT32 Op, UINT32 Arg, UINT32 Rsp, UINT32 Extra, UINT32 *Resp)
{
  UINT32 Busy = (Extra != 0) ? (STS_SDCBUSY | STS_CMDBUSY) : STS_CMDBUSY;
  if (!SdWaitClear (SDC_STS, Busy, 100000)) {
    SD_LOG (("MwSd: CMD%u: controller busy (STS %08x)\n", Op, SdR (SDC_STS)));
    return SD_ETIMEOUT;
  }
  SdW (MSDC_INT, SdR (MSDC_INT));
  SdW (SDC_ARG, Arg);
  SdW (SDC_CMD, (Op & 0x3F) | (Rsp << 7) | Extra);

  UINT32 Int = 0;
  for (UINT32 i = 0; i < 100000; i++) {
    Int = SdR (MSDC_INT);
    if (Int & (INT_CMDRDY | INT_CMDTMO | INT_RSPCRCERR)) {
      break;
    }
    SD_STALL (1);
  }
  SdW (MSDC_INT, Int & (INT_CMDRDY | INT_CMDTMO | INT_RSPCRCERR));
  if (Int & INT_CMDTMO) {
    return SD_ETIMEOUT;
  }
  if ((Int & INT_RSPCRCERR) && Rsp != RSP_R3) {
    return SD_ECRC;
  }
  if ((Int & (INT_CMDRDY | INT_RSPCRCERR)) == 0) {
    SD_LOG (("MwSd: CMD%u: no completion (INT %08x)\n", Op, Int));
    return SD_ETIMEOUT;
  }
  if (Resp != 0) {
    if (Rsp == RSP_R2) {
      Resp[0] = SdR (SDC_RESP0 + 12);
      Resp[1] = SdR (SDC_RESP0 + 8);
      Resp[2] = SdR (SDC_RESP0 + 4);
      Resp[3] = SdR (SDC_RESP0);
    } else {
      Resp[0] = SdR (SDC_RESP0);
    }
  }
  if (Rsp == RSP_R1B && !SdWaitClear (SDC_STS, STS_SDCBUSY, 1000000)) {
    return SD_ETIMEOUT;
  }
  return SD_OK;
}

STATIC
INT32
SdAppCmd (UINT32 Op, UINT32 Arg, UINT32 Rsp, UINT32 *Resp)
{
  UINT32 R1;
  INT32  St = SdCmd (55, mSd.Rca << 16, RSP_R1, 0, &R1);
  if (St != SD_OK) {
    return St;
  }
  return SdCmd (Op, Arg, Rsp, 0, Resp);
}

STATIC
UINT32
SdCsdBits (UINT32 Hi, UINT32 Lo)
{
  UINT32 V = 0;
  for (UINT32 b = Hi + 1; b-- > Lo;) {
    V = (V << 1) | ((mSd.Csd[3 - b / 32] >> (b % 32)) & 1);
  }
  return V;
}

STATIC INT32 SdHighSpeed (VOID);

STATIC
INT32
SdInit (BOOLEAN PowerCycle)
{
  UINT32 R[4];
  INT32  St;

  (VOID)PowerCycle;
  mSd.Ready = FALSE;
  mSd.Rca   = 0;
  SdClocksAndPins ();
  mSd.Present = (SD_R32 (SD_GPIO + 0x200) & (1u << 14)) != 0;
  SdLogState (0);
#ifndef SD_NO_PMIC
  if (PowerCycle) {
    SdPowerCycle ();
  }
#endif
  SdInitHost ();
  SdSetClock (400000);
  SdSet (MSDC_CFG, CFG_CKPDN);
  SD_STALL (1000);
  SdClr (MSDC_CFG, CFG_CKPDN);
  SdLogState (1);
  SD_LOG (("MwSd: card detect pin says %u, bus clock %u Hz\n", (UINT32)mSd.Present, mSd.ClockHz));

  SdCmd (0, 0, RSP_NONE, 0, 0);
  SD_STALL (1000);
  St = SdCmd (8, 0x1AA, RSP_R1, 0, R);
  SD_LOG (("MwSd: CMD8 st %d resp %08x\n", St, St == SD_OK ? R[0] : 0));
  BOOLEAN V2 = (St == SD_OK) && ((R[0] & 0xFFF) == 0x1AA);
  if (St != SD_OK && St != SD_ETIMEOUT) {
    return St;
  }
  if (St == SD_ETIMEOUT) {
    SdResetHw ();
  }

  UINT32 i;
  for (i = 0; i < 100; i++) {
    St = SdAppCmd (41, (V2 ? 0x40000000u : 0) | 0x00FF8000u, RSP_R3, R);
    if (St != SD_OK) {
      SD_LOG (("MwSd: ACMD41 st %d (try %u)\n", St, i));
      return St == SD_ETIMEOUT ? SD_ENOCARD : St;
    }
    if (R[0] & 0x80000000u) {
      break;
    }
    SD_STALL (10000);
  }
  mSd.Ocr = R[0];
  mSd.HighCapacity = (R[0] & 0x40000000u) != 0;
  SD_LOG (("MwSd: ACMD41 OCR %08x after %u tries\n", R[0], i));
  if ((R[0] & 0x80000000u) == 0) {
    return SD_ETIMEOUT;
  }

  if ((St = SdCmd (2, 0, RSP_R2, 0, mSd.Cid)) != SD_OK) {
    return St;
  }
  if ((St = SdCmd (3, 0, RSP_R1, 0, R)) != SD_OK) {
    return St;
  }
  mSd.Rca = R[0] >> 16;
  if ((St = SdCmd (9, mSd.Rca << 16, RSP_R2, 0, mSd.Csd)) != SD_OK) {
    return St;
  }
  SD_LOG (("MwSd: CID %08x %08x %08x %08x RCA %04x\n", mSd.Cid[0], mSd.Cid[1], mSd.Cid[2], mSd.Cid[3], mSd.Rca));
  SD_LOG (("MwSd: CSD %08x %08x %08x %08x\n", mSd.Csd[0], mSd.Csd[1], mSd.Csd[2], mSd.Csd[3]));
  if (SdCsdBits (127, 126) == 1) {
    mSd.Blocks = ((UINT64)SdCsdBits (69, 48) + 1) * 1024;
  } else {
    UINT32 CSize = SdCsdBits (73, 62), Mult = SdCsdBits (49, 47), ReadBl = SdCsdBits (83, 80);
    mSd.Blocks = ((UINT64)(CSize + 1) << (Mult + 2)) << ReadBl >> 9;
  }
  SD_LOG (("MwSd: %u blocks (%u MiB)\n", (UINT32)mSd.Blocks, (UINT32)(mSd.Blocks >> 11)));

  if ((St = SdCmd (7, mSd.Rca << 16, RSP_R1B, 0, R)) != SD_OK) {
    return St;
  }
  if ((St = SdAppCmd (6, 2, RSP_R1, R)) != SD_OK) {
    return St;
  }
  SdField (SDC_CFG, 3u << 16, 1);
  if (!mSd.HighCapacity) {
    SdCmd (16, 512, RSP_R1, 0, R);
  }
  SdSetClock (25000000);
  if (SdCsdBits (94, 94)) {
    if (SdHighSpeed () != SD_OK) {
      SD_LOG (("MwSd: high speed failed, staying at default speed\n"));
      SdSetClock (25000000);
    }
  }
  SD_LOG (("MwSd: card ready, 4-bit, %u Hz\n", mSd.ClockHz));
  mSd.Ready = TRUE;
  return SD_OK;
}

STATIC
UINT32
SdDataDone (VOID)
{
  UINT32 Int = 0;
  for (UINT32 i = 0; i < 1000000; i++) {
    Int = SdR (MSDC_INT);
    if (Int & (INT_XFER_COMPL | INT_DATTMO | INT_DATCRCERR)) {
      break;
    }
    SD_STALL (1);
  }
  SdW (MSDC_INT, Int & (INT_XFER_COMPL | INT_DATTMO | INT_DATCRCERR));
  return Int;
}

STATIC
UINT32
SdPioIn (UINT32 *Buf, UINT32 Words)
{
  UINT32 Idle = 0;
  while (Words != 0) {
    UINT32 Avail = (SdR (MSDC_FIFOCS) & 0xFF) / 4;
    if (Avail == 0) {
      if ((SdR (MSDC_INT) & (INT_DATTMO | INT_DATCRCERR)) || ++Idle > 500000) {
        break;
      }
      SD_STALL (1);
      continue;
    }
    Idle = 0;
    while (Avail-- != 0 && Words != 0) {
      *Buf++ = SdR (MSDC_RXDATA);
      Words--;
    }
  }
  return Words;
}

STATIC
UINT32
SdPioOut (CONST UINT32 *Buf, UINT32 Words)
{
  UINT32 Idle = 0;
  while (Words != 0) {
    if (((SdR (MSDC_FIFOCS) >> 16) & 0xFF) > 64) {
      if ((SdR (MSDC_INT) & (INT_DATTMO | INT_DATCRCERR)) || ++Idle > 500000) {
        break;
      }
      SD_STALL (1);
      continue;
    }
    Idle = 0;
    for (UINT32 n = 0; n < 16 && Words != 0; n++) {
      SdW (MSDC_TXDATA, *Buf++);
      Words--;
    }
  }
  return Words;
}

STATIC
BOOLEAN
SdWaitDat0 (UINT32 Us)
{
  for (UINT32 i = 0; i < Us; i++) {
    if (SdR (MSDC_PS) & (1u << 16)) {
      return TRUE;
    }
    SD_STALL (1);
  }
  return FALSE;
}

STATIC
INT32
SdXfer (UINT64 Lba, UINT32 Count, UINT32 *Buf, BOOLEAN Write)
{
  UINT32 R;
  if (!mSd.Ready || Count == 0 || Lba + Count > mSd.Blocks) {
    return SD_EDATA;
  }
  SdSet (MSDC_CFG, CFG_PIO);
  SdW (SDC_BLK_NUM, Count);
  UINT32 Arg = mSd.HighCapacity ? (UINT32)Lba : (UINT32)(Lba * 512);
  UINT32 Op  = Write ? (Count > 1 ? 25 : 24) : (Count > 1 ? 18 : 17);
  UINT32 Raw = (Count > 1 ? RAW_READN : RAW_READ1) | (Write ? (1u << 13) : 0);
  INT32  St  = SdCmd (Op, Arg, RSP_R1, Raw, &R);
  if (St != SD_OK) {
    SD_LOG (("MwSd: CMD%u %u+%u: %d\n", Op, (UINT32)Lba, Count, St));
    return St;
  }
  UINT32 Left = Write ? SdPioOut (Buf, Count * 128) : SdPioIn (Buf, Count * 128);
  UINT32 Int  = SdDataDone ();
  if (Count > 1) {
    SdCmd (12, 0, RSP_R1B, 1u << 14, &R);
  }
  BOOLEAN Idle = !Write || SdWaitDat0 (1000000);
  if (Left != 0 || (Int & (INT_DATTMO | INT_DATCRCERR)) || (Int & INT_XFER_COMPL) == 0 || !Idle) {
    SD_LOG (("MwSd: %u %u+%u failed: %u words left, INT %08x, card idle %u\n", Op, (UINT32)Lba, Count, Left, Int,
      (UINT32)Idle));
    SdResetHw ();
    return SD_EDATA;
  }
  return SD_OK;
}

STATIC INT32 SdRead (UINT64 Lba, UINT32 Count, UINT32 *Buf)        { return SdXfer (Lba, Count, Buf, FALSE); }
STATIC INT32 SdWrite (UINT64 Lba, UINT32 Count, CONST UINT32 *Buf) { return SdXfer (Lba, Count, (UINT32 *)Buf, TRUE); }

STATIC
INT32
SdHighSpeed (VOID)
{
  UINT32 Sts[16], R;
  SdSet (MSDC_CFG, CFG_PIO);
  SdW (SDC_BLK_NUM, 1);
  INT32 St = SdCmd (6, 0x80FFFFF1u, RSP_R1, (64u << 16) | (1u << 11), &R);
  if (St != SD_OK) {
    return St;
  }
  UINT32 Left = SdPioIn (Sts, 16);
  UINT32 Int  = SdDataDone ();
  if (Left != 0 || (Int & INT_XFER_COMPL) == 0) {
    SD_LOG (("MwSd: CMD6 status read failed (%u words left, INT %08x)\n", Left, Int));
    SdResetHw ();
    return SD_EDATA;
  }
  UINT8 Fn = ((UINT8 *)Sts)[16] & 0xF;
  SD_LOG (("MwSd: CMD6 high speed: group 1 -> %u (status %08x %08x %08x %08x %08x)\n", Fn, Sts[0], Sts[1], Sts[2],
    Sts[3], Sts[4]));
  if (Fn != 1) {
    return SD_EDATA;
  }
  SD_STALL (10);
  SdSetClock (50000000);
  return SD_OK;
}
