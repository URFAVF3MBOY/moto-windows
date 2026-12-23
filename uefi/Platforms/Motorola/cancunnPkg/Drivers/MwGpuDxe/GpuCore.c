/** @file
  GpuCore.c - power and clock for the MT6855 GPU (Imagination PowerVR BXM-8-256, BVNC 35.3.408.101).

  Shared code: the includer defines GPU_R32 (pa), GPU_W32 (pa, v), GPU_STALL (us) and GPU_LOG ((fmt, ...)), and
  GPU_NO_PMIC when it must not use the PMIC (Windows: MwWifiCx drives the same PMIF channel; MwGpuDxe switches
  VGPU on at every boot instead).

  Android runs the GPU in "GPUEB mode": a small microcontroller (GPUEB, 0x13C00000) switches power and DVFS when
  pvrsrvkm asks over IPI. Nothing here talks to it. This file does the same steps the kernel's AP-mode path does
  (Motorola kernel-mtk drivers/gpu/mediatek/gpufreq/v2/gpufreq_mt6855.c __gpufreq_power_control), checked against
  the registers read live from Android while the GPU switched on and off:

    1. VGPU = MT6363 (SPMI SID 4) VBUCK5: EN 0x240 bit 5 (GPUEB flips it; 0xDF off / 0xFF on), VOSEL 0x251,
       0 V + 6.25 mV/step (0x5C = 575 mV, the 390 MHz OPP). VSRAM is MT6369 VSRAM_CORE, always on at 750 mV.
    2. AOC: SPM SOC_BUCK_ISO_CON 0x1C001F30 bit 9 (VGPU SRAM ISO) then bit 10 (latch) cleared, under SPM
       hardware semaphore M4 0x1C0016AC bit 0.
    3. MTCMOS: MFG0 (SPM PWR_CON 0x1C001EB8) is on from boot (ATF). MFG1 0x1C001EBC by the usual SPM sequence
       (PWR_ON, PWR_ON_2ND, status bits 31:30, CLK_DIS/ISO off, RST_B, SRAM_PDN bit 8 off with ack bit 12), then
       bus protection released in INFRACFG_AO 0x10001000 (clear regs 0xCA8 bits 0-3, 0xC68 bits 18-19; no ack).
       MFG2 0x1C001EC0 (the shader stacks) the same way without bus protection. Android leaves MFG2+ to the
       GPU's hardware power manager (HWAPM, MFG_TOP 0x13FBFC00); not used here.
    4. Clock: MFGPLL 0x13FA0008 (CON0 bit 0 enable, CON1 bit 31 change + posdiv 26:24 + pcw 21:0 with
       MHz = 26 * pcw / 2^14 >> posdiv, CON3 bit 0 power / bit 1 ISO), then MFG_RPC_AO_CLK_CFG 0x13F91034
       bit 5 (park) and bit 4 (core) to the PLL. Android: 0x40 idle, 0x70 running.
    5. GPU registers at 0x13000000 (1 MiB, IRQ GIC SPI 269 level high): ROGUE_CR_CORE_ID 0x18,
       Volcanic register map (Imagination DDK 1.15 hwdefs/volcanic/km/rgx_cr_defs_km.h): CORE_ID 0x20 (64-bit,
       B 63:48 V 47:32 N 31:16 C 15:0), IRQ_OS0_EVENT_STATUS 0xBD0 / CLEAR 0xBE0, SYS_BUS_SECURE 0xA100.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#define GPU_SPM           0x1C001000ULL
#define GPU_SPM_SEMA_M4   (GPU_SPM + 0x6AC)
#define GPU_SPM_BUCK_ISO  (GPU_SPM + 0xF30)
#define GPU_SPM_MFG0      (GPU_SPM + 0xEB8)
#define GPU_SPM_MFG1      (GPU_SPM + 0xEBC)
#define GPU_SPM_MFG2      (GPU_SPM + 0xEC0)
#define GPU_SPM_PWR_STA   (GPU_SPM + 0xF3C)

#define GPU_INFRA_AO      0x10001000ULL
#define GPU_MFGPLL        0x13FA0000ULL
#define GPU_MFG_RPC       0x13F90000ULL
#define GPU_CLK_CFG       (GPU_MFG_RPC + 0x1034)
#define GPU_RGX           0x13000000ULL

#define GPU_PWR_RST_B     (1u << 0)
#define GPU_PWR_ISO       (1u << 1)
#define GPU_PWR_ON        (1u << 2)
#define GPU_PWR_ON_2ND    (1u << 3)
#define GPU_PWR_CLK_DIS   (1u << 4)
#define GPU_SRAM_PDN      (1u << 8)
#define GPU_SRAM_ACK      (1u << 12)
#define GPU_PWR_STA       (3u << 30)

#define MT6363_BUCK_EN    0x240
#define MT6363_VBUCK5_EN  (1u << 5)
#define MT6363_VBUCK5_VOSEL 0x251
#define GPU_VOSEL_575MV   0x5C

#ifndef GPU_NO_PMIC
#define GPU_PMIF_ACC      0x1C8048C0ULL
#define GPU_PMIF_WDATA    0x1C8048C4ULL
#define GPU_PMIF_RDATA    0x1C8048D4ULL
#define GPU_PMIF_VLD      0x1C8048E4ULL
#define GPU_PMIF_STA      0x1C8048E8ULL
#define GPU_PMIC_SID      4u

STATIC
BOOLEAN
GpuPmifWait (UINT32 State)
{
  for (UINT32 i = 0; i < 10000; i++) {
    if (((GPU_R32 (GPU_PMIF_STA) >> 1) & 7) == State) {
      return TRUE;
    }
    GPU_STALL (1);
  }
  GPU_LOG (("MwGpu: PMIF timeout (sta %08x, want %u)\n", GPU_R32 (GPU_PMIF_STA), State));
  return FALSE;
}

STATIC
INT32
GpuPmicRead (UINT32 Addr)
{
  if (!GpuPmifWait (0)) {
    return -1;
  }
  GPU_W32 (GPU_PMIF_ACC, (3u << 30) | (GPU_PMIC_SID << 24) | Addr);
  if (!GpuPmifWait (6)) {
    return -1;
  }
  UINT32 V = GPU_R32 (GPU_PMIF_RDATA) & 0xFF;
  GPU_W32 (GPU_PMIF_VLD, 1);
  return (INT32)V;
}

STATIC
BOOLEAN
GpuPmicWrite (UINT32 Addr, UINT32 Val)
{
  if (!GpuPmifWait (0)) {
    return FALSE;
  }
  GPU_W32 (GPU_PMIF_WDATA, Val & 0xFF);
  GPU_W32 (GPU_PMIF_ACC, (3u << 30) | (1u << 29) | (GPU_PMIC_SID << 24) | Addr);
  return GpuPmifWait (0);
}

STATIC
BOOLEAN
GpuVgpu (BOOLEAN On)
{
  INT32 En = GpuPmicRead (MT6363_BUCK_EN);
  if (En < 0) {
    return FALSE;
  }
  if (On) {
    GpuPmicWrite (MT6363_VBUCK5_VOSEL, GPU_VOSEL_575MV);
    GpuPmicWrite (MT6363_BUCK_EN, (UINT32)En | MT6363_VBUCK5_EN);
    GPU_STALL (500);
  } else {
    GpuPmicWrite (MT6363_BUCK_EN, (UINT32)En & ~MT6363_VBUCK5_EN);
  }
  INT32 Now = GpuPmicRead (MT6363_BUCK_EN);
  GPU_LOG (("MwGpu: VGPU (MT6363 VBUCK5) %a: EN reg %02x -> %02x, VOSEL %02x\n", On ? "on" : "off", En, Now,
    GpuPmicRead (MT6363_VBUCK5_VOSEL)));
  return Now >= 0 && (((UINT32)Now & MT6363_VBUCK5_EN) != 0) == On;
}

#endif

STATIC
BOOLEAN
GpuAoc (BOOLEAN On)
{
  UINT32 i;
  for (i = 0; i < 5000; i++) {
    GPU_W32 (GPU_SPM_SEMA_M4, GPU_R32 (GPU_SPM_SEMA_M4) | 1);
    GPU_STALL (10);
    if (GPU_R32 (GPU_SPM_SEMA_M4) & 1) {
      break;
    }
  }
  if (i == 5000) {
    GPU_LOG (("MwGpu: SPM semaphore M4 timeout (%08x)\n", GPU_R32 (GPU_SPM_SEMA_M4)));
    return FALSE;
  }
  UINT32 Before = GPU_R32 (GPU_SPM_BUCK_ISO);
  if (On) {
    GPU_W32 (GPU_SPM_BUCK_ISO, GPU_R32 (GPU_SPM_BUCK_ISO) & ~(1u << 9));
    GPU_W32 (GPU_SPM_BUCK_ISO, GPU_R32 (GPU_SPM_BUCK_ISO) & ~(1u << 10));
  } else {
    GPU_W32 (GPU_SPM_BUCK_ISO, GPU_R32 (GPU_SPM_BUCK_ISO) | (1u << 10));
    GPU_W32 (GPU_SPM_BUCK_ISO, GPU_R32 (GPU_SPM_BUCK_ISO) | (1u << 9));
  }
  GPU_W32 (GPU_SPM_SEMA_M4, GPU_R32 (GPU_SPM_SEMA_M4) | 1);
  GPU_STALL (10);
  GPU_LOG (("MwGpu: AOC %a: BUCK_ISO %08x -> %08x, sema %08x\n", On ? "on" : "off", Before,
    GPU_R32 (GPU_SPM_BUCK_ISO), GPU_R32 (GPU_SPM_SEMA_M4)));
  return TRUE;
}

STATIC
BOOLEAN
GpuPoll (UINT64 Reg, UINT32 Mask, UINT32 Want, UINT32 Us)
{
  for (UINT32 i = 0; i < Us; i++) {
    if ((GPU_R32 (Reg) & Mask) == Want) {
      return TRUE;
    }
    GPU_STALL (1);
  }
  return (GPU_R32 (Reg) & Mask) == Want;
}

STATIC CONST struct { UINT16 Set, Clr; UINT32 Mask; } mGpuBp[] = {
  { 0xCA4, 0xCA8, 1u << 0 }, { 0xCA4, 0xCA8, 1u << 1 }, { 0xC64, 0xC68, (1u << 18) | (1u << 19) },
  { 0xCA4, 0xCA8, 1u << 2 }, { 0xCA4, 0xCA8, 1u << 3 },
};

STATIC
BOOLEAN
GpuMtcmos (UINT64 Ctl, CONST CHAR8 *Name, BOOLEAN BusProt, BOOLEAN On)
{
  UINT32 Before = GPU_R32 (Ctl);
  BOOLEAN Ok    = TRUE;

  if (On) {
    GPU_W32 (Ctl, GPU_R32 (Ctl) | GPU_PWR_ON);
    GPU_W32 (Ctl, GPU_R32 (Ctl) | GPU_PWR_ON_2ND);
    if (!GpuPoll (Ctl, GPU_PWR_STA, GPU_PWR_STA, 10000)) {
      GPU_LOG (("MwGpu: %a: no power ack (%08x)\n", Name, GPU_R32 (Ctl)));
      return FALSE;
    }
    GPU_STALL (100);
    GPU_W32 (Ctl, GPU_R32 (Ctl) & ~GPU_PWR_CLK_DIS);
    GPU_W32 (Ctl, GPU_R32 (Ctl) & ~GPU_PWR_ISO);
    GPU_W32 (Ctl, GPU_R32 (Ctl) | GPU_PWR_RST_B);
    GPU_W32 (Ctl, GPU_R32 (Ctl) & ~GPU_SRAM_PDN);
    if (!GpuPoll (Ctl, GPU_SRAM_ACK, 0, 10000)) {
      GPU_LOG (("MwGpu: %a: SRAM ack still set (%08x)\n", Name, GPU_R32 (Ctl)));
      Ok = FALSE;
    }
    if (BusProt) {
      for (INTN i = ARRAY_SIZE (mGpuBp) - 1; i >= 0; i--) {
        GPU_W32 (GPU_INFRA_AO + mGpuBp[i].Clr, mGpuBp[i].Mask);
      }
    }
  } else {
    if (BusProt) {
      for (UINTN i = 0; i < ARRAY_SIZE (mGpuBp); i++) {
        GPU_W32 (GPU_INFRA_AO + mGpuBp[i].Set, mGpuBp[i].Mask);
      }
    }
    GPU_W32 (Ctl, GPU_R32 (Ctl) | GPU_SRAM_PDN);
    if (!GpuPoll (Ctl, GPU_SRAM_ACK, GPU_SRAM_ACK, 10000)) {
      GPU_LOG (("MwGpu: %a: no SRAM off ack (%08x)\n", Name, GPU_R32 (Ctl)));
      Ok = FALSE;
    }
    GPU_W32 (Ctl, GPU_R32 (Ctl) | GPU_PWR_ISO);
    GPU_W32 (Ctl, GPU_R32 (Ctl) | GPU_PWR_CLK_DIS);
    GPU_W32 (Ctl, GPU_R32 (Ctl) & ~GPU_PWR_RST_B);
    GPU_W32 (Ctl, GPU_R32 (Ctl) & ~GPU_PWR_ON);
    GPU_W32 (Ctl, GPU_R32 (Ctl) & ~GPU_PWR_ON_2ND);
    if (!GpuPoll (Ctl, GPU_PWR_STA, 0, 10000)) {
      GPU_LOG (("MwGpu: %a: status still on (%08x)\n", Name, GPU_R32 (Ctl)));
      Ok = FALSE;
    }
  }
  GPU_LOG (("MwGpu: %a %a: PWR_CON %08x -> %08x, PWR_STATUS %08x, bus prot sta CAC %08x C6C %08x\n", Name,
    On ? "on" : "off", Before, GPU_R32 (Ctl), GPU_R32 (GPU_SPM_PWR_STA), GPU_R32 (GPU_INFRA_AO + 0xCAC),
    GPU_R32 (GPU_INFRA_AO + 0xC6C)));
  return Ok;
}

STATIC
UINT32
GpuPllMhz (VOID)
{
  UINT32 Con1 = GPU_R32 (GPU_MFGPLL + 0x0C);
  return (UINT32)(((26ULL * (Con1 & 0x3FFFFF) + 8192) >> 14) >> ((Con1 >> 24) & 7));
}

STATIC
BOOLEAN
GpuClock (UINT32 Mhz)
{
  UINT32 Before = GPU_R32 (GPU_CLK_CFG);

  if (Mhz != 0) {
    UINT32 Div = (Mhz >= 375) ? 2 : 3;
    UINT32 Pcw = (UINT32)((((UINT64)Mhz << Div) << 14) / 26);
    GPU_W32 (GPU_MFGPLL + 0x14, GPU_R32 (GPU_MFGPLL + 0x14) | 1);
    GPU_STALL (1);
    GPU_W32 (GPU_MFGPLL + 0x14, GPU_R32 (GPU_MFGPLL + 0x14) & ~2u);
    GPU_STALL (1);
    GPU_W32 (GPU_MFGPLL + 0x0C, (1u << 31) | (Div << 24) | (Pcw & 0x3FFFFF));
    GPU_W32 (GPU_MFGPLL + 0x08, GPU_R32 (GPU_MFGPLL + 0x08) | 1);
    GPU_STALL (30);
    GPU_W32 (GPU_CLK_CFG, GPU_R32 (GPU_CLK_CFG) | (1u << 5));
    GPU_W32 (GPU_CLK_CFG, GPU_R32 (GPU_CLK_CFG) | (1u << 4));
  } else {
    GPU_W32 (GPU_CLK_CFG, GPU_R32 (GPU_CLK_CFG) & ~(1u << 4));
    GPU_W32 (GPU_CLK_CFG, GPU_R32 (GPU_CLK_CFG) & ~(1u << 5));
    GPU_W32 (GPU_MFGPLL + 0x08, GPU_R32 (GPU_MFGPLL + 0x08) & ~1u);
    GPU_W32 (GPU_MFGPLL + 0x14, GPU_R32 (GPU_MFGPLL + 0x14) | 2);
    GPU_W32 (GPU_MFGPLL + 0x14, GPU_R32 (GPU_MFGPLL + 0x14) & ~1u);
  }
  GPU_LOG (("MwGpu: clock %u MHz: CLK_CFG %08x -> %08x, MFGPLL CON0 %08x CON1 %08x (%u MHz) CON3 %08x\n", Mhz,
    Before, GPU_R32 (GPU_CLK_CFG), GPU_R32 (GPU_MFGPLL + 0x08), GPU_R32 (GPU_MFGPLL + 0x0C), GpuPllMhz (),
    GPU_R32 (GPU_MFGPLL + 0x14)));
  return TRUE;
}

STATIC
VOID
GpuLogState (CONST CHAR8 *When)
{
#ifndef GPU_NO_PMIC
  INT32 En = GpuPmicRead (MT6363_BUCK_EN), Vosel = GpuPmicRead (MT6363_VBUCK5_VOSEL);
#else
  INT32 En = -1, Vosel = -1;
#endif
  GPU_LOG (("MwGpu: %a: PWR_STATUS %08x MFG0 %08x MFG1 %08x MFG2 %08x BUCK_ISO %08x CLK_CFG %08x "
            "MFGPLL CON0 %08x CON1 %08x CON3 %08x, MT6363 EN %02x VOSEL %02x\n", When,
    GPU_R32 (GPU_SPM_PWR_STA), GPU_R32 (GPU_SPM_MFG0), GPU_R32 (GPU_SPM_MFG1), GPU_R32 (GPU_SPM_MFG2),
    GPU_R32 (GPU_SPM_BUCK_ISO), GPU_R32 (GPU_CLK_CFG), GPU_R32 (GPU_MFGPLL + 0x08), GPU_R32 (GPU_MFGPLL + 0x0C),
    GPU_R32 (GPU_MFGPLL + 0x14), En, Vosel));
}

STATIC
BOOLEAN
GpuPowerOn (UINT32 Mhz)
{
  if ((GPU_R32 (GPU_SPM_MFG0) & GPU_PWR_STA) != GPU_PWR_STA) {
    GPU_LOG (("MwGpu: MFG0 is off (%08x), not going further\n", GPU_R32 (GPU_SPM_MFG0)));
    return FALSE;
  }
#ifndef GPU_NO_PMIC
  if (!GpuVgpu (TRUE)) {
    return FALSE;
  }
#endif
  if (!GpuAoc (TRUE)) {
    return FALSE;
  }
  if (!GpuMtcmos (GPU_SPM_MFG1, "MFG1", TRUE, TRUE)) {
    return FALSE;
  }
  GpuClock (Mhz);
  return TRUE;
}

STATIC
VOID
GpuPowerOff (VOID)
{
  if (GPU_R32 (GPU_SPM_MFG2) & GPU_PWR_ON) {
    GpuMtcmos (GPU_SPM_MFG2, "MFG2", FALSE, FALSE);
  }
  GpuClock (0);
  if (GPU_R32 (GPU_SPM_MFG1) & GPU_PWR_ON) {
    GpuMtcmos (GPU_SPM_MFG1, "MFG1", TRUE, FALSE);
  }
  GpuAoc (FALSE);
#ifndef GPU_NO_PMIC
  GpuVgpu (FALSE);
#endif
}

#define GR_SOFT_RESET          0x0100
#define GR_MERCER_SOFT_RESET   0x0630
#define GR_TEXAS_SOFT_RESET    0x0640
#define GR_SWIFT_SOFT_RESET    0x0650
#define GR_GARTEN_WRAPPER_CFG  0x0B50
#define GR_META_BOOT           0x0BF8
#define GR_SYS_BUS_SECURE      0xA100
#define GR_META_SP_DATAX       0x3000
#define GR_META_SP_DATAT       0x3040
#define GR_META_SP_CTRL0       0x3080
#define GR_META_SP_CTRL1       0x30C0
#define GR_META_SP_READY       0x05000000u

#define GR_SR_JONES_ALL        0x0000386000000800ULL
#define GR_SR_EXTRA            0x00000000000080F2ULL
#define GR_SR_GARTEN           0x0000002000000000ULL
#define GR_MERCER0_SPU         0x1249249249249249ULL
#define GR_MERCER1_SPU         0x2492492492492492ULL
#define GR_MERCER2_SPU         0x4924924924924924ULL

#define GM_CORE_ID         0x04831000u
#define GM_T0ENABLE        0x04800000u
#define GM_TXCLKCTRL       0x048000B0u
#define GM_SYSC_JTAG_THREAD 0x04830030u

STATIC
VOID
GpuRgxW64 (UINT32 Off, UINT64 Val)
{
  GPU_W32 (GPU_RGX + Off, (UINT32)Val);
  GPU_W32 (GPU_RGX + Off + 4, (UINT32)(Val >> 32));
  (VOID)GPU_R32 (GPU_RGX + Off);
}

STATIC
BOOLEAN
GpuMetaRead (UINT32 Reg, UINT32 *Val)
{
  if (!GpuPoll (GPU_RGX + GR_META_SP_CTRL1, GR_META_SP_READY, GR_META_SP_READY, 1000)) {
    return FALSE;
  }
  GPU_W32 (GPU_RGX + GR_META_SP_CTRL0, Reg | 1);
  (VOID)GPU_R32 (GPU_RGX + GR_META_SP_CTRL0);
  if (!GpuPoll (GPU_RGX + GR_META_SP_CTRL1, GR_META_SP_READY, GR_META_SP_READY, 1000)) {
    return FALSE;
  }
  *Val = GPU_R32 (GPU_RGX + GR_META_SP_DATAX);
  return TRUE;
}

STATIC
BOOLEAN
GpuMetaWrite (UINT32 Reg, UINT32 Val)
{
  if (!GpuPoll (GPU_RGX + GR_META_SP_CTRL1, GR_META_SP_READY, GR_META_SP_READY, 1000)) {
    return FALSE;
  }
  GPU_W32 (GPU_RGX + GR_META_SP_CTRL0, Reg);
  (VOID)GPU_R32 (GPU_RGX + GR_META_SP_CTRL0);
  GPU_W32 (GPU_RGX + GR_META_SP_DATAT, Val);
  (VOID)GPU_R32 (GPU_RGX + GR_META_SP_DATAT);
  return TRUE;
}

STATIC
VOID
GpuRgxResetSequence (VOID)
{
  GpuRgxW64 (GR_MERCER_SOFT_RESET, GR_MERCER0_SPU);
  GpuRgxW64 (GR_MERCER_SOFT_RESET, GR_MERCER0_SPU | GR_MERCER1_SPU);
  GpuRgxW64 (GR_MERCER_SOFT_RESET, GR_MERCER0_SPU | GR_MERCER1_SPU | GR_MERCER2_SPU);
  GpuRgxW64 (GR_SWIFT_SOFT_RESET, 0xFFFFFFFFu);
  GpuRgxW64 (GR_TEXAS_SOFT_RESET, 0xFFFFFFFFu);
  GpuRgxW64 (GR_SOFT_RESET, GR_SR_JONES_ALL);
  GpuRgxW64 (GR_SOFT_RESET, GR_SR_JONES_ALL | GR_SR_EXTRA);
  GpuRgxW64 (GR_SOFT_RESET, GR_SR_EXTRA | GR_SR_GARTEN);
  GpuRgxW64 (GR_SOFT_RESET, GR_SR_GARTEN);
  GpuRgxW64 (GR_TEXAS_SOFT_RESET, 0);
  GpuRgxW64 (GR_SWIFT_SOFT_RESET, 0);
  GpuRgxW64 (GR_MERCER_SOFT_RESET, GR_MERCER0_SPU | GR_MERCER1_SPU);
  GpuRgxW64 (GR_MERCER_SOFT_RESET, GR_MERCER0_SPU);
  GpuRgxW64 (GR_MERCER_SOFT_RESET, 0);
}
