/* SPDX-License-Identifier: BSD-2-Clause-Patent */

#define GPIO_BASE        0x10005000
#define GPIO_MODE23      (GPIO_BASE + 0x470)
#define GPIO_MODE24      (GPIO_BASE + 0x480)
#define IOCFG_RT_DRV0    0x11EC0000
#define INFRA            0x10001000
#define PROT_EN0         (INFRA + 0xC40)
#define PROT_RDY0        (INFRA + 0xC4C)
#define PROT_EN1         (INFRA + 0xC50)
#define PROT_RDY1        (INFRA + 0xC5C)
#define MCU_PROT_EN      (INFRA + 0xC90)
#define MCU_PROT_RDY     (INFRA + 0xC9C)
#define EMI_MAPPING      (INFRA + 0x380)
#define SPM_POWERON_CFG  0x1C001000
#define SPM_CONN_PWR_CON 0x1C001E04
#define RGU_VLP_SWRST    0x1C007200
#define RGU_VCORE_SWRST  0x1C007208
#define SRCLKEN_RC_CFG1  0x1C00D004

#define CONN_CHIPID      0x180B1010
#define CONN_CONFIG      0x180B101C
#define CONN_HW_VER      0x18002000
#define CONN_FW_VER      0x18002004
#define CONN_COM_REG0    0x18002600
#define CONN_HIF_CFG_RSV 0x1800701C
#define CONN_CPUPCR      0x18007104
#define CONN_ON_RSV      0x180C1130
#define CONN_ON_OSC_CTL  0x180C1200
#define CONN_ON_RC_OSC0  0x180C1240

#define PWR_RST_B   BIT0
#define PWR_ISO     BIT1
#define PWR_ON      BIT2
#define PWR_ON_S    BIT3
#define PWR_CLK_DIS BIT4
#define PWR_ACK     BIT30
#define PWR_ACK_S   BIT31

#if defined (__clang__) || defined (__GNUC__)
#define MW_MAYBE_UNUSED __attribute__ ((unused))
#else
#define MW_MAYBE_UNUSED
#endif
STATIC UINT32 R (UINTN A) { return MmioRead32 (A); }
STATIC VOID   Wm (UINTN A, UINT32 Val, UINT32 Mask) { MmioWrite32 (A, (MmioRead32 (A) & ~Mask) | Val); }

STATIC
VOID
Show (CONST CHAR8 *Name, UINTN A)
{
  DEBUG ((EFI_D_WARN, "wifi-probe:   %a %08x = %08x\n", Name, (UINT32)A, R (A)));
}

STATIC
BOOLEAN
Poll (CONST CHAR8 *Name, UINTN A, UINTN Bit, UINT32 Want, UINTN Tries, UINTN Us)
{
  UINT32 V = 0;
  for (UINTN i = 0; i <= Tries; i++) {
    V = R (A);
    if (((V >> Bit) & 1) == Want) {
      DEBUG ((EFI_D_WARN, "wifi-probe:   %a ok after %u (%08x)\n", Name, (UINT32)i, V));
      return TRUE;
    }
    MicroSecondDelay (Us);
  }
  DEBUG ((EFI_D_ERROR, "wifi-probe:   %a TIMEOUT (%08x)\n", Name, V));
  return FALSE;
}

STATIC
BOOLEAN
ProtOff (CONST CHAR8 *Name, UINTN En, UINTN Rdy, UINTN Bit)
{
  MmioWrite32 (En + 8, 1u << Bit);
  DEBUG ((EFI_D_WARN, "wifi-probe:   %a: EN %08x\n", Name, R (En)));
  return Poll (Name, Rdy, Bit, 0, 10, 500);
}

STATIC
VOID
ProtOn (CONST CHAR8 *Name, UINTN En, UINTN Rdy, UINTN Bit)
{
  MmioWrite32 (En + 4, 1u << Bit);
  Poll (Name, Rdy, Bit, 1, 100, 1000);
}

STATIC
VOID
DumpAp (CONST CHAR8 *When)
{
  DEBUG ((EFI_D_WARN, "wifi-probe: --- %a ---\n", When));
  Show ("GPIO_MODE23     ", GPIO_MODE23);
  Show ("GPIO_MODE24     ", GPIO_MODE24);
  Show ("IOCFG_RT DRV0   ", IOCFG_RT_DRV0);
  Show ("SPM POWERON_CFG ", SPM_POWERON_CFG);
  Show ("SPM CONN_PWR_CON", SPM_CONN_PWR_CON);
  Show ("RGU VLP_SWSYSRST", RGU_VLP_SWRST);
  Show ("RGU VCORE_SWRST ", RGU_VCORE_SWRST);
  Show ("PROT_EN0        ", PROT_EN0);
  Show ("PROT_RDY0       ", PROT_RDY0);
  Show ("PROT_EN1        ", PROT_EN1);
  Show ("PROT_RDY1       ", PROT_RDY1);
  Show ("MCU_PROT_EN     ", MCU_PROT_EN);
  Show ("MCU_PROT_RDY    ", MCU_PROT_RDY);
  Show ("EMI_MAPPING     ", EMI_MAPPING);
  Show ("SRCLKEN_RC CFG1 ", SRCLKEN_RC_CFG1);
}

STATIC
BOOLEAN
ConnReadable (VOID)
{
  UINT32 P = R (SPM_CONN_PWR_CON);
  return (P & (PWR_ACK | PWR_ACK_S)) == (PWR_ACK | PWR_ACK_S) && (P & (PWR_CLK_DIS | PWR_ISO)) == 0 &&
         (P & PWR_RST_B) != 0 && (R (MCU_PROT_RDY) & (BIT0 | BIT1)) == 0 && (R (PROT_RDY0) & BIT8) == 0 &&
         (R (PROT_RDY1) & BIT12) == 0;
}

STATIC
VOID
ConnPowerOff (BOOLEAN Readable)
{
  DEBUG ((EFI_D_WARN, "wifi-probe: power off\n"));
  Wm (RGU_VCORE_SWRST, 0x88000020, 0xFF000020);
  if (Readable) {
    MmioAnd32 (CONN_HIF_CFG_RSV, ~(UINT32)BIT7);
  }
  ProtOn ("AHB Tx prot on ", PROT_EN1, PROT_RDY1, 12);
  ProtOn ("AXI Tx prot on ", MCU_PROT_EN, MCU_PROT_RDY, 1);
  ProtOn ("AXI Rx prot on ", PROT_EN0, PROT_RDY0, 8);
  ProtOn ("AHB Rx prot on ", MCU_PROT_EN, MCU_PROT_RDY, 0);
  MmioAnd32 (SPM_CONN_PWR_CON, ~(UINT32)PWR_RST_B);
  MmioOr32 (SPM_CONN_PWR_CON, PWR_ISO);
  Wm (RGU_VLP_SWRST, 0x88004000, 0xFF004000);
  MmioOr32 (SPM_CONN_PWR_CON, PWR_CLK_DIS);
  MicroSecondDelay (1);
  MmioAnd32 (SPM_CONN_PWR_CON, ~(UINT32)PWR_ON);
  MmioAnd32 (SPM_CONN_PWR_CON, ~(UINT32)PWR_ON_S);
}

#define CONN_EMI_BASE    0x7C000000ULL
#define CONN_EMI_SIZE    0x00500000
#define PATCH_SRC        0x230000000ULL
#define EMI_PERI_MAPPING (INFRA + 0x388)
#define EMI_GPS_MAPPING  (INFRA + 0x398)
#define CONN_ON_EMI_SLP  0x180C1168
#define CONN_ON_ADIE_CTL 0x180C1500
#define RF_SPI           0x180C6000
#define CONN_BT_ENTRY    0x18002504
#define CONN_WF_ENTRY    0x18002508
#define CONN_BUSHANGCR   0x18002440
#define CONN_TO_INFRA    0x1800217C
#define CONN_DBG_CTL     0x1800216C

STATIC BOOLEAN mKeepOn;
STATIC BOOLEAN mWifiUp;
STATIC BOOLEAN mNoScanTest;
STATIC UINT8   mOwnMac[6];
STATIC BOOLEAN mHaveMac;
STATIC UINT32 mPatchSize[4];

STATIC
BOOLEAN
CopyPatches (VOID)
{
  STATIC CONST CHAR8 *Names[] = { "mcu", "bt", "wifi" };
  BOOLEAN Ok = TRUE;
  for (UINTN i = 0; i < 3; i++) {
    UINT8  *Src = PHYS (PATCH_SRC + i * SIZE_1MB);
    UINT32 Addr = *(UINT32 *)(Src + 0x18);
    UINT32 Off  = (Addr - 0xF0000000) & ~0xFFFu;
    UINT32 Len  = mPatchSize[i] > 48 ? mPatchSize[i] - 48 : 0;
    Src[15] = 0;
    if (Len == 0 || Len > SIZE_1MB || (Addr >> 24) != 0xF0 || Off + Len > CONN_EMI_SIZE) {
      DEBUG ((EFI_D_ERROR, "wifi-probe:   %a patch bad (addr %08x size %x)\n", Names[i], Addr, mPatchSize[i]));
      Ok = FALSE;
      continue;
    }
    UINT8 *Dst = PHYS (CONN_EMI_BASE + Off);
    CopyMem (Dst, Src + 48, Len);
    WriteBackDataCacheRange (Dst, Len);
    DEBUG ((EFI_D_WARN, "wifi-probe:   %a patch %a -> EMI +%x, %x bytes, first word %08x\n", Names[i], Src, Off, Len,
            *(UINT32 *)Dst));
  }
  return Ok;
}

#define PMIF_ACC   0x1C8048C0
#define PMIF_WDATA 0x1C8048C4
#define PMIF_RDATA 0x1C8048D4
#define PMIF_VLD   0x1C8048E4
#define PMIF_STA   0x1C8048E8

STATIC
BOOLEAN
PmifWait (UINT32 State)
{
  for (UINTN i = 0; i < 10000; i++) {
    if (((R (PMIF_STA) >> 1) & 7) == State) {
      return TRUE;
    }
    MicroSecondDelay (1);
  }
  DEBUG ((EFI_D_ERROR, "wifi-probe:   PMIF timeout (sta %08x, want %u)\n", R (PMIF_STA), State));
  return FALSE;
}

STATIC
INT32
PmicRead (UINT32 Sid, UINT32 Addr)
{
  if (!PmifWait (0)) {
    return -1;
  }
  MmioWrite32 (PMIF_ACC, (3u << 30) | (Sid << 24) | Addr);
  if (!PmifWait (6)) {
    return -1;
  }
  UINT32 V = R (PMIF_RDATA) & 0xFF;
  MmioWrite32 (PMIF_VLD, 1);
  return (INT32)V;
}

STATIC
VOID
PmicWrite (UINT32 Sid, UINT32 Addr, UINT32 Val)
{
  if (!PmifWait (0)) {
    return;
  }
  MmioWrite32 (PMIF_WDATA, Val & 0xFF);
  MmioWrite32 (PMIF_ACC, (3u << 30) | BIT29 | (Sid << 24) | Addr);
  PmifWait (0);
}

STATIC
VOID
PmicSet (CONST CHAR8 *Name, UINT32 Sid, UINT32 Addr, UINT32 Clear, UINT32 Set)
{
  INT32 Old = PmicRead (Sid, Addr);
  if (Old < 0) {
    return;
  }
  PmicWrite (Sid, Addr, ((UINT32)Old & ~Clear) | Set);
  DEBUG ((EFI_D_WARN, "wifi-probe:   %a sid %u %04x: %02x -> %02x\n", Name, Sid, Addr, Old, PmicRead (Sid, Addr)));
}

STATIC
VOID
AdieRails (VOID)
{
  DEBUG ((EFI_D_WARN, "wifi-probe: 0b A-die rails (PMIC over SPMI), chip ids %02x %02x\n", PmicRead (4, 0xB), PmicRead (5, 0xB)));
  PmicWrite (9, 0x39E, 0x7A);
  PmicWrite (9, 0x39F, 0x99);
  PmicSet ("vrfck1 voter", 9, 0x1C92, 0xF, 0x0);
  PmicWrite (9, 0x39E, 0);
  PmicWrite (9, 0x39F, 0);
  PmicSet ("VRFIO18 vosel", 4, 0x1F2C, 0xF, 0xC);
  PmicSet ("VRFIO18 rc op", 4, 0x1BD2, 0, 0xC0);
  PmicSet ("VRFIO18 rc op", 4, 0x1BD3, 0, 0x03);
  PmicSet ("VRFIO18 en   ", 4, 0x1BCD, 0x2, 0x1);
  MicroSecondDelay (300);
  PmicSet ("VCN33_1 vosel", 5, 0x1DB1, 0xF, 0xD);
  PmicSet ("VCN33_1 rc op", 5, 0x1C44, 0, 0xC0);
  PmicSet ("VCN33_1 rc op", 5, 0x1C45, 0, 0x03);
  PmicSet ("VCN33_1 en   ", 5, 0x1C3F, 0x2, 0x1);
  MicroSecondDelay (300);
  DEBUG ((EFI_D_WARN, "wifi-probe:   status VRFIO18 %02x VCN33_1 %02x\n", PmicRead (4, 0x1BD1), PmicRead (5, 0x1C43)));
}

STATIC
VOID
AdieId (VOID)
{
  UINTN i;
  MmioOr32 (CONN_ON_ADIE_CTL, BIT0);
  for (i = 0; i < 10 && (R (RF_SPI) & BIT0) != 0; i++) {
    MicroSecondDelay (500);
  }
  MmioWrite32 (RF_SPI + 0x50, 0xB024);
  MmioWrite32 (RF_SPI + 0x54, 0);
  for (i = 0; i < 10 && (R (RF_SPI) & BIT5) != 0; i++) {
    MicroSecondDelay (500);
  }
  UINT32 Rd = R (RF_SPI + 0x58);
  MmioAnd32 (CONN_ON_ADIE_CTL, ~(UINT32)BIT0);
  DEBUG ((EFI_D_WARN, "wifi-probe:   A-die id %04x (RDAT %08x, SPI status %08x) %a\n", Rd >> 16, Rd, R (RF_SPI),
          (Rd >> 16) == 0x6631 ? "OK" : "no answer (rails off?)"));
}

#define BTIF          0x1100C000
#define BTIF_LSR      (BTIF + 0x14)
#define BTIF_FIFOCTRL (BTIF + 0x08)
#define BTIF_FAKELCR  (BTIF + 0x0C)
#define BTIF_SLEEP_EN (BTIF + 0x48)
#define BTIF_DMA_EN   (BTIF + 0x4C)
#define BTIF_TRI_LVL  (BTIF + 0x60)
#define BTIF_WAK      (BTIF + 0x64)
#define PERAO_CG0_STA 0x11036010
#define PERAO_CG0_CLR 0x1103602C

STATIC UINT8   mRx[4096];
STATIC BOOLEAN mFull;
STATIC UINT8   mTxSeq, mRxSeq;

STATIC
VOID
LogBytes (CONST CHAR8 *What, CONST UINT8 *B, UINTN N)
{
  CHAR8 Line[3 * 32 + 1];
  UINTN Max = N > 128 ? 128 : N;
  DEBUG ((EFI_D_WARN, "wifi-probe:   %a (%u bytes)\n", What, (UINT32)N));
  for (UINTN o = 0; o < Max; o += 32) {
    UINTN k = 0;
    for (UINTN i = o; i < Max && i < o + 32; i++) {
      STATIC CONST CHAR8 H[] = "0123456789abcdef";
      Line[k++] = H[B[i] >> 4]; Line[k++] = H[B[i] & 15]; Line[k++] = ' ';
    }
    Line[k] = 0;
    DEBUG ((EFI_D_WARN, "wifi-probe:     %a\n", Line));
  }
}

STATIC
UINT16
Crc16Arc (CONST UINT8 *P, UINTN N)
{
  UINT16 C = 0;
  for (UINTN i = 0; i < N; i++) {
    C ^= P[i];
    for (UINTN b = 0; b < 8; b++) {
      C = (C & 1) ? (UINT16)((C >> 1) ^ 0xA001) : (UINT16)(C >> 1);
    }
  }
  return C;
}

STATIC
VOID
BtifPut (CONST UINT8 *F, UINTN N)
{
  for (UINTN i = 0; i < N; i++) {
    UINTN t = 0;
    while ((R (BTIF_LSR) & BIT5) == 0 && t++ < 10000) {
      MicroSecondDelay (1);
    }
    MmioWrite32 (BTIF, F[i]);
  }
}

STATIC
INT32
BtifGet (UINTN TimeoutUs)
{
  UINTN Spins = 0;
  while ((R (BTIF_LSR) & BIT0) == 0) {
    if (++Spins >= 100) {
      if (TimeoutUs == 0) {
        return -1;
      }
      MicroSecondDelay (1);
      TimeoutUs--;
      Spins = 0;
    }
  }
  return (INT32)(R (BTIF) & 0xFF);
}

STATIC
VOID
StpSend (UINT8 Type, CONST UINT8 *P, UINTN Len)
{
  UINT8  F[8 + 256];
  UINT16 Crc = mFull ? Crc16Arc (P, Len) : 0;
  F[0] = mFull ? (UINT8)(0x80 | (mTxSeq << 3) | mRxSeq) : 0x80;
  F[1] = (UINT8)((Type << 4) | ((Len >> 8) & 0xF));
  F[2] = (UINT8)Len;
  F[3] = mFull ? (UINT8)(F[0] + F[1] + F[2]) : 0;
  CopyMem (F + 4, P, Len);
  F[4 + Len] = (UINT8)Crc;
  F[5 + Len] = (UINT8)(Crc >> 8);
  if (mFull) {
    mTxSeq = (mTxSeq + 1) & 7;
  }
  BtifPut (F, Len + 6);
}

STATIC
VOID
StpAck (VOID)
{
  UINT8 F[4];
  F[0] = (UINT8)(0x80 | mRxSeq);
  F[1] = 0;
  F[2] = 0;
  F[3] = F[0];
  BtifPut (F, 4);
}

STATIC
INTN
StpRecv (UINT8 *Type, UINT8 *P, UINTN Max, UINTN TimeoutUs)
{
  UINT8 H[4];
  INT32 c;
  UINTN n = 0;
  while (TRUE) {
    if ((c = BtifGet (n == 0 ? TimeoutUs : 10000)) < 0) {
      return -1;
    }
    H[n++] = (UINT8)c;
    if (n == 1 && (H[0] & 0xC0) != 0x80) {
      n = 0;
      continue;
    }
    if (n < 4) {
      continue;
    }
    if (H[3] != 0 && H[3] != (UINT8)(H[0] + H[1] + H[2])) {
      DEBUG ((EFI_D_WARN, "wifi-probe:   stp: bad header %02x %02x %02x %02x\n", H[0], H[1], H[2], H[3]));
      CopyMem (H, H + 1, 3);
      n = 3;
      continue;
    }
    n = 0;
    UINTN Len = ((H[1] & 0xF) << 8) | H[2];
    if (Len == 0) {
      continue;
    }
    for (UINTN i = 0; i < Len + 2; i++) {
      if ((c = BtifGet (10000)) < 0) {
        DEBUG ((EFI_D_ERROR, "wifi-probe:   stp: frame cut after %u of %u bytes\n", (UINT32)i, (UINT32)Len));
        return -1;
      }
      if (i < Max) {
        P[i] = (UINT8)c;
      }
    }
    *Type = H[1] >> 4;
    if (mFull && H[3] != 0) {
      mRxSeq = (H[0] >> 3) & 7;
      StpAck ();
    }
    return (INTN)Len;
  }
}

STATIC
INTN
WmtCmd (CONST CHAR8 *Name, CONST UINT8 *Cmd, UINTN Len, UINTN TimeoutUs)
{
  UINT8 Type;
  INTN  N;
  MmioAnd32 (BTIF_WAK, ~(UINT32)BIT0);
  MicroSecondDelay (150);
  MmioOr32 (BTIF_WAK, BIT0);
  StpSend (4, Cmd, Len);
  while ((N = StpRecv (&Type, mRx, sizeof (mRx), TimeoutUs)) >= 0) {
    if (Type == 4) {
      LogBytes (Name, mRx, (UINTN)N);
      return N;
    }
    DEBUG ((EFI_D_WARN, "wifi-probe:   (type %u frame, %u bytes)\n", Type, (UINT32)N));
  }
  DEBUG ((EFI_D_ERROR, "wifi-probe:   %a: no answer\n", Name));
  return -1;
}

typedef struct { CONST UINT8 *Cmd; UINTN Len; } WMT_CMD;
STATIC CONST UINT8 mWmt0[] = { 0x01, 0x04, 0x01, 0x00, 0x04 };
STATIC CONST UINT8 mWmt1[] = { 0x01, 0x02, 0x05, 0x00, 0x11, 0x55, 0x68, 0x00, 0x00 };
STATIC CONST UINT8 mWmt2[] = { 0x01, 0x02, 0x01, 0x00, 0x12 };
STATIC CONST UINT8 mWmt3[] = { 0x01, 0x02, 0x30, 0x00, 0x14, 0x2e, 0x80, 0x01, 0x00, 0x02, 0x00, 0x0f, 0x02, 0x00, 0x01, 0x81, 0x03, 0x00, 0x01, 0x8f, 0x04, 0x00, 0x01, 0x83, 0x05, 0x00, 0x04, 0x07, 0x09, 0x0f, 0x06, 0x06, 0x00, 0x04, 0x08, 0x0b, 0x0e, 0x05, 0x07, 0x00, 0x04, 0x0c, 0x0a, 0x0e, 0x06, 0x08, 0x00, 0x04, 0x08, 0x08, 0x0e, 0x07 };
STATIC CONST UINT8 mWmt4[] = { 0x01, 0x02, 0x04, 0x00, 0x10, 0x03, 0xc0, 0x0e };
STATIC CONST UINT8 mWmt5[] = { 0x01, 0x14, 0x01, 0x00, 0x03 };
STATIC CONST UINT8 mWmt6[] = { 0x01, 0x10, 0x04, 0x00, 0x1e, 0x00, 0x00, 0x00 };
STATIC CONST UINT8 mWmt7[] = { 0x01, 0x10, 0x04, 0x00, 0x1f, 0x00, 0x00, 0x00 };
STATIC CONST UINT8 mWmt8[] = { 0x01, 0x10, 0x04, 0x00, 0x20, 0x00, 0x00, 0x00 };
STATIC CONST UINT8 mWmt9[] = { 0x01, 0x05, 0x02, 0x00, 0x02, 0x02 };
#define WCMD(a) { a, sizeof (a) }
STATIC CONST WMT_CMD mInitFull[] = { WCMD (mWmt0), WCMD (mWmt1), WCMD (mWmt2), WCMD (mWmt3), WCMD (mWmt4) };
STATIC CONST WMT_CMD mInitAfterCal[] = { WCMD (mWmt5), WCMD (mWmt6), WCMD (mWmt7), WCMD (mWmt8), WCMD (mWmt9) };

STATIC
BOOLEAN
WmtInit (VOID)
{
  STATIC CONST UINT8 QueryStp[] = { 0x01, 0x04, 0x01, 0x00, 0x04 };
  STATIC CONST UINT8 SetStp[]   = { 0x01, 0x04, 0x05, 0x00, 0x03, 0xdb, 0x0e, 0x68, 0x01 };
  STATIC CONST UINT8 Cal[]      = { 0x01, 0x14, 0x01, 0x00, 0x01 };
  INT32 c;

  DEBUG ((EFI_D_WARN, "wifi-probe: 9 BTIF + WMT init\n"));
  MmioWrite32 (PERAO_CG0_CLR, BIT9 | BIT28);
  MicroSecondDelay (10);
  if ((R (PERAO_CG0_STA) & BIT9) != 0) {
    DEBUG ((EFI_D_ERROR, "wifi-probe:   BTIF clock still gated, not touching BTIF\n"));
    return FALSE;
  }
  MmioWrite32 (BTIF_FAKELCR, 0);
  MmioWrite32 (BTIF_DMA_EN, 0);
  MmioWrite32 (BTIF + 0x04, 0);
  MmioWrite32 (BTIF_SLEEP_EN, 0);
  MmioWrite32 (BTIF_TRI_LVL, 8 | (1 << 4));
  MmioOr32 (BTIF_FIFOCTRL, BIT1);
  MmioAnd32 (BTIF_FIFOCTRL, ~(UINT32)BIT1);
  MmioOr32 (BTIF_FIFOCTRL, BIT2);
  MmioAnd32 (BTIF_FIFOCTRL, ~(UINT32)BIT2);
  while ((c = BtifGet (20000)) >= 0) {
    DEBUG ((EFI_D_WARN, "wifi-probe:   stray rx %02x\n", c));
  }

  mFull = FALSE;
  if (WmtCmd ("query stp (mand)", QueryStp, sizeof (QueryStp), 100000) < 0 ||
      WmtCmd ("set stp full", SetStp, sizeof (SetStp), 100000) < 0) {
    return FALSE;
  }
  mFull = TRUE;
  mTxSeq = 0;
  mRxSeq = 7;
  MicroSecondDelay (10000);
  for (UINTN i = 0; i < ARRAY_SIZE (mInitFull); i++) {
    if (WmtCmd ("init", mInitFull[i].Cmd, mInitFull[i].Len, 100000) < 0) {
      return FALSE;
    }
  }
  DEBUG ((EFI_D_WARN, "wifi-probe: 10 RF calibration (Android: ~1.1 s)\n"));
  if (WmtCmd ("calibration", Cal, sizeof (Cal), 5000000) < 0) {
    return FALSE;
  }
  for (UINTN i = 0; i < ARRAY_SIZE (mInitAfterCal); i++) {
    if (WmtCmd ("after cal", mInitAfterCal[i].Cmd, mInitAfterCal[i].Len, 200000) < 0) {
      return FALSE;
    }
  }
  DEBUG ((EFI_D_WARN, "wifi-probe:   WMT init done\n"));
  return TRUE;
}

#define WF(o)        (0x18000000 + (o))
#define RING_N       16
#define DATA_RING_N  128
#define TXN(r)       ((r) == 0 ? DATA_RING_N : RING_N)
#define RXN(r)       ((r) == 0 ? DATA_RING_N : RING_N)
#define BUF_SZ       4096
#define RAMCODE_SRC  0x230300000ULL

typedef struct { UINT32 Ptr0, Ctl, Ptr1, Ext; } WFDMA_DESC;

STATIC WFDMA_DESC *mTxD[16];
STATIC WFDMA_DESC *mRxD[2];
STATIC UINT8      *mTxBuf[16];
STATIC UINT8      *mRxBuf[2];
STATIC UINT32     mTxIdx[16], mRxIdx[2];
STATIC UINT8      mSeq;

#define TOKEN_N      512
#define TOKEN_BUF_SZ 2048
STATIC UINT8  *mTokBuf;
STATIC UINT16  mTokFree[TOKEN_N];
STATIC UINT8   mTokBusy[TOKEN_N];
STATIC UINT32  mTokFreeN, mTokOdd;

STATIC
VOID
TokenReset (VOID)
{
  for (UINTN i = 0; i < TOKEN_N; i++) {
    mTokFree[i] = (UINT16)(TOKEN_N - 1 - i);
    mTokBusy[i] = 0;
  }
  mTokFreeN = TOKEN_N;
}

STATIC
VOID
TokenDone (CONST UINT8 *P, UINTN Len)
{
  Len = MIN (Len, (UINTN)*(CONST UINT16 *)P);
  for (UINTN o = 8; o + 4 <= Len; o += 4) {
    UINT32 T = *(CONST UINT16 *)(P + o) & 0x7FFF;
    if (T < TOKEN_N && mTokBusy[T]) {
      mTokBusy[T] = 0;
      mTokFree[mTokFreeN++] = (UINT16)T;
    } else {
      mTokOdd++;
    }
  }
}

#define WIFI_DMA_BASE 0xBE000000ULL
#define WIFI_DMA_SIZE 0x00600000
STATIC UINTN mDmaUsed;

STATIC
VOID *
LowPages (UINTN Bytes)
{
  Bytes = ALIGN_VALUE (Bytes, SIZE_4KB);
  if (mDmaUsed + Bytes > WIFI_DMA_SIZE) {
    return NULL;
  }
  VOID *P = PHYS (WIFI_DMA_BASE + mDmaUsed);
  mDmaUsed += Bytes;
  ZeroMem (P, Bytes);
  WriteBackInvalidateDataCacheRange (P, Bytes);
  return P;
}

STATIC
UINT32
DmaPa (CONST VOID *P)
{
  return (UINT32)(WIFI_DMA_BASE + (UINT32)((CONST UINT8 *)P - (CONST UINT8 *)PHYS (WIFI_DMA_BASE)));
}

STATIC
VOID
WfW (UINT32 Off, UINT32 Val)
{
  MmioWrite32 (WF (Off), Val);
}

STATIC
BOOLEAN
RingsAlloc (VOID)
{
  STATIC CONST UINT8 Tx[] = { 0, 1, 15, 3 };
  for (UINTN i = 0; i < ARRAY_SIZE (Tx); i++) {
    mTxD[Tx[i]] = LowPages (TXN (Tx[i]) * sizeof (WFDMA_DESC));
    mTxBuf[Tx[i]] = LowPages (TXN (Tx[i]) * BUF_SZ);
    if (mTxD[Tx[i]] == NULL || mTxBuf[Tx[i]] == NULL) {
      return FALSE;
    }
  }
  mTokBuf = LowPages (TOKEN_N * TOKEN_BUF_SZ);
  if (mTokBuf == NULL) {
    return FALSE;
  }
  TokenReset ();
  for (UINTN r = 0; r < 2; r++) {
    mRxD[r] = LowPages (RXN (r) * sizeof (WFDMA_DESC));
    mRxBuf[r] = LowPages (RXN (r) * BUF_SZ);
    if (mRxD[r] == NULL || mRxBuf[r] == NULL) {
      return FALSE;
    }
    for (UINTN k = 0; k < RXN (r); k++) {
      mRxD[r][k].Ptr0 = DmaPa (mRxBuf[r] + k * BUF_SZ);
      mRxD[r][k].Ctl = BUF_SZ << 16;
    }
    WriteBackDataCacheRange (mRxD[r], RXN (r) * sizeof (WFDMA_DESC));
  }
  return TRUE;
}

STATIC
VOID
WfdmaSetup (VOID)
{
  STATIC CONST UINT32 Shdl[][2] = {
    { 0x601c, 0x180001 }, { 0x6010, 0xfffc0000 }, { 0x6020, 0xfff0003 }, { 0x6024, 0xfff0003 }, { 0x6028, 0 },
    { 0x60d0, 0x11110000 }, { 0x602c, 0 }, { 0x6030, 0 }, { 0x6034, 0 }, { 0x6038, 0 }, { 0x603c, 0 },
    { 0x6040, 0 }, { 0x6044, 0 }, { 0x6048, 0 }, { 0x604c, 0 }, { 0x6050, 0 }, { 0x6054, 0 }, { 0x6058, 0 },
  };
  DEBUG ((EFI_D_WARN, "wifi-probe:   driver own: HOST_CSR 7000 %08x\n", R (WF (0x7000))));
  WfW (0x7008, 1);
  WfW (0x7000, 2);
  for (UINTN i = 0; i < 20; i++) {
    MicroSecondDelay (1000);
    DEBUG ((EFI_D_WARN, "wifi-probe:     7000 %08x\n", R (WF (0x7000))));
    if (i >= 3 && R (WF (0x7000)) == R (WF (0x7000))) {
      break;
    }
  }
  DEBUG ((EFI_D_WARN, "wifi-probe:   40a8 %08x, 0x18000000 %08x\n", R (WF (0x40a8)), R (WF (0))));
  WfW (0x40a8, 0x13);
  WfW (0x80d0, 0x800000);
  for (UINTN i = 0; i < ARRAY_SIZE (Shdl); i++) {
    WfW (Shdl[i][0], Shdl[i][1]);
  }
  WfW (0x4204, 0);
  WfW (0x4208, 0x10001870);
  WfW (0x4224, 0);
  WfW (0x41f4, 0x3c);
  WfW (0x4160, 0x10);
  WfW (0x420c, 0xffffffff);
  WfW (0x4154, 0x20001);
  WfW (0x4100, 0x20);
  WfW (0x4100, 0x30);
  WfW (0x4154, 0x30000);
  STATIC CONST UINT32 TxR[][2] = { { 0, 0x4500 }, { 1, 0x4504 }, { 15, 0x450c }, { 3, 0x4510 } };
  for (UINTN i = 0; i < ARRAY_SIZE (TxR); i++) {
    UINT32 B = 0x4300 + TxR[i][0] * 0x10;
    WfW (B, DmaPa (mTxD[TxR[i][0]]));
    WfW (B + 8, 0);
    WfW (B + 4, TXN (TxR[i][0]));
    WfW (TxR[i][1], 0);
    mTxIdx[TxR[i][0]] = 0;
  }
  for (UINTN r = 0; r < 2; r++) {
    UINT32 B = 0x4400 + (UINT32)r * 0x10;
    WfW (B, DmaPa (mRxD[r]));
    WfW (B + 8, RXN (r) - 1);
    WfW (B + 4, RXN (r));
    WfW (0x4580 + (UINT32)r * 4, 0);
    mRxIdx[r] = 0;
  }
  WfW (0x4204, 0x200800b3);
  WfW (0x4208, 0x54001875);
  WfW (0x4224, 0);
  WfW (0x41f4, 0x3c);
  WfW (0x4160, 0x10);
  WfW (0x4224, 0);
  WfW (0x4260, 0x20002);
  WfW (0x4264, 0x20002);
  WfW (0x40a8, 0x13);
  WfW (0x4208, 0x54001a75);
  DEBUG ((EFI_D_WARN, "wifi-probe:   WFDMA GLO_CFG %08x, TX3 base %08x cnt %u, RX1 base %08x\n", R (WF (0x4208)),
          R (WF (0x4330)), R (WF (0x4334)), R (WF (0x4410))));
}

STATIC
BOOLEAN
TxSend (UINTN Ring, CONST UINT8 *P, UINTN Len)
{
  UINT32 Idx = mTxIdx[Ring];
  UINT8 *Buf = mTxBuf[Ring] + Idx * BUF_SZ;
  CopyMem (Buf, P, Len);
  WriteBackDataCacheRange (Buf, Len);
  mTxD[Ring][Idx].Ptr0 = DmaPa (Buf);
  mTxD[Ring][Idx].Ctl = ((UINT32)Len << 16) | BIT30;
  mTxD[Ring][Idx].Ptr1 = 0;
  mTxD[Ring][Idx].Ext = 0;
  WriteBackDataCacheRange (&mTxD[Ring][Idx], sizeof (WFDMA_DESC));
  mTxIdx[Ring] = (Idx + 1) % TXN (Ring);
  WfW (0x4308 + (UINT32)Ring * 0x10, mTxIdx[Ring]);
  for (UINTN t = 0; t < 100000; t++) {
    if (R (WF (0x430c + (UINT32)Ring * 0x10)) == mTxIdx[Ring]) {
      return TRUE;
    }
    MicroSecondDelay (1);
  }
  DEBUG ((EFI_D_ERROR, "wifi-probe:   TX%u stuck: cidx %u didx %u\n", (UINT32)Ring, mTxIdx[Ring],
          R (WF (0x430c + (UINT32)Ring * 0x10))));
  return FALSE;
}

STATIC
INTN
RxGet (UINTN Ring, UINT8 *Out, UINTN Max, UINTN TimeoutUs)
{
  UINT32 Idx = mRxIdx[Ring];
  WFDMA_DESC *D = &mRxD[Ring][Idx];
  for (UINTN t = 0; t <= TimeoutUs; t += 10) {
    InvalidateDataCacheRange (D, sizeof (*D));
    if ((D->Ctl & BIT31) != 0) {
      UINTN Len = (D->Ctl >> 16) & 0x3FFF;
      UINT8 *Buf = mRxBuf[Ring] + Idx * BUF_SZ;
      InvalidateDataCacheRange (Buf, BUF_SZ);
      CopyMem (Out, Buf, Len < Max ? Len : Max);
      if (Ring == 1 && Len >= 12 && (*(UINT32 *)Buf >> 29) == 6) {
        TokenDone (Buf, MIN (Len, BUF_SZ));
      }
      mRxIdx[Ring] = (Idx + 1) % RXN (Ring);
      if ((Idx & 3) == 3) {
        WFDMA_DESC *L = &mRxD[Ring][Idx & ~3u];
        for (UINTN k = 0; k < 4; k++) {
          L[k].Ctl = BUF_SZ << 16;
        }
        WriteBackDataCacheRange (L, 4 * sizeof (*L));
        WfW (0x4408 + (UINT32)Ring * 0x10, Idx);
      }
      return (INTN)Len;
    }
    MicroSecondDelay (10);
  }
  return -1;
}

STATIC
BOOLEAN
InitCmd (UINT8 Cid, CONST VOID *Payload, UINTN Len, BOOLEAN Data, BOOLEAN WaitEvent, CONST CHAR8 *Name)
{
  STATIC UINT8 Pkt[64 + 2048];
  UINTN Total = 64 + Len;
  ZeroMem (Pkt, 64);
  *(UINT32 *)(Pkt + 0) = (Data ? 0xF8000000 : 0x80000000) | (UINT32)Total;
  *(UINT32 *)(Pkt + 4) = Data ? 0x0300A000 : 0x0200A000;
  *(UINT16 *)(Pkt + 32) = (UINT16)(Total - 32);
  Pkt[36] = Cid;
  Pkt[37] = 0xA0;
  Pkt[39] = ++mSeq;
  CopyMem (Pkt + 64, Payload, Len);
  if (!TxSend (3, Pkt, Total)) {
    return FALSE;
  }
  if (!WaitEvent) {
    return TRUE;
  }
  INTN N = RxGet (1, mRx, sizeof (mRx), 500000);
  if (N < 0) {
    DEBUG ((EFI_D_ERROR, "wifi-probe:   %a: no event (RX1 cidx %u didx %u)\n", Name, R (WF (0x4418)), R (WF (0x441c))));
    return FALSE;
  }
  LogBytes (Name, mRx, (UINTN)N);
  return TRUE;
}

STATIC
BOOLEAN
WifiCmdNoWait (UINT8 Cid, UINT8 SetQuery, CONST VOID *Payload, UINTN Len)
{
  STATIC UINT8 Pkt[64 + 2048];
  STATIC UINT8 CmdSeq = 0x80;
  UINTN Total = 64 + Len;
  if (Len > 2048) {
    return FALSE;
  }
  ZeroMem (Pkt, 64);
  *(UINT32 *)(Pkt + 0) = 0x80000000 | (UINT32)Total;
  *(UINT32 *)(Pkt + 4) = 0x0200A000;
  *(UINT16 *)(Pkt + 32) = (UINT16)(Total - 32);
  Pkt[36] = Cid;
  Pkt[37] = 0xA0;
  Pkt[38] = SetQuery;
  Pkt[39] = ++CmdSeq;
  Pkt[42] = 3;
  if (Len != 0) {
    CopyMem (Pkt + 64, Payload, Len);
  }
  return TxSend (15, Pkt, Total);
}

STATIC
VOID
WifiCmd (UINT8 Cid, UINT8 SetQuery, CONST VOID *Payload, UINTN Len, CONST CHAR8 *Name)
{
  DEBUG ((EFI_D_WARN, "wifi-probe:   cmd %02x (%a)\n", Cid, Name));
  if (!WifiCmdNoWait (Cid, SetQuery, Payload, Len)) {
    return;
  }
  for (UINTN i = 0; i < 10; i++) {
    INTN N = RxGet (1, mRx, sizeof (mRx), 100000);
    if (N < 0) {
      continue;
    }
    LogBytes ("event", mRx, (UINTN)N);
    if (N > 36 && mRx[24] == 0xEC) {
      UINTN Cnt = *(UINT16 *)(mRx + 32), o = 36;
      for (UINTN t = 0; t < Cnt && o + 8 <= (UINTN)N; t++) {
        UINT32 Tag = *(UINT32 *)(mRx + o), L = *(UINT32 *)(mRx + o + 4);
        UINT8 *V = mRx + o + 8;
        if (Tag == 5) {
          DEBUG ((EFI_D_WARN, "wifi-probe:     HW: product %04x eco %u mac ip %08x bb ip %08x top ip %08x config %08x\n",
                  *(UINT16 *)V, V[2], *(UINT32 *)(V + 4), *(UINT32 *)(V + 8), *(UINT32 *)(V + 12), *(UINT32 *)(V + 16)));
        } else if (Tag == 6) {
          DEBUG ((EFI_D_WARN, "wifi-probe:     SW: fw version %04x build %u branch %02x%02x%02x%02x date %02x %02x %02x %02x %02x %02x %02x %02x\n",
                  *(UINT16 *)V, *(UINT16 *)(V + 2), V[4], V[5], V[6], V[7], V[8], V[9], V[10], V[11], V[12], V[13], V[14], V[15]));
        } else if (Tag == 7) {
          DEBUG ((EFI_D_WARN, "wifi-probe:     MAC address %02x:%02x:%02x:%02x:%02x:%02x\n", V[0], V[1], V[2], V[3], V[4], V[5]));
        } else if (Tag == 0x14) {
          DEBUG ((EFI_D_WARN, "wifi-probe:     A-die: product %04x eco %04x\n", *(UINT16 *)V, *(UINT16 *)(V + 2)));
        } else {
          DEBUG ((EFI_D_WARN, "wifi-probe:     tag %02x len %u: %08x %08x\n", Tag, L, L >= 4 ? *(UINT32 *)V : 0, L >= 8 ? *(UINT32 *)(V + 4) : 0));
        }
        o += 8 + L;
      }
    }
    for (UINTN a = 0; a < (UINTN)N; ) {
      UINTN b = a;
      while (b < (UINTN)N && mRx[b] >= 0x20 && mRx[b] < 0x7F) {
        b++;
      }
      if (b - a >= 6) {
        CHAR8 Str[80];
        UINTN L = MIN (b - a, sizeof (Str) - 1);
        CopyMem (Str, mRx + a, L);
        Str[L] = 0;
        DEBUG ((EFI_D_WARN, "wifi-probe:     +%03x \"%a\"\n", (UINT32)a, Str));
      }
      a = b + 1;
    }
  }
}

#define INIT_SRC 0x230400000ULL

STATIC
VOID
DrainEvents (UINTN TimeoutUs, BOOLEAN Quiet)
{
  INTN N;
  while ((N = RxGet (1, mRx, sizeof (mRx), TimeoutUs)) >= 0) {
    if (!Quiet) {
      DEBUG ((EFI_D_WARN, "wifi-probe:     event %02x len %u\n", N > 24 ? mRx[24] : 0, (UINT32)N));
    }
  }
}

STATIC
BOOLEAN
WifiInitScript (VOID)
{
  UINT8 *S = PHYS (INIT_SRC);
  if (S == NULL || CompareMem (S, "MWWFINIT", 8) != 0) {
    DEBUG ((EFI_D_WARN, "wifi-probe:   no init script at 0x230400000 (wifiinit.bin), stopping after the firmware start\n"));
    return FALSE;
  }
  UINT32 Cnt = *(UINT32 *)(S + 8), Total = *(UINT32 *)(S + 12), Off = 16;
  DEBUG ((EFI_D_WARN, "wifi-probe: 12 init script: %u commands\n", Cnt));
  for (UINT32 i = 0; i < Cnt && Off + 4 <= Total; i++) {
    UINT32 L = *(UINT32 *)(S + Off);
    if (L < 64 || L > BUF_SZ || Off + 4 + L > Total) {
      DEBUG ((EFI_D_ERROR, "wifi-probe:   init script entry %u bad (len %u)\n", i, L));
      return FALSE;
    }
    CONST UINT8 *C = S + Off + 4;
    if (C[36] == 0x11 && L >= 74 && C[64] == 0 && C[65] == 1) {
      CopyMem (mOwnMac, C + 68, 6);
      mHaveMac = TRUE;
    }
    if (!TxSend (15, C, L)) {
      return FALSE;
    }
    DrainEvents (2000, TRUE);
    Off += 4 + L;
  }
  DrainEvents (50000, FALSE);
  return TRUE;
}

typedef VOID (*MW_SCAN_CB) (VOID *Ctx, CONST UINT8 *Bssid, CONST UINT8 *Body, UINTN BodyLen, BOOLEAN Beacon,
                            UINT8 Channel, INT32 Rssi);

STATIC
INT32
RxdRssi (CONST UINT8 *B, UINTN N)
{
  UINT32 Vld = (*(CONST UINT32 *)B >> 25) & 0xF;
  UINTN  G3 = 20 + ((Vld & 8) ? 16 : 0) + ((Vld & 1) ? 16 : 0) + ((Vld & 2) ? 8 : 0);
  if ((Vld & 4) == 0 || G3 + 16 > N) {
    return -70;
  }
  UINT8 R0 = B[G3 + 12], R1 = B[G3 + 13];
  UINT8 R = (R0 <= 220 && R0 > R1) ? R0 : (R1 <= 220 ? R1 : R0);
  return (INT32)(R / 2) - 110;
}

STATIC UINT8 mScanSeen[64][6];
STATIC UINTN mScanNSeen;

STATIC
UINT8
FrameChannel (CONST UINT8 *Body, UINTN Len)
{
  UINT8 Ht = 0;
  for (UINTN e = 12; e + 2 <= Len && e + 2 + Body[e + 1] <= Len; e += 2 + Body[e + 1]) {
    if (Body[e] == 3 && Body[e + 1] == 1) {
      return Body[e + 2];
    }
    if (Body[e] == 61 && Body[e + 1] >= 1) {
      Ht = Body[e + 2];
    }
  }
  return Ht;
}

STATIC
BOOLEAN
ScanFrame (CONST UINT8 *B, UINTN N, MW_SCAN_CB Cb, VOID *Ctx)
{
  for (UINTN o = 16; o + 40 < N && o < 160; o += 2) {
    if ((B[o] != 0x80 && B[o] != 0x50) || B[o + 1] != 0 || B[o + 36] != 0 || B[o + 37] > 32) {
      continue;
    }
    CONST UINT8 *Bssid = B + o + 16;
    for (UINTN k = 0; k < mScanNSeen; k++) {
      if (CompareMem (mScanSeen[k], Bssid, 6) == 0) {
        return FALSE;
      }
    }
    if (mScanNSeen < ARRAY_SIZE (mScanSeen)) {
      CopyMem (mScanSeen[mScanNSeen++], Bssid, 6);
    }
    CONST UINT8 *Body = B + o + 24;
    UINTN BodyLen = N - (o + 24);
    Cb (Ctx, Bssid, Body, BodyLen, B[o] == 0x80, FrameChannel (Body, BodyLen), RxdRssi (B, N));
    return TRUE;
  }
  return FALSE;
}

STATIC
BOOLEAN
WifiScanStart (VOID)
{
  STATIC UINT8 Req[1188];
  ZeroMem (Req, sizeof (Req));
  Req[0] = 1;
  Req[1] = 0;
  Req[2] = 1;
  Req[3] = 1;
  Req[4] = 0;
  Req[7] = 1;
  return WifiCmdNoWait (0x03, 1, Req, sizeof (Req));
}

STATIC
UINTN
WifiScan (MW_SCAN_CB Cb, VOID *Ctx)
{
  UINTN   Frames = 0;
  BOOLEAN Done = FALSE;

  mScanNSeen = 0;
  if (!WifiScanStart ()) {
    return 0;
  }
  for (UINTN t = 0; t < 600 && !Done; t++) {
    INTN N;
    while ((N = RxGet (0, mRx, sizeof (mRx), 0)) >= 0) {
      Frames++;
      ScanFrame (mRx, (UINTN)N, Cb, Ctx);
    }
    while ((N = RxGet (1, mRx, sizeof (mRx), 0)) >= 0) {
      if (N > 24 && mRx[24] == 0x0D) {
        Done = TRUE;
      } else if (N > 24) {
        Frames++;
        ScanFrame (mRx, (UINTN)N, Cb, Ctx);
      }
    }
    MicroSecondDelay (10000);
  }
  DEBUG ((EFI_D_WARN, "wifi-probe:   scan: %u frames, %u access points, %a\n", (UINT32)Frames, (UINT32)mScanNSeen,
          Done ? "scan done" : "no scan done event"));
  return mScanNSeen;
}

STATIC
VOID
LogScanEntry (VOID *Ctx, CONST UINT8 *Bssid, CONST UINT8 *Body, UINTN BodyLen, BOOLEAN Beacon, UINT8 Channel,
              INT32 Rssi)
{
  DEBUG ((EFI_D_WARN, "wifi-probe:     %a %02x:%02x:%02x:%02x:%02x:%02x ch %u %d dBm ssid length %u\n",
          Beacon ? "beacon    " : "probe resp", Bssid[0], Bssid[1], Bssid[2], Bssid[3], Bssid[4], Bssid[5], Channel,
          Rssi, BodyLen > 13 ? Body[13] : 0));
}

STATIC
VOID
ScanTest (VOID)
{
  DEBUG ((EFI_D_WARN, "wifi-probe: 13 wildcard scan\n"));
  WifiScan (LogScanEntry, NULL);
}

typedef struct {
  UINT8   Bssid[6];
  UINT8   Channel;
  UINT8   Band;
  UINT8   SsidLen;
  UINT8   Ssid[32];
  UINT16  Capability;
  UINT16  BeaconInterval;
  UINT8   Dtim;
  UINT8   NRates;
  UINT8   Rates[16];
  UINT8   RsnLen;
  UINT8   Rsn[64];
  BOOLEAN Wmm;
  UINT8   WmmAc[16];
  BOOLEAN WmmParam;
  BOOLEAN Ht;
  UINT16  HtCap;
  UINT8   HtAmpdu;
  UINT8   HtMcs[10];
  UINT8   HtOp[6];
  UINT8   VhtCap[12];
  UINT8   VhtOp[3];
  BOOLEAN Vht;
} MW_BSS;

typedef struct {
  UINT16 Status;
  UINT16 Aid;
  UINTN  ReqLen, RespLen;
  UINT8  Req[512];
  UINT8  Resp[512];
} MW_ASSOC;

STATIC BOOLEAN mHtOff;
STATIC BOOLEAN mHtLink;
#define MW_HT(B)    (!mHtOff && !(mWifiOff & 1) && (B)->Ht && (B)->Wmm && (B)->HtMcs[0] != 0)
STATIC UINT32 mWifiOff;
#define MW_VHT(B)   (MW_HT (B) && !(mWifiOff & 8) && (B)->Vht && (B)->Band == 2 && (B)->VhtOp[0] == 1 && ((B)->HtOp[1] & 3) != 0)
#define MW_WLAN_AP  6
#define MW_BMC_WLAN 5
STATIC UINT16  mFrameSn;
STATIC UINT8   mChToken;

STATIC
INTN
RateBit (UINT8 R)
{
  STATIC CONST UINT8 Map[] = { 2, 4, 11, 22, 0, 0, 12, 18, 24, 36, 48, 72, 96, 108 };
  for (UINTN i = 0; i < ARRAY_SIZE (Map); i++) {
    if (Map[i] != 0 && Map[i] == (R & 0x7F)) {
      return (INTN)i;
    }
  }
  return -1;
}

STATIC
VOID
BssFromBeacon (MW_BSS *B, CONST UINT8 *Bssid, CONST UINT8 *Body, UINTN Len, UINT8 Channel)
{
  ZeroMem (B, sizeof (*B));
  CopyMem (B->Bssid, Bssid, 6);
  B->Channel = Channel;
  B->Band = Channel > 14 ? 2 : 1;
  B->BeaconInterval = *(CONST UINT16 *)(Body + 8);
  B->Capability = *(CONST UINT16 *)(Body + 10);
  B->Dtim = 1;
  for (UINTN e = 12; e + 2 <= Len && e + 2 + Body[e + 1] <= Len; e += 2 + Body[e + 1]) {
    CONST UINT8 Id = Body[e], L = Body[e + 1], *V = Body + e + 2;
    if (Id == 0 && L <= 32) {
      B->SsidLen = L;
      CopyMem (B->Ssid, V, L);
    } else if ((Id == 1 || Id == 50) && L <= 16) {
      for (UINTN i = 0; i < L && B->NRates < ARRAY_SIZE (B->Rates); i++) {
        if (RateBit (V[i]) >= 0) {
          B->Rates[B->NRates++] = V[i];
        }
      }
    } else if (Id == 5 && L >= 2) {
      B->Dtim = V[1] != 0 ? V[1] : 1;
    } else if (Id == 221 && L >= 5 && V[0] == 0x00 && V[1] == 0x50 && V[2] == 0xF2 && V[3] == 2) {
      B->Wmm = TRUE;
      if (L >= 24 && V[4] == 1) {
        CopyMem (B->WmmAc, V + 8, 16);
        B->WmmParam = TRUE;
      }
    } else if (Id == 45 && L >= 26) {
      B->HtCap = *(CONST UINT16 *)V;
      B->HtAmpdu = V[2];
      CopyMem (B->HtMcs, V + 3, 10);
      B->Ht = B->HtOp[0] != 0;
    } else if (Id == 61 && L >= 6) {
      CopyMem (B->HtOp, V, 6);
      B->Ht = B->HtCap != 0 || B->HtMcs[0] != 0;
    } else if (Id == 191 && L >= 12) {
      CopyMem (B->VhtCap, V, 12);
    } else if (Id == 192 && L >= 3) {
      CopyMem (B->VhtOp, V, 3);
      B->Vht = B->VhtCap[4] != 0 || B->VhtCap[5] != 0;
    } else if (Id == 48 && L >= 8) {
      STATIC CONST UINT8 Oui[3] = { 0x00, 0x0F, 0xAC };
      UINT8 Pair = 2, Akm = 1;
      UINTN o = 6;
      UINT16 Np = (o + 2 <= L) ? *(CONST UINT16 *)(V + o) : 0;
      o += 2;
      for (UINTN i = 0; i < Np && o + 4 <= L; i++, o += 4) {
        if (CompareMem (V + o, Oui, 3) == 0 && V[o + 3] == 4) {
          Pair = 4;
        }
      }
      UINT16 Na = (o + 2 <= L) ? *(CONST UINT16 *)(V + o) : 0;
      o += 2;
      for (UINTN i = 0; i < Na && o + 4 <= L; i++, o += 4) {
        if (CompareMem (V + o, Oui, 3) == 0 && V[o + 3] == 2) {
          Akm = 2;
        }
      }
      UINT8 *R = B->Rsn;
      R[0] = 48; R[1] = 20; R[2] = 1; R[3] = 0;
      CopyMem (R + 4, V + 2, 4);
      R[8] = 1; R[9] = 0; CopyMem (R + 10, Oui, 3); R[13] = Pair;
      R[14] = 1; R[15] = 0; CopyMem (R + 16, Oui, 3); R[19] = Akm;
      R[20] = 0; R[21] = 0;
      B->RsnLen = 22;
    }
  }
}

STATIC
VOID
RateSets (CONST MW_BSS *B, UINT16 *Op, UINT16 *Basic)
{
  *Op = 0;
  *Basic = 0;
  for (UINTN i = 0; i < B->NRates; i++) {
    INTN Bit = RateBit (B->Rates[i]);
    *Op |= (UINT16)(1u << Bit);
    if (B->Rates[i] & 0x80) {
      *Basic |= (UINT16)(1u << Bit);
    }
  }
}

STATIC
INTN
WaitEvent (UINT8 Eid, UINTN TimeoutMs)
{
  for (UINTN t = 0; t < TimeoutMs; t += 10) {
    INTN N;
    while ((N = RxGet (1, mRx, sizeof (mRx), 0)) >= 0) {
      if (N > 32 && mRx[24] == Eid) {
        return N;
      }
    }
    MicroSecondDelay (10000);
  }
  return -1;
}

STATIC
INTN
WaitMgmt (CONST UINT8 *Bssid, UINT8 Fc, UINTN TimeoutMs, UINTN *Len)
{
  for (UINTN t = 0; t < TimeoutMs; t += 5) {
    for (UINTN r = 0; r < 2; r++) {
      INTN N;
      while ((N = RxGet (r, mRx, sizeof (mRx), 0)) >= 0) {
        for (UINTN o = 16; o + 30 <= (UINTN)N && o < 160; o += 2) {
          if ((mRx[o] == Fc || mRx[o] == 0xC0 || mRx[o] == 0xA0) && mRx[o + 1] == 0 &&
              CompareMem (mRx + o + 4, mOwnMac, 6) == 0 && CompareMem (mRx + o + 10, Bssid, 6) == 0) {
            if (mRx[o] != Fc) {
              DEBUG ((EFI_D_WARN, "wifi-probe:     %a from the AP, reason %u\n", mRx[o] == 0xC0 ? "deauth" : "disassoc",
                      *(UINT16 *)(mRx + o + 24)));
              return -1;
            }
            *Len = (UINTN)N - o;
            return (INTN)o;
          }
        }
      }
    }
    MicroSecondDelay (5000);
  }
  return -1;
}

STATIC
BOOLEAN
SendMgmt (UINT8 *Frame, UINTN Len)
{
  STATIC UINT8 Pkt[32 + 512];
  STATIC UINT8 Pid;
  if (Len > 512) {
    return FALSE;
  }
  UINT16 Sn = (mFrameSn++) & 0xFFF;
  *(UINT16 *)(Frame + 22) = (UINT16)(Sn << 4);
  ZeroMem (Pkt, 32);
  *(UINT32 *)(Pkt + 0) = 0x840E0000 | (UINT32)(32 + Len);
  *(UINT32 *)(Pkt + 4) = 0x0600CC00 | MW_WLAN_AP;
  *(UINT32 *)(Pkt + 8) = 0x803D0000 | ((Frame[0] >> 2) & 0x30) | (Frame[0] >> 4);
  *(UINT32 *)(Pkt + 12) = 0x8000F010 | ((UINT32)Sn << 16);
  Pid = (Pid % 100) + 1;
  *(UINT32 *)(Pkt + 20) = 0x200 | Pid;
  *(UINT32 *)(Pkt + 24) = 0x004B0000;
  CopyMem (Pkt + 32, Frame, Len);
  return TxSend (15, Pkt, 32 + Len);
}

STATIC
VOID
MgmtHeader (UINT8 *F, UINT8 Fc, CONST UINT8 *Bssid)
{
  ZeroMem (F, 24);
  F[0] = Fc;
  CopyMem (F + 4, Bssid, 6);
  CopyMem (F + 10, mOwnMac, 6);
  CopyMem (F + 16, Bssid, 6);
}

STATIC
VOID
StaRecord (CONST MW_BSS *B, UINT8 State, UINT16 Aid)
{
  STATIC UINT8 P[168];
  UINT16 Op, Basic;
  RateSets (B, &Op, &Basic);
  ZeroMem (P, sizeof (P));
  P[0] = 0;
  P[1] = 0x41;
  CopyMem (P + 2, B->Bssid, 6);
  *(UINT16 *)(P + 8) = Aid;
  *(UINT16 *)(P + 10) = State == 2 ? 10 : 0;
  P[12] = 0;
  P[13] = (B->Band == 2 ? 0x08 : 0x03) | (MW_HT (B) ? 0x10 : 0);
  *(UINT16 *)(P + 14) = Op;
  *(UINT16 *)(P + 16) = Basic;
  P[18] = MW_HT (B) ? 1 : 0;
  if (MW_HT (B)) {
    P[21] = B->HtMcs[0];
    P[24] = B->HtMcs[0];
    *(UINT16 *)(P + 40) = (UINT16)(B->HtCap & (BIT2 | BIT3 | BIT5));
    P[48] = B->HtAmpdu;
    P[76] = (mWifiOff & 4) ? 0 : 1;
    P[77] = (mWifiOff & 2) ? 0 : 1;
    if (MW_VHT (B)) {
      UINTN Nss = 1;
      while (Nss < 4 && ((B->VhtCap[4] >> (2 * Nss)) & 3) != 3) {
        Nss++;
      }
      P[13] |= 0x20;
      P[19] = 1;
      CopyMem (P + 24, B->HtMcs, 10);
      P[36] = 1;
      *(UINT16 *)(P + 40) = (UINT16)(B->HtCap & ~(BIT0 | BIT8));
      *(UINT32 *)(P + 56) = *(CONST UINT32 *)B->VhtCap & ~(UINT32)(BIT4 | BIT8);
      CopyMem (P + 60, B->VhtCap + 4, 8);
      P[69] = (UINT8)(2 | ((Nss - 1) << 4));
    }
  }
  P[20] = State;
  P[51] = State == 2;
  P[54] = MW_WLAN_AP;
  P[55] = 0xFF;
  P[68] = 3;
  *(UINT16 *)(P + 74) = B->Band == 2 ? 0x004B : 0x0000;
  P[88] = 0x10;
  P[92] = 0x40; P[93] = 0x40;
  P[128] = 1; P[129] = 1; P[133] = 0x20;
  WifiCmdNoWait (0x13, 1, P, sizeof (P));
}

STATIC
VOID
BssInfo (CONST MW_BSS *B, BOOLEAN Connected)
{
  STATIC UINT8 P[116];
  UINT16 Op, Basic;
  RateSets (B, &Op, &Basic);
  ZeroMem (P, sizeof (P));
  P[0] = 0;
  P[1] = Connected ? 0 : 1;
  P[2] = 0;
  if (Connected) {
    P[3] = B->SsidLen;
    CopyMem (P + 4, B->Ssid, B->SsidLen);
    CopyMem (P + 36, B->Bssid, 6);
    P[42] = MW_HT (B) ? 1 : 0;
    *(UINT16 *)(P + 44) = Op;
    *(UINT16 *)(P + 46) = Basic;
    P[48] = 0;
    *(UINT16 *)(P + 50) = B->Band == 2 ? 0x004B : 0x0000;
    P[52] = B->Band == 2 ? 3 : 1;
    P[53] = B->RsnLen ? (B->Rsn[19] == 2 ? 7 : 6) : 0;
    P[54] = B->RsnLen ? (B->Rsn[13] == 4 ? 6 : 4) : 1;
    P[55] = (B->Band == 2 ? 0x08 : 0x03) | (MW_HT (B) ? 0x10 : 0);
    P[58] = MW_BMC_WLAN;
    UINT8 *Rlm = P + 68;
    Rlm[1] = B->Band;
    Rlm[2] = B->Channel;
    if (MW_HT (B)) {
      Rlm[5] = B->HtOp[2] & 0x03;
      *(UINT16 *)(Rlm + 8) = *(CONST UINT16 *)(B->HtOp + 4);
      *(UINT16 *)(Rlm + 10) = *(CONST UINT16 *)(B->HtOp + 2);
      Rlm[12] = B->HtOp[1] & ~0x07;
    }
    if (MW_VHT (B)) {
      P[55] |= 0x20;
      Rlm[3] = B->HtOp[1] & 3;
      Rlm[6] = 1;
      Rlm[7] = 1;
      Rlm[12] = B->HtOp[1];
      Rlm[15] = 1;
      Rlm[16] = B->VhtOp[1];
      Rlm[17] = B->VhtOp[2];
      *(UINT16 *)(Rlm + 18) = Basic;
    }
    Rlm[13] = (B->Capability & BIT5) != 0;
    Rlm[14] = (B->Capability & BIT10) != 0 || B->Band == 2;
    Rlm[20] = 1;
    Rlm[21] = 1;
  } else {
    P[48] = 0xFE;
    P[53] = 7;
    P[54] = 6;
    P[58] = 0xFF;
    P[69] = 1; P[70] = 1;
  }
  P[90] = 4;
  P[93] = 1;
  WifiCmdNoWait (0x12, 1, P, sizeof (P));
}

STATIC
VOID
ChPrivilege (CONST MW_BSS *B, BOOLEAN Abort)
{
  UINT8 P[24];
  ZeroMem (P, sizeof (P));
  P[0] = 0;
  P[1] = mChToken;
  P[2] = Abort ? 1 : 0;
  if (!Abort) {
    P[3] = B->Channel;
    P[5] = B->Band;
    P[9] = 0;
    if (MW_VHT (B)) {
      P[4] = B->HtOp[1] & 3;
      P[6] = 1;
      P[7] = B->VhtOp[1];
      P[8] = B->VhtOp[2];
    }
  }
  P[10] = 4;
  *(UINT32 *)(P + 12) = Abort ? 0 : 4000;
  WifiCmdNoWait (0x1C, 1, P, sizeof (P));
}

STATIC BOOLEAN mPairwiseKeySet;
STATIC BOOLEAN mTxNoWait;

STATIC MW_MAYBE_UNUSED
BOOLEAN
TxDataRoom (VOID)
{
  UINT32 Didx = R (WF (0x430c));
  return mTokFreeN > TOKEN_N - 192 && ((mTxIdx[0] + DATA_RING_N - Didx) % DATA_RING_N) < DATA_RING_N - 2;
}

STATIC
BOOLEAN
TxData (CONST UINT8 *Eth, UINTN Len, UINT8 Pid)
{
  if (Len < 14 || Len > TOKEN_BUF_SZ - 64 || mTokFreeN == 0) {
    return FALSE;
  }
  UINT32 Idx = mTxIdx[0];
  UINT16 Token = mTokFree[--mTokFreeN];
  mTokBusy[Token] = 1;
  UINT8 *Buf = mTokBuf + (UINTN)Token * TOKEN_BUF_SZ;
  ZeroMem (Buf, 64);
  *(UINT32 *)(Buf + 0) = 0x05880000 | (UINT32)(32 + Len);
  *(UINT32 *)(Buf + 4) = 0x04009000 | MW_WLAN_AP;
  BOOLEAN Eapol = Eth[12] == 0x88 && Eth[13] == 0x8E;
  *(UINT32 *)(Buf + 12) = 0x0000F000 | ((mPairwiseKeySet && !Eapol) ? BIT1 : 0);
  if (Pid != 0) {
    *(UINT32 *)(Buf + 20) = 0x200 | Pid;
  }
  *(UINT16 *)(Buf + 32) = (UINT16)(0x8000 | Token);
  *(UINT32 *)(Buf + 40) = DmaPa (Buf + 64);
  *(UINT16 *)(Buf + 44) = (UINT16)(0x8000 | Len);
  CopyMem (Buf + 64, Eth, Len);
  WriteBackDataCacheRange (Buf, 64 + Len);
  mTxD[0][Idx].Ptr0 = DmaPa (Buf);
  mTxD[0][Idx].Ctl = (64u << 16) | BIT30;
  mTxD[0][Idx].Ptr1 = 0;
  mTxD[0][Idx].Ext = 0;
  WriteBackDataCacheRange (&mTxD[0][Idx], sizeof (WFDMA_DESC));
  mTxIdx[0] = (Idx + 1) % DATA_RING_N;
  WfW (0x4308, mTxIdx[0]);
  if (mTxNoWait) {
    return TRUE;
  }
  for (UINTN t = 0; t < 100000; t++) {
    if (R (WF (0x430c)) == mTxIdx[0]) {
      return TRUE;
    }
    MicroSecondDelay (1);
  }
  DEBUG ((EFI_D_ERROR, "wifi-probe:   TX0 stuck: cidx %u didx %u\n", mTxIdx[0], R (WF (0x430c))));
  return FALSE;
}

STATIC
VOID
WmmParams (CONST MW_BSS *B)
{
  UINT8 P[44];
  if (!B->WmmParam || (mWifiOff & 32)) {
    return;
  }
  ZeroMem (P, sizeof (P));
  for (UINTN i = 0; i < 4; i++) {
    CONST UINT8 *A = B->WmmAc + 4 * i;
    UINT16 *Q = (UINT16 *)(P + 10 * i);
    Q[0] = (UINT16)((1u << (A[1] & 15)) - 1);
    Q[1] = (UINT16)((1u << (A[1] >> 4)) - 1);
    Q[2] = *(CONST UINT16 *)(A + 2);
    Q[3] = A[0] & 15;
  }
  WifiCmdNoWait (0x1D, 1, P, sizeof (P));
}

STATIC MW_MAYBE_UNUSED
VOID
LinkQuery (CONST UINT8 *Bssid)
{
  UINT8 P[28];
  ZeroMem (P, sizeof (P));
  P[2] = 1;
  CopyMem (P + 4, Bssid, 6);
  WifiCmdNoWait (0x81, 0, NULL, 0);
  WifiCmdNoWait (0x85, 0, P, sizeof (P));
}

STATIC
BOOLEAN
WifiConnect (CONST MW_BSS *B, MW_ASSOC *Res)
{
  mPairwiseKeySet = FALSE;
  TokenReset ();
  STATIC UINT8 F[512];
  UINTN Len, L;
  INTN  o;

  ZeroMem (Res, sizeof (*Res));
  Res->Status = 0xFFFF;
  if (!mHaveMac) {
    DEBUG ((EFI_D_ERROR, "wifi-probe:   connect: own MAC unknown (no init script)\n"));
    return FALSE;
  }
  mHtLink = MW_HT (B);
  DEBUG ((EFI_D_WARN, "wifi-probe: 14 connect: ch %u band %u, ssid length %u, %a, %u rates, %a\n", B->Channel, B->Band,
          B->SsidLen, B->RsnLen ? "RSN" : "open", B->NRates, MW_VHT (B) ? "VHT 80 MHz" : MW_HT (B) ? "HT" : "legacy"));
  UINT8 Act[12] = { 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, MW_BMC_WLAN, 0 };
  WifiCmdNoWait (0x11, 1, Act, sizeof (Act));
  Act[1] = 1;
  CopyMem (Act + 4, mOwnMac, 6);
  WifiCmdNoWait (0x11, 1, Act, sizeof (Act));
  BssInfo (B, FALSE);
  DrainEvents (20000, TRUE);

  mChToken = (UINT8)((mChToken % 200) + 1);
  ChPrivilege (B, FALSE);
  INTN N = WaitEvent (0x10, 2000);
  if (N < 0 || mRx[32 + 1] != mChToken || mRx[32 + 2] != 0) {
    DEBUG ((EFI_D_ERROR, "wifi-probe:   no channel grant (%d, token %u status %u)\n", (INT32)N, N > 34 ? mRx[33] : 0,
            N > 34 ? mRx[34] : 0));
    return FALSE;
  }
  DEBUG ((EFI_D_WARN, "wifi-probe:   channel %u granted for %u ms\n", mRx[32 + 3], *(UINT32 *)(mRx + 32 + 12)));
  StaRecord (B, 0, 0);
  DrainEvents (5000, TRUE);

  for (UINTN Try = 0; ; Try++) {
    MgmtHeader (F, 0xB0, B->Bssid);
    F[24] = 0; F[25] = 0;
    F[26] = 1; F[27] = 0;
    F[28] = 0; F[29] = 0;
    SendMgmt (F, 30);
    o = WaitMgmt (B->Bssid, 0xB0, 300, &L);
    if (o >= 0) {
      break;
    }
    if (Try == 2) {
      DEBUG ((EFI_D_ERROR, "wifi-probe:   no auth response\n"));
      goto Fail;
    }
  }
  if (*(UINT16 *)(mRx + o + 28) != 0) {
    DEBUG ((EFI_D_ERROR, "wifi-probe:   auth refused, status %u\n", *(UINT16 *)(mRx + o + 28)));
    goto Fail;
  }
  DEBUG ((EFI_D_WARN, "wifi-probe:   authenticated\n"));

  MgmtHeader (F, 0x00, B->Bssid);
  *(UINT16 *)(F + 24) = (UINT16)((B->Capability & (BIT0 | BIT4 | BIT5 | BIT10)) | BIT0);
  *(UINT16 *)(F + 26) = 10;
  Len = 28;
  F[Len++] = 0;
  F[Len++] = B->SsidLen;
  CopyMem (F + Len, B->Ssid, B->SsidLen);
  Len += B->SsidLen;
  UINTN NSup = MIN (B->NRates, 8);
  F[Len++] = 1;
  F[Len++] = (UINT8)NSup;
  CopyMem (F + Len, B->Rates, NSup);
  Len += NSup;
  if (B->NRates > NSup) {
    F[Len++] = 50;
    F[Len++] = (UINT8)(B->NRates - NSup);
    CopyMem (F + Len, B->Rates + NSup, B->NRates - NSup);
    Len += B->NRates - NSup;
  }
  CopyMem (F + Len, B->Rsn, B->RsnLen);
  Len += B->RsnLen;
  if (MW_HT (B)) {
    STATIC CONST UINT8 HtCapIe[28] = { 45, 26, 0x2C, 0x01, 0x17, 0xFF };
    CopyMem (F + Len, HtCapIe, sizeof (HtCapIe));
    if (MW_VHT (B)) {
      F[Len + 2] = 0x6E;
      STATIC CONST UINT8 VhtCapIe[14] = { 191, 12, 0x20, 0x01, 0x80, 0x03, 0xFE, 0xFF, 0x00, 0x00, 0xFE, 0xFF, 0x00, 0x00 };
      Len += sizeof (HtCapIe);
      CopyMem (F + Len, VhtCapIe, sizeof (VhtCapIe));
      Len += sizeof (VhtCapIe);
    } else {
      Len += sizeof (HtCapIe);
    }
    STATIC CONST UINT8 WmmIe[9] = { 221, 7, 0x00, 0x50, 0xF2, 0x02, 0x00, 0x01, 0x00 };
    CopyMem (F + Len, WmmIe, sizeof (WmmIe));
    Len += sizeof (WmmIe);
  }
  for (UINTN Try = 0; ; Try++) {
    SendMgmt (F, Len);
    o = WaitMgmt (B->Bssid, 0x10, 500, &L);
    if (o >= 0) {
      break;
    }
    if (Try == 2) {
      DEBUG ((EFI_D_ERROR, "wifi-probe:   no association response\n"));
      goto Fail;
    }
  }
  CopyMem (Res->Req, F, Len);
  Res->ReqLen = Len;
  Res->RespLen = MIN (L, sizeof (Res->Resp));
  CopyMem (Res->Resp, mRx + o, Res->RespLen);
  Res->Status = *(UINT16 *)(mRx + o + 26);
  Res->Aid = *(UINT16 *)(mRx + o + 28) & 0x3FFF;
  if (Res->Status != 0) {
    DEBUG ((EFI_D_ERROR, "wifi-probe:   association refused, status %u\n", Res->Status));
    goto Fail;
  }
  DEBUG ((EFI_D_WARN, "wifi-probe:   associated, AID %u\n", Res->Aid));

  BssInfo (B, TRUE);
  StaRecord (B, 2, Res->Aid);
  N = WaitEvent (0x0C, 500);
  DEBUG ((EFI_D_WARN, "wifi-probe:   STA record %a\n", N >= 0 ? "activated" : "not confirmed"));
  UINT8 Pm[12] = { 0 };
  Pm[1] = B->Dtim;
  *(UINT16 *)(Pm + 2) = Res->Aid;
  *(UINT16 *)(Pm + 4) = B->BeaconInterval;
  WifiCmdNoWait (0x16, 1, Pm, sizeof (Pm));
  UINT8 Ps[4] = { 0, 0, 0, 0 };
  WifiCmdNoWait (0x05, 1, Ps, sizeof (Ps));
  WmmParams (B);
  ChPrivilege (B, TRUE);
  return TRUE;

Fail:
  ChPrivilege (B, TRUE);
  return FALSE;
}

VOID
WifiSetKey (CONST UINT8 *Peer, BOOLEAN Pairwise, UINT8 KeyId, UINT8 Alg, CONST UINT8 *Key, UINT8 KeyLen,
            CONST UINT8 *Rsc)
{
  STATIC UINT8 P[64];
  if (KeyLen > 32) {
    return;
  }
  ZeroMem (P, sizeof (P));
  P[0] = 1;
  P[1] = Pairwise ? 1 : 0;
  P[2] = Pairwise ? 1 : 0;
  CopyMem (P + 4, Peer, 6);
  P[10] = 0;
  P[11] = Alg;
  P[12] = KeyId;
  P[13] = KeyLen;
  P[14] = Pairwise ? MW_WLAN_AP : MW_BMC_WLAN;
  CopyMem (P + 16, Key, KeyLen);
  if (Rsc != NULL) {
    CopyMem (P + 48, Rsc, 6);
  }
  WifiCmdNoWait (0x07, 1, P, sizeof (P));
  ZeroMem (P, sizeof (P));
  if (Pairwise) {
    mPairwiseKeySet = TRUE;
  }
  DEBUG ((EFI_D_WARN, "wifi-probe:   %a key set (id %u, alg %u, %u bytes)\n", Pairwise ? "pairwise" : "group", KeyId, Alg,
          KeyLen));
}

STATIC
VOID
WifiDisconnect (CONST UINT8 *Bssid)
{
  STATIC UINT8 F[26];
  mPairwiseKeySet = FALSE;
  MgmtHeader (F, 0xC0, Bssid);
  F[24] = 3;
  F[25] = 0;
  SendMgmt (F, sizeof (F));
  MicroSecondDelay (10000);
  UINT8 Rm[4] = { 0, 0, 0, 0 };
  WifiCmdNoWait (0x14, 1, Rm, sizeof (Rm));
  MW_BSS None;
  ZeroMem (&None, sizeof (None));
  BssInfo (&None, FALSE);
  UINT8 Ab[4] = { 0, 0, 0, 0 };
  WifiCmdNoWait (0x17, 1, Ab, sizeof (Ab));
  DrainEvents (20000, TRUE);
  DEBUG ((EFI_D_WARN, "wifi-probe:   disconnected\n"));
}

typedef VOID (*MW_RX_CB) (VOID *Ctx, CONST UINT8 *Eth, UINTN Len);

#ifdef MW_REORDER
#define RO_WIN  64
#define RO_BUFS 256
#define RO_NONE 0xFFFF
typedef struct { UINT16 Len, Next; UINT8 Data[1600]; } RO_BUF;
typedef struct { BOOLEAN On; UINT16 Head, Old; UINT32 Held; UINT64 Since; UINT16 Slot[RO_WIN]; UINT32 Sum[256]; } RO_TID;
STATIC RO_BUF mRoBuf[RO_BUFS];
STATIC UINT16 mRoFree[RO_BUFS];
STATIC UINT32 mRoFreeN;
STATIC RO_TID mRo[8];
STATIC UINT32 mRoHeld, mRoLate, mRoSkip, mRoDup;

STATIC
VOID
RoReset (VOID)
{
  for (UINT32 i = 0; i < RO_BUFS; i++) {
    mRoFree[i] = (UINT16)i;
  }
  mRoFreeN = RO_BUFS;
  ZeroMem (mRo, sizeof (mRo));
  for (UINTN t = 0; t < 8; t++) {
    for (UINTN i = 0; i < RO_WIN; i++) {
      mRo[t].Slot[i] = RO_NONE;
    }
  }
}

STATIC
VOID
RoStep (RO_TID *T, MW_RX_CB Cb, VOID *Ctx)
{
  UINT16 *S = &T->Slot[T->Head % RO_WIN];
  while (*S != RO_NONE) {
    UINT16 B = *S;
    Cb (Ctx, mRoBuf[B].Data, mRoBuf[B].Len);
    *S = mRoBuf[B].Next;
    mRoFree[mRoFreeN++] = B;
    T->Held--;
  }
  T->Head = (UINT16)((T->Head + 1) & 0xFFF);
}

STATIC
VOID
RoRun (RO_TID *T, MW_RX_CB Cb, VOID *Ctx)
{
  while (T->Held != 0 && T->Slot[T->Head % RO_WIN] != RO_NONE) {
    RoStep (T, Cb, Ctx);
  }
  T->Since = MW_NOW_MS ();
}

STATIC
VOID
RoSkip (RO_TID *T, MW_RX_CB Cb, VOID *Ctx)
{
  mRoSkip++;
  while (T->Held != 0 && T->Slot[T->Head % RO_WIN] == RO_NONE) {
    T->Head = (UINT16)((T->Head + 1) & 0xFFF);
  }
  RoRun (T, Cb, Ctx);
}

STATIC
VOID
RoSession (UINTN Tid, BOOLEAN On, UINT16 Ssn, MW_RX_CB Cb, VOID *Ctx)
{
  if (Tid >= 8 || mRoFreeN + mRo[Tid].Held > RO_BUFS) {
    return;
  }
  while (mRo[Tid].Held != 0) {
    RoStep (&mRo[Tid], Cb, Ctx);
  }
  mRo[Tid].On = On && !(mWifiOff & 16);
  mRo[Tid].Head = Ssn & 0xFFF;
  mRo[Tid].Old = 0;
}

STATIC
VOID
RoFrame (UINTN Tid, UINT16 Sc, CONST UINT8 *Eth, UINTN Len, MW_RX_CB Cb, VOID *Ctx)
{
  RO_TID *T = &mRo[Tid & 7];
  UINT16 D = (UINT16)((Sc - T->Head) & 0xFFF);
  if (!T->On || Len > sizeof (mRoBuf[0].Data)) {
    Cb (Ctx, Eth, Len);
    return;
  }
  UINT32 Sum = (UINT32)Len + ((UINT32)Sc << 16);
  for (UINTN i = 12; i + 1 < Len && i < 76; i += 2) {
    Sum = (Sum ^ (Eth[i] | ((UINT32)Eth[i + 1] << 8))) * 16777619u;
  }
  if (T->Sum[Sc & 255] == Sum) {
    mRoDup++;
    return;
  }
  T->Sum[Sc & 255] = Sum;
  if (D >= 0x800) {
    Cb (Ctx, Eth, Len);
    if (D != 0xFFF) {
      mRoLate++;
      if (++T->Old >= 64) {
        while (T->Held != 0) {
          RoStep (T, Cb, Ctx);
        }
        T->Head = (UINT16)((Sc + 1) & 0xFFF);
        T->Old = 0;
      }
    }
    return;
  }
  T->Old = 0;
  if (D >= RO_WIN) {
    UINT16 New = (UINT16)((Sc - RO_WIN + 1) & 0xFFF);
    while (T->Held != 0 && T->Head != New) {
      RoStep (T, Cb, Ctx);
    }
    T->Head = New;
    RoRun (T, Cb, Ctx);
    D = (UINT16)((Sc - T->Head) & 0xFFF);
  }
  if (D != 0 && mRoFreeN == 0) {
    RoSkip (T, Cb, Ctx);
    D = (UINT16)((Sc - T->Head) & 0xFFF);
  }
  if (D == 0 || D >= RO_WIN || mRoFreeN == 0) {
    Cb (Ctx, Eth, Len);
    if (D == 0) {
      RoStep (T, Cb, Ctx);
      RoRun (T, Cb, Ctx);
    }
    return;
  }
  UINT16 B = mRoFree[--mRoFreeN], *S = &T->Slot[Sc % RO_WIN];
  mRoBuf[B].Len = (UINT16)Len;
  mRoBuf[B].Next = RO_NONE;
  CopyMem (mRoBuf[B].Data, Eth, Len);
  while (*S != RO_NONE) {
    S = &mRoBuf[*S].Next;
  }
  *S = B;
  if (T->Held++ == 0) {
    T->Since = MW_NOW_MS ();
  }
  mRoHeld++;
}

STATIC
VOID
RoTimeout (MW_RX_CB Cb, VOID *Ctx)
{
  for (UINTN t = 0; t < 8; t++) {
    if (mRo[t].Held != 0 && MW_NOW_MS () - mRo[t].Since > 50) {
      RoSkip (&mRo[t], Cb, Ctx);
    }
  }
}
#endif

STATIC MW_SCAN_CB    mScanCb;
STATIC VOID         *mScanCtx;
STATIC volatile BOOLEAN mScanDone;
STATIC UINT32 mRxTypes[2][8];
STATIC volatile UINT8 mTxStatusPid;
STATIC UINTN mRxTrace;
STATIC UINT32 mRxBig, mRxOdd, mRxAmsdu, mRxSeqBack, mRxSeqGap, mRxSeqNone;
STATIC UINT32 mTrEvents, mTrBig, mTrFree, mTrMgmt;
STATIC UINT16 mRxSeqLast[16];

STATIC
VOID
RxHex (CONST CHAR8 *What, CONST UINT8 *P, UINTN N)
{
  STATIC CONST CHAR8 H[] = "0123456789abcdef";
  CHAR8 S[2 * 72 + 1];
  UINTN n = MIN (N, 72);
  for (UINTN i = 0; i < n; i++) {
    S[2 * i] = H[P[i] >> 4];
    S[2 * i + 1] = H[P[i] & 15];
  }
  S[2 * n] = 0;
  DEBUG ((EFI_D_WARN, "wifi-probe:   %a (%u) %a\n", What, (UINT32)N, S));
}

STATIC
VOID
RxAmsdu (UINT8 *P, UINTN Len, MW_RX_CB DataCb, VOID *Ctx)
{
  UINTN o = 0;
  mRxAmsdu++;
  while (o + 14 + 8 <= Len) {
    UINTN L = ((UINTN)P[o + 12] << 8) | P[o + 13];
    if (L < 8 || o + 14 + L > Len) {
      break;
    }
    if (P[o + 14] == 0xAA && P[o + 15] == 0xAA && P[o + 16] == 0x03) {
      UINT8 Addr[12];
      CopyMem (Addr, P + o, 12);
      CopyMem (P + o + 8, Addr, 12);
      DataCb (Ctx, P + o + 8, L + 6);
    }
    o += (14 + L + 3) & ~(UINTN)3;
  }
}

UINTN
RxPoll (CONST UINT8 *Bssid, MW_RX_CB DataCb, VOID *Ctx, BOOLEAN *Lost)
{
  UINTN Count = 0;
  for (UINTN r = 0; r < 2; r++) {
    INTN  N;
    UINTN Budget = 0;
    while (Budget < 64 && (N = RxGet (r, mRx, sizeof (mRx), 0)) >= 0) {
      Budget++;
      Count++;
      if (N < 24) {
        continue;
      }
      UINT32 Dw0 = *(UINT32 *)mRx;
      UINT8  HdrInfo = mRx[6];
      mRxTypes[r][Dw0 >> 29]++;
      UINT32 Vld = (Dw0 >> 25) & 0xF;
      UINTN  H = 20 + ((Vld & 8) ? 16 : 0) + ((Vld & 1) ? 16 : 0) + ((Vld & 2) ? 8 : 0) + ((Vld & 4) ? 24 : 0);
      UINTN  RxLen = MIN ((UINTN)N, (UINTN)(Dw0 & 0xFFFF));
      if ((Dw0 >> 29) == 7 && N >= 36 && mRx[24] == 0x0F && mRx[32] >= 0x10) {
        DEBUG ((EFI_D_WARN, "wifi-probe:   TX status pid %u: %a (%u)\n", mRx[32], mRx[33] == 0 ? "acked" : "FAILED", mRx[33]));
        mTxStatusPid = mRx[32];
        if (mRx[33] != 0 && mHtLink && !mHtOff) {
          mHtOff = TRUE;
          DEBUG ((EFI_D_ERROR, "wifi-probe:   handshake frame failed on an HT link: legacy rates from the next connect\n"));
        }
      }
      if ((Dw0 >> 29) == 7 && Bssid != NULL && mTrEvents < 60) {
        mTrEvents++;
        RxHex ("event", mRx + 20, MIN ((UINTN)N - 20, 40));
      }
      if ((Dw0 >> 29) == 6 && Bssid != NULL && mTrFree < 40) {
        mTrFree++;
        RxHex ("TX free", mRx, MIN ((UINTN)N, 72));
      }
      if ((Dw0 >> 29) == 7 && N >= 36 && mRx[24] == 0x02) {
        DEBUG ((EFI_D_WARN, "wifi-probe:   link: %d dBm, sending at %u Mbit/s\n", (INT32)(INT8)mRx[32], *(UINT16 *)(mRx + 34) / 2));
      }
      if ((Dw0 >> 29) == 7 && N >= 176 && mRx[24] == 0x21) {
        RxHex ("station a", mRx + 48, 64);
        RxHex ("station b", mRx + 112, 64);
      }
      if (mScanCb != NULL && (Dw0 >> 29) != 6 && (r == 1 || (HdrInfo & 0x80) == 0)) {
        if ((Dw0 >> 29) != 7) {
          ScanFrame (mRx, (UINTN)N, mScanCb, mScanCtx);
        } else if (mRx[24] == 0x0D) {
          mScanDone = TRUE;
        }
      }
#ifdef MW_REORDER
      if ((Dw0 >> 29) == 7 && N >= 40 && mRx[24] == 0x0A) {
        UINT16 Ba = *(UINT16 *)(mRx + 34);
        RoSession ((Ba >> 2) & 15, TRUE, (UINT16)(*(UINT16 *)(mRx + 38) >> 4), DataCb, Ctx);
      }
#endif
      if ((Dw0 >> 29) != 2) {
        continue;
      }
      if (HdrInfo & 0x40) {
        H += 2;
      }
      if (r == 1 && Bssid != NULL && H + 26 <= RxLen && mRx[H] == 0xD0 && mTrMgmt < 40) {
        mTrMgmt++;
        RxHex ("action", mRx + H + 24, RxLen - H - 24);
      }
      if (r == 0 && (Vld & 8) != 0) {
        UINT16 Sc = (UINT16)(*(UINT16 *)(mRx + 28) >> 4), Qc = *(UINT16 *)(mRx + 30);
        if ((mRx[20] & 0x88) == 0x88) {
          UINT16 D = (UINT16)((Sc - mRxSeqLast[Qc & 15]) & 0xFFF);
          if (D > 1 && D < 0x800) {
            mRxSeqGap++;
          } else if (D >= 0x800) {
            mRxSeqBack++;
          }
          if (D < 0x800) {
            mRxSeqLast[Qc & 15] = Sc;
          }
        }
      } else if (r == 0) {
        mRxSeqNone++;
      }
      if (r == 0 && RxLen > H + 1514) {
        mRxBig++;
        if (mTrBig < 12) {
          mTrBig++;
          RxHex ("big frame: descriptor", mRx, H);
          RxHex ("big frame: data", mRx + H, RxLen - H);
        }
      }
      if ((HdrInfo & 0x80) != 0 && H + 14 <= RxLen) {
#ifdef MW_REORDER
        if (r == 0 && (Vld & 8) != 0 && (mRx[20] & 0x88) == 0x88 && (mRx[H] & 1) == 0 && (mRx[30] & 15) < 8) {
          RoFrame (mRx[30] & 15, (UINT16)(*(UINT16 *)(mRx + 28) >> 4), mRx + H, RxLen - H, DataCb, Ctx);
          continue;
        }
#endif
        DataCb (Ctx, mRx + H, RxLen - H);
        continue;
      }
      UINT8 Fc0 = (H + 24 <= RxLen) ? mRx[H] : 0;
      UINT8 Fc1 = (H + 24 <= RxLen) ? mRx[H + 1] : 0;
      BOOLEAN FromAp = Bssid != NULL && H + 24 <= RxLen && CompareMem (mRx + H + 10, Bssid, 6) == 0;
      if (FromAp && mRxTrace != 0 && Fc0 != 0x80) {
        mRxTrace--;
        DEBUG ((EFI_D_WARN, "wifi-probe:   RX from AP not translated: fc %02x%02x len %u hdrinfo %02x\n", Fc0, Fc1,
                (UINT32)(RxLen - H), HdrInfo));
      }
      if (FromAp && (Fc0 & 0x0C) == 0x08 && (Fc1 & 0x03) == 0x02 && (Fc1 & 0x40) == 0) {
        UINTN Hdr = 24 + ((Fc0 & 0x80) ? 2 : 0) + (((Fc0 & 0x80) && (Fc1 & 0x80)) ? 4 : 0);
        UINTN P = H + Hdr;
        if ((Fc0 & 0x80) != 0 && (mRx[H + 24] & 0x80) != 0) {
          RxAmsdu (mRx + P, RxLen > P ? RxLen - P : 0, DataCb, Ctx);
          continue;
        }
        if (P + 8 <= RxLen && mRx[P] == 0xAA && mRx[P + 1] == 0xAA && mRx[P + 2] == 0x03) {
          UINT8 Addr[12];
          CopyMem (Addr, mRx + H + 4, 6);
          CopyMem (Addr + 6, mRx + H + 16, 6);
          UINTN E = P + 8 - 14;
          CopyMem (mRx + E, Addr, 12);
          DataCb (Ctx, mRx + E, RxLen - E);
        } else {
          mRxOdd++;
        }
        continue;
      }
      if (Bssid != NULL && H + 26 <= RxLen && (mRx[H] == 0xC0 || mRx[H] == 0xA0) &&
                 CompareMem (mRx + H + 10, Bssid, 6) == 0 && CompareMem (mRx + H + 4, mOwnMac, 6) == 0) {
        DEBUG ((EFI_D_WARN, "wifi-probe:   %a from the AP, reason %u\n", mRx[H] == 0xC0 ? "deauth" : "disassoc",
                *(UINT16 *)(mRx + H + 24)));
        *Lost = TRUE;
      }
    }
  }
#ifdef MW_REORDER
  RoTimeout (DataCb, Ctx);
#endif
  return Count;
}

#define CONN_SRC 0x230500000ULL
STATIC MW_BSS mTestBss;
STATIC INT32  mTestRssi;
STATIC UINT8  mTestSsid[33];

STATIC
VOID
PickAp (VOID *Ctx, CONST UINT8 *Bssid, CONST UINT8 *Body, UINTN BodyLen, BOOLEAN Beacon, UINT8 Channel, INT32 Rssi)
{
  if (BodyLen < 14 || Body[12] != 0 || Body[13] != mTestSsid[0] || 14 + Body[13] > BodyLen ||
      CompareMem (Body + 14, mTestSsid + 1, mTestSsid[0]) != 0 || Channel == 0) {
    return;
  }
  BOOLEAN Better = mTestBss.Channel == 0 || (Channel > 14 && mTestBss.Channel <= 14) ||
                   ((Channel > 14) == (mTestBss.Channel > 14) && Rssi > mTestRssi);
  if (Better) {
    BssFromBeacon (&mTestBss, Bssid, Body, BodyLen, Channel);
    mTestRssi = Rssi;
  }
}

STATIC
VOID
ConnectTest (VOID)
{
  STATIC MW_ASSOC Res;
  UINT8 *S = PHYS (CONN_SRC);
  if (S == NULL || CompareMem (S, "MWWFCONN", 8) != 0 || S[8] == 0 || S[8] > 32) {
    return;
  }
  CopyMem (mTestSsid, S + 8, S[8] + 1);
  ZeroMem (&mTestBss, sizeof (mTestBss));
  WifiScan (PickAp, NULL);
  if (mTestBss.Channel == 0) {
    DEBUG ((EFI_D_WARN, "wifi-probe: 14 connect test: AP not found\n"));
    return;
  }
  DEBUG ((EFI_D_WARN, "wifi-probe:   test AP on channel %u, %d dBm\n", mTestBss.Channel, mTestRssi));
  if (!WifiConnect (&mTestBss, &Res)) {
    return;
  }
  UINTN Keys = 0;
  BOOLEAN Sent = FALSE;
  for (UINTN t = 0; t < 500; t++) {
    for (UINTN r = 0; r < 2; r++) {
      INTN N;
      while ((N = RxGet (r, mRx, sizeof (mRx), 0)) >= 0) {
        if (r == 1 && N > 32 && mRx[24] == 0x0F) {
          LogBytes ("TX status event", mRx + 20, MIN ((UINTN)N - 20, 32));
          continue;
        }
        if (t < 400) {
          UINT32 Vld = (*(UINT32 *)mRx >> 25) & 0xF;
          UINTN  H = 20 + ((Vld & 8) ? 16 : 0) + ((Vld & 1) ? 16 : 0) + ((Vld & 2) ? 8 : 0) + ((Vld & 4) ? 24 : 0);
          if (r == 0 && H + 14 <= (UINTN)N) {
            DEBUG ((EFI_D_WARN, "wifi-probe:     %4u ms RX0 %u B dw1 %08x vld %x: %a ethertype %02x%02x\n", (UINT32)(t * 10),
                    (UINT32)N, *(UINT32 *)(mRx + 4), Vld, (mRx[H] & 1) ? "mcast" : "ucast", mRx[H + 12], mRx[H + 13]));
          } else if (r == 1 && N > 24 && (*(UINT32 *)mRx >> 29) == 7) {
            DEBUG ((EFI_D_WARN, "wifi-probe:     %4u ms RX1 event %02x len %u\n", (UINT32)(t * 10), mRx[24], (UINT32)N));
          } else {
            DEBUG ((EFI_D_WARN, "wifi-probe:     %4u ms RX%u %u B dw0 %08x dw1 %08x fc@%u %02x\n", (UINT32)(t * 10), (UINT32)r,
                    (UINT32)N, *(UINT32 *)mRx, *(UINT32 *)(mRx + 4), (UINT32)H, H < (UINTN)N ? mRx[H] : 0));
          }
        }
        for (UINTN o = 16; o + 8 <= (UINTN)N && o < 200; o++) {
          if (mRx[o] == 0x88 && mRx[o + 1] == 0x8E && (mRx[o + 2] == 1 || mRx[o + 2] == 2) && mRx[o + 3] == 3) {
            Keys++;
            DEBUG ((EFI_D_WARN, "wifi-probe:   EAPOL-Key %u on RX%u at %u ms (frame %u bytes, key info %02x%02x)\n",
                    (UINT32)Keys, (UINT32)r, (UINT32)(t * 10), (UINT32)N, mRx[o + 7], mRx[o + 8]));
            break;
          }
        }
      }
    }
    if (Keys != 0 && !Sent) {
      UINT8 Eth[18];
      CopyMem (Eth, mTestBss.Bssid, 6);
      CopyMem (Eth + 6, mOwnMac, 6);
      Eth[12] = 0x88; Eth[13] = 0x8E;
      Eth[14] = 1; Eth[15] = 1; Eth[16] = 0; Eth[17] = 0;
      Sent = TRUE;
      DEBUG ((EFI_D_WARN, "wifi-probe:   data TX test (EAPOL-Start): %a\n", TxData (Eth, sizeof (Eth), 7) ? "queued" : "failed"));
    }
    MicroSecondDelay (10000);
  }
  DEBUG ((EFI_D_WARN, "wifi-probe:   %u EAPOL-Key frames in 5 s\n", (UINT32)Keys));
  WifiDisconnect (mTestBss.Bssid);
}

STATIC
VOID
WifiOn (VOID)
{
  UINT8 *Fw = PHYS (RAMCODE_SRC);
  UINTN  Size = mPatchSize[3];

  DEBUG ((EFI_D_WARN, "wifi-probe: 11 Wi-Fi: WFDMA, RAM code download, FW start\n"));
  if (Size < 0x1000 || Size > SIZE_1MB) {
    DEBUG ((EFI_D_ERROR, "wifi-probe:   no WIFI_RAM_CODE (size %x)\n", (UINT32)Size));
    return;
  }
  UINT8 *Com = Fw + Size - 36;
  UINTN  NReg = Com[2];
  DEBUG ((EFI_D_WARN, "wifi-probe:   RAM code %u regions, version %.10a, built %.14a\n", (UINT32)NReg, Com + 7, Com + 17));
  if (NReg == 0 || NReg > 8 || !RingsAlloc ()) {
    return;
  }
  WfdmaSetup ();
  mSeq = 0;
  STATIC CONST UINT32 Acc0[] = { 0, 0x80021000, 0 }, Acc1[] = { 0, 0x80021004, 0 };
  if (!InitCmd (3, Acc0, sizeof (Acc0), FALSE, TRUE, "access reg 80021000") ||
      !InitCmd (3, Acc1, sizeof (Acc1), FALSE, TRUE, "access reg 80021004")) {
    return;
  }
  UINTN Off = 0;
  for (UINTN i = 0; i < NReg; i++) {
    UINT8 *E = Com - 40 * (NReg - i);
    UINT32 Addr = *(UINT32 *)(E + 16), Len = *(UINT32 *)(E + 20);
    UINT8  Feat = E[24];
    DEBUG ((EFI_D_WARN, "wifi-probe:   region %u: %08x len %x feature %02x\n", (UINT32)i, Addr, Len, Feat));
    if ((Feat & 0x80) != 0) {
      CopyMem (PHYS (CONN_EMI_BASE + (Addr & 0xFFFFFF)), Fw + Off, Len);
      WriteBackDataCacheRange (PHYS (CONN_EMI_BASE + (Addr & 0xFFFFFF)), Len);
    } else {
      UINT32 Cfg[3] = { Addr, Len, 0x8000000F };
      if (!InitCmd (1, Cfg, sizeof (Cfg), FALSE, TRUE, "download config")) {
        return;
      }
      for (UINT32 o = 0; o < Len; o += 2048) {
        if (!InitCmd (0, Fw + Off + o, MIN (2048, Len - o), TRUE, FALSE, "data")) {
          return;
        }
      }
    }
    Off += Len;
  }
  STATIC CONST UINT32 Start[] = { 1, 0x77000 };
  mSeq = 0x0D;
  if (!InitCmd (2, Start, sizeof (Start), FALSE, TRUE, "FW start")) {
    return;
  }
  for (UINTN i = 0; i < 10; i++) {
    INTN N = RxGet (1, mRx, sizeof (mRx), 100000);
    if (N >= 0) {
      LogBytes ("event", mRx, (UINTN)N);
    }
  }
  Show ("SW_SYNC0 (ready)", 0x180C1140);
  Show ("CONN COM_REG0   ", CONN_COM_REG0);
  if ((R (0x180C1140) & 0x6) != 0x6) {
    DEBUG ((EFI_D_ERROR, "wifi-probe:   Wi-Fi firmware not ready\n"));
    return;
  }
  DEBUG ((EFI_D_WARN, "wifi-probe:   Wi-Fi firmware ready\n"));
  mWifiUp = TRUE;
  WifiCmd (0x8A, 0, NULL, 0, "NIC capability v2");
  if (WifiInitScript () && !mNoScanTest) {
    ScanTest ();
    ConnectTest ();
  }
}

STATIC
VOID
Milestone2 (VOID)
{
  DEBUG ((EFI_D_WARN, "wifi-probe: 6 ROM patches into EMI\n"));
  if (!CopyPatches ()) {
    DEBUG ((EFI_D_ERROR, "wifi-probe:   patches missing, not starting the MCU\n"));
    return;
  }

  DEBUG ((EFI_D_WARN, "wifi-probe: 7 EMI hw mode, entry addresses, RC OSC, A-die, bus timeout\n"));
  MmioOr32 (CONN_ON_EMI_SLP, BIT0);
  MmioWrite32 (CONN_BT_ENTRY, 0xF0170000);
  MmioWrite32 (CONN_WF_ENTRY, 0xF02A0000);
  MmioWrite32 (0x180C1244, 0x02080706);
  MmioAnd32 (0x180C1248, ~(UINT32)BIT16);
  MmioWrite32 (0x180C124C, 0x02080706);
  MmioAnd32 (0x180C1250, ~(UINT32)BIT16);
  MmioWrite32 (0x180C1254, 0x02080706);
  MmioAnd32 (0x180C1258, ~(UINT32)BIT16);
  MmioWrite32 (0x180C125C, 0x02080706);
  MmioAnd32 (0x180C1260, ~(UINT32)BIT16);
  MmioOr32 (CONN_ON_RC_OSC0, 0x1010);
  MmioOr32 (CONN_ON_RC_OSC0, 0x2020);
  MmioOr32 (CONN_ON_RC_OSC0, 0x4040);
  MmioOr32 (CONN_ON_RC_OSC0, 0x8080);
  MmioAnd32 (CONN_ON_RC_OSC0, ~(UINT32)BIT8);
  Show ("CONN_ON RC_OSC0 ", CONN_ON_RC_OSC0);
  AdieId ();
  MmioOr32 (CONN_ON_RSV, BIT8);
  MmioWrite32 (CONN_BUSHANGCR, 0x90000002);
  Wm (CONN_TO_INFRA, 0x4, 0x6);

  DEBUG ((EFI_D_WARN, "wifi-probe: 8 CONNSYS CPU out of reset, wait for the idle loop\n"));
  Wm (RGU_VCORE_SWRST, 0x88000000, 0xFF000020);
  MmioOr32 (CONN_HIF_CFG_RSV, BIT7);
  UINT32 V = 0;
  UINTN  i;
  for (i = 0; i <= 40; i++) {
    V = R (CONN_COM_REG0);
    if (V == 0x1D1E) {
      break;
    }
    MicroSecondDelay (5000);
  }
  DEBUG ((EFI_D_WARN, "wifi-probe:   COM_REG0 %08x after %u x 5 ms: %a\n", V, (UINT32)i, V == 0x1D1E ? "MCU idle, OK" : "FAIL"));
  Show ("CONN DBG_CTL    ", CONN_DBG_CTL);
  for (i = 0; i < 5; i++) {
    Show ("HIF CPUPCR      ", CONN_CPUPCR);
    MicroSecondDelay (1000);
  }
  Show ("CONN FW_VER     ", CONN_FW_VER);
  if (V == 0x1D1E && WmtInit ()) {
    WifiOn ();
  }
}

STATIC
VOID
Probe (UINTN Mode)
{
  BOOLEAN Ok = TRUE;

  DumpAp ("as UEFI found it");
  if (ConnReadable ()) {
    DEBUG ((EFI_D_WARN, "wifi-probe: CONNSYS already on: chip id %08x\n", R (CONN_CHIPID)));
    ConnPowerOff (TRUE);
    MicroSecondDelay (10000);
    DumpAp ("after the first power off");
  }

  if (Mode == 2) {
    DEBUG ((EFI_D_WARN, "wifi-probe: 0 EMI remap (CONNSYS 0xF0000000 -> 0x7C000000), GPS, peri\n"));
    Wm (EMI_MAPPING, (UINT32)(CONN_EMI_BASE >> 16), 0xFFFFF);
    Wm (EMI_GPS_MAPPING, 0x1C000000 >> 16, 0xFFFFF);
    Wm (EMI_PERI_MAPPING, 0x10003000 >> 16, 0xFFFFF);
    Show ("EMI_MAPPING     ", EMI_MAPPING);
    AdieRails ();
  }

  DEBUG ((EFI_D_WARN, "wifi-probe: 1 pinmux (GPIO184-192 aux 1, TOP_SPI drive)\n"));
  Wm (GPIO_MODE23, 0x11111111, 0x77777777);
  Wm (GPIO_MODE24, 0x1, 0x7);
  Wm (IOCFG_RT_DRV0, 0x08000000, 0x38000000);
  MicroSecondDelay (150);

  DEBUG ((EFI_D_WARN, "wifi-probe: 2 CONNSYS CPU reset asserted, SPM register access on\n"));
  Wm (RGU_VCORE_SWRST, 0x88000020, 0xFF000020);
  Wm (SPM_POWERON_CFG, 0x0B160001, 0xFFFF0001);
  Show ("RGU VCORE_SWRST ", RGU_VCORE_SWRST);
  Show ("SPM POWERON_CFG ", SPM_POWERON_CFG);

  DEBUG ((EFI_D_WARN, "wifi-probe: 3 power domain\n"));
  MmioOr32 (SPM_CONN_PWR_CON, PWR_ON);
  Ok &= Poll ("pwr_ack        ", SPM_CONN_PWR_CON, 30, 1, 10, 500);
  MmioOr32 (SPM_CONN_PWR_CON, PWR_ON_S);
  Ok &= Poll ("pwr_ack_s      ", SPM_CONN_PWR_CON, 31, 1, 10, 500);
  MmioAnd32 (SPM_CONN_PWR_CON, ~(UINT32)PWR_CLK_DIS);
  MicroSecondDelay (1);
  MmioAnd32 (SPM_CONN_PWR_CON, ~(UINT32)PWR_ISO);
  Wm (RGU_VLP_SWRST, 0x88000000, 0xFF004000);
  MmioOr32 (SPM_CONN_PWR_CON, PWR_RST_B);
  MicroSecondDelay (5010);
  Show ("SPM CONN_PWR_CON", SPM_CONN_PWR_CON);
  Show ("RGU VLP_SWSYSRST", RGU_VLP_SWRST);

  DEBUG ((EFI_D_WARN, "wifi-probe: 4 bus protection off\n"));
  Ok &= ProtOff ("AHB Rx prot off", MCU_PROT_EN, MCU_PROT_RDY, 0);
  Ok &= ProtOff ("AXI Rx prot off", PROT_EN0, PROT_RDY0, 8);
  Ok &= ProtOff ("AXI Tx prot off", MCU_PROT_EN, MCU_PROT_RDY, 1);
  Ok &= ProtOff ("AHB Tx prot off", PROT_EN1, PROT_RDY1, 12);

  DumpAp ("after power on");
  if (!ConnReadable ()) {
    DEBUG ((EFI_D_ERROR, "wifi-probe: 5 CONNSYS not readable (steps ok=%u), skipping the chip id\n", Ok));
    ConnPowerOff (FALSE);
    DumpAp ("after power off");
    return;
  }

  DEBUG ((EFI_D_WARN, "wifi-probe: 5 chip id\n"));
  UINT32 Id = 0;
  for (UINTN i = 0; i < 11; i++) {
    Id = R (CONN_CHIPID);
    if (Id == 0x100C0000) {
      DEBUG ((EFI_D_WARN, "wifi-probe:   chip id %08x after %u tries: OK\n", Id, (UINT32)i));
      break;
    }
    MicroSecondDelay (20000);
  }
  if (Id != 0x100C0000) {
    DEBUG ((EFI_D_ERROR, "wifi-probe:   chip id %08x, expected 100c0000: FAIL\n", Id));
  }
  Show ("CONN config id  ", CONN_CONFIG);
  Show ("CONN HW_VER     ", CONN_HW_VER);
  Show ("CONN FW_VER     ", CONN_FW_VER);
  Show ("CONN COM_REG0   ", CONN_COM_REG0);
  Show ("HIF CFG_RSV     ", CONN_HIF_CFG_RSV);
  Show ("HIF CPUPCR      ", CONN_CPUPCR);
  Show ("CONN_ON RSV     ", CONN_ON_RSV);
  Show ("CONN_ON OSC_CTL ", CONN_ON_OSC_CTL);
  Show ("CONN_ON RC_OSC0 ", CONN_ON_RC_OSC0);

  if (Mode == 2 && Id == 0x100C0000) {
    Milestone2 ();
  }
  if (mKeepOn && mWifiUp) {
    DEBUG ((EFI_D_WARN, "wifi-probe: CONNSYS stays on\n"));
    return;
  }

  ConnPowerOff (TRUE);
  DumpAp ("after power off");
}

