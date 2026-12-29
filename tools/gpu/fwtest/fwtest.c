#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

typedef uint8_t UINT8; typedef uint16_t UINT16; typedef uint32_t UINT32; typedef uint64_t UINT64;
typedef int32_t INT32; typedef int64_t INTN; typedef uint64_t UINTN; typedef char CHAR8; typedef unsigned char BOOLEAN;
#define VOID void
#define CONST const
#define STATIC static
#define TRUE 1
#define FALSE 0
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof (a) / sizeof ((a)[0]))
#endif
static void fwlog (const char *f, ...);
#define GPU_R32(pa)      0u
#define GPU_W32(pa, v)   ((void)(v))
#define GPU_STALL(us)    ((void)0)
#define GPU_LOG(x)       fwlog x
#define GPU_NO_PMIC
#define GPU_MEMCPY       memcpy
#define GPU_MEMSET       memset
#define GPU_BARRIER()    ((void)0)
#include "../../../uefi/Platforms/Motorola/cancunnPkg/Drivers/MwGpuDxe/GpuCore.c"
#include "../../../drivers/gpu-probe/GpuFw.c"
#include <stdarg.h>

static void fwlog (const char *f, ...)
{
  char buf[512], *o = buf; va_list a;
  for (const char *p = f; *p && o < buf + sizeof buf - 2; p++) {
    *o++ = *p;
    if (p[0] == '%' && p[1] == 'a') { *o++ = 's'; p++; }
  }
  *o = 0;
  va_start (a, f); vprintf (buf, a); va_end (a);
}

static GPU_BLOCK blk (UINT32 size, UINT64 pa) { GPU_BLOCK b; b.Va = calloc (1, size); b.Pa = pa; b.Size = size; return b; }

int main (int argc, char **argv)
{
  FILE *f = fopen (argc > 1 ? argv[1] : "rgx.fw", "rb");
  static UINT8 img[1 << 20]; size_t n; GPU_FW Fw;
  if (!f) { perror ("rgx.fw"); return 1; }
  n = fread (img, 1, sizeof img, f); fclose (f);
  memset (&Fw, 0, sizeof Fw);
  Fw.Main = blk (GPU_FW_MAIN_SIZE, 0x250000000ULL);
  Fw.Cfg  = blk (GPU_FW_CFG_SIZE,  0x250400000ULL);
  Fw.Pt   = blk (GPU_FW_PT_SIZE,   0x250500000ULL);
  if (!GpuFwPrepare (&Fw, img, (UINT32)n)) { printf ("PREPARE FAILED\n"); return 2; }

  UINT32 *bc = (UINT32 *)(Fw.Main.Va) + RGXFW_BOOTLDR_CONF_OFFSET;
  printf ("bootloader code head: %08x %08x %08x %08x\n", ((UINT32 *)Fw.Main.Va)[0], ((UINT32 *)Fw.Main.Va)[1],
          ((UINT32 *)Fw.Main.Va)[2], ((UINT32 *)Fw.Main.Va)[3]);
  for (UINT32 i = 0; i < Fw.BootConfWords; i += 2) printf ("  conf %08x = %08x\n", bc[i], bc[i + 1]);
  UINT32 *pc = (UINT32 *)Fw.Pt.Va; UINT64 *pd = (UINT64 *)(Fw.Pt.Va + 0x1000), *pt = (UINT64 *)(Fw.Pt.Va + 0x2000);
  for (int i = 0; i < 1024; i++) if (pc[i]) printf ("PC[%x] = %08x\n", i, pc[i]);
  for (int i = 0; i < 512; i++) if (pd[i]) printf ("PD[%x] = %016llx\n", i, (unsigned long long)pd[i]);
  printf ("PT main[0] %016llx [1ff] %016llx, PT cfg[1d0] %016llx\n", (unsigned long long)pt[0],
          (unsigned long long)pt[0x1ff], (unsigned long long)((UINT64 *)(Fw.Pt.Va + 0x3000))[0x1d0]);
  printf ("SYSINIT: tracebuf %08x sysdata %08x runtime %08x gpuutil %08x hwperf %08x align %08x slc3 %llx coremem %08x/%llx\n",
          Fw.SysInit->sTraceBufCtl.ui32Addr, Fw.SysInit->sFwSysData.ui32Addr, Fw.SysInit->sRuntimeCfg.ui32Addr,
          Fw.SysInit->sGpuUtilFWCbCtl.ui32Addr, Fw.SysInit->sHWPerfCtl.ui32Addr, Fw.SysInit->sAlignChecks.ui32Addr,
          (unsigned long long)Fw.SysInit->sSLC3FenceDevVAddr.uiAddr, Fw.SysInit->sCorememDataStore.pbyFWAddr.ui32Addr,
          (unsigned long long)Fw.SysInit->sCorememDataStore.psDevVirtAddr.uiAddr);
  printf ("OSINIT: kccbctl %08x kccb %08x rtn %08x fwccbctl %08x fwccb %08x osdata %08x hwr %08x\n",
          Fw.OsInit->psKernelCCBCtl.ui32Addr, Fw.OsInit->psKernelCCB.ui32Addr, Fw.OsInit->psKernelCCBRtnSlots.ui32Addr,
          Fw.OsInit->psFirmwareCCBCtl.ui32Addr, Fw.OsInit->psFirmwareCCB.ui32Addr, Fw.OsInit->sFwOsData.ui32Addr,
          Fw.OsInit->sRGXFWIfHWRInfoBufCtl.ui32Addr);
  printf ("range regs: %016llx %016llx\n", (unsigned long long)GpuFwRangeValue (0, 1ULL << 21),
          (unsigned long long)GpuFwRangeValue (0, 1ULL << 40));
  return 0;
}
