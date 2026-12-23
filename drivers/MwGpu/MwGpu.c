/*
 * MwGpu - first Windows driver for the GPU of the moto g power 5G (2024) "cancunn" (MT6855): Imagination PowerVR
 * BXM-8-256, BVNC 35.3.408.101, Volcanic architecture, META firmware processor.
 *
 * KMDF driver on ACPI device MWGP0001 (Memory32Fixed 0x13000000 1 MiB, Interrupt GSIV 301).
 * Stage 1: D0 entry powers the GPU on with uefi/.../MwGpuDxe/GpuCore.c (AOC, MFG1 + bus protection, MFGPLL
 * 390 MHz, MFG2) and reads the core id; D0 exit powers it off again. VGPU (MT6363 VBUCK5) is switched on by
 * MwGpuDxe at every boot: this driver doesn't touch the PMIC (MwWifiCx drives the same PMIF channel). The interrupt
 * is connected and counted (IRQ_OS0_EVENT_STATUS 0xBD0 / CLEAR 0xBE0).
 * Stage 2: GpuFw.c boots the GPU firmware (Android's /vendor/firmware/rgx.fw, DDK 1.15, read from
 * System32\drivers\rgx.fw) the way Imagination's DDK 1.15 kernel services do, and waits for it to say it started.
 * Without rgx.fw the driver does stage 1 only.
 * Stage 3: kernel CCB commands: two health checks after the start, a power-off request to the firmware at D0 exit;
 * a test GPU memory context (GpuMem.c) + MMU cache invalidate; firmware CCB messages drained in the interrupt DPC.
 *
 * Debug log: text in reserved RAM at 0x233000000 ("MWGPLOG1", u32 length at +8, text from +16), read with
 * tools/gpu/gpulog.sh from Android after a warm reset. Counters in the last 64 bytes ("MWGPCNT1", u64 interrupts,
 * interrupts claimed, D0 entries, last BVNC).
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 */
#include <ntddk.h>
#include <wdf.h>
#include <stdarg.h>

#define TAG 'pGwM'

#define LOG_PA         0x233000000ULL
#define LOG_SIZE       0x40000
static PUCHAR g_Log;
static ULONG  g_LogLen;
static KSPIN_LOCK g_LogLock;

static VOID LogPut(char c)
{
    if (g_Log && g_LogLen < LOG_SIZE - 16 - 64 - 1) {
        g_Log[16 + g_LogLen++] = (UCHAR)c;
        *(volatile ULONG *)(g_Log + 8) = g_LogLen;
    }
}

static VOID LogNum(ULONG64 v, ULONG base, int width)
{
    char tmp[24];
    int  n = 0;
    do { ULONG d = (ULONG)(v % base); tmp[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10); v /= base; } while (v && n < 24);
    while (n < width && n < 24) tmp[n++] = '0';
    while (n) LogPut(tmp[--n]);
}

static VOID Log(const char *fmt, ...)
{
    va_list ap;
    KIRQL irql;
    if (!g_Log) return;
    KeAcquireSpinLock(&g_LogLock, &irql);
    va_start(ap, fmt);
    for (; *fmt; fmt++) {
        int width = 0, ll = 0;
        if (*fmt != '%') { LogPut(*fmt); continue; }
        fmt++;
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        while (*fmt == 'l') { ll = 1; fmt++; }
        switch (*fmt) {
        case 'x': case 'X': LogNum(ll ? va_arg(ap, ULONG64) : va_arg(ap, ULONG), 16, width); break;
        case 'u': LogNum(ll ? va_arg(ap, ULONG64) : va_arg(ap, ULONG), 10, width); break;
        case 'd': { LONG v = va_arg(ap, LONG); if (v < 0) { LogPut('-'); v = -v; } LogNum((ULONG)v, 10, width); break; }
        case 's': case 'a': { const char *s = va_arg(ap, const char *); while (s && *s) LogPut(*s++); break; }
        default:  LogPut(*fmt); break;
        }
    }
    va_end(ap);
    KeReleaseSpinLock(&g_LogLock, irql);
}

static PVOID MapPa(ULONG64 pa, SIZE_T len)
{
    PHYSICAL_ADDRESS p;
    p.QuadPart = (LONGLONG)pa;
    return MmMapIoSpaceEx(p, len, PAGE_READWRITE | PAGE_NOCACHE);
}

static VOID LogInit(VOID)
{
    ULONG i;
    if (g_Log) return;
    KeInitializeSpinLock(&g_LogLock);
    g_Log = (PUCHAR)MapPa(LOG_PA, LOG_SIZE);
    if (!g_Log) return;
    for (i = 0; i < 16; i++) g_Log[i] = 0;
    RtlCopyMemory(g_Log, "MWGPLOG1", 8);
    g_LogLen = 0;
    for (i = 0; i < 64; i++) g_Log[LOG_SIZE - 64 + i] = 0;
    RtlCopyMemory(g_Log + LOG_SIZE - 64, "MWGPCNT1", 8);
}

#define CNT(i) (((volatile ULONG64 *)(g_Log + LOG_SIZE - 64))[1 + (i)])
#define CNT_IRQ      0
#define CNT_IRQ_OURS 1
#define CNT_D0       2
#define CNT_BVNC     3

typedef char          CHAR8;
typedef ULONG_PTR     UINTN;
typedef LONG_PTR      INTN;
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof (a) / sizeof ((a)[0]))
#endif

typedef struct { ULONG64 Pa; ULONG Len; PUCHAR Va; } MW_WINDOW;
static MW_WINDOW g_Win[] = {
    { 0x13000000, 0x100000, NULL },
    { 0x1C001000, 0x1000,   NULL },
    { 0x10001000, 0x1000,   NULL },
    { 0x13F91000, 0x1000,   NULL },
    { 0x13FA0000, 0x1000,   NULL },
    { 0x13FBF000, 0x1000,   NULL },
    { 0x1021C000, 0x1000,   NULL },
    { 0x10270000, 0x1000,   NULL },
    { 0x10351000, 0x1000,   NULL },
};
#define WIN_RGX 0

static volatile ULONG *GpuReg(UINT64 pa)
{
    ULONG i;
    for (i = 0; i < ARRAY_SIZE(g_Win); i++) {
        if (pa >= g_Win[i].Pa && pa < g_Win[i].Pa + g_Win[i].Len && g_Win[i].Va) {
            return (volatile ULONG *)(g_Win[i].Va + (pa - g_Win[i].Pa));
        }
    }
    Log("MwGpu: no mapping for %llx\n", pa);
    return NULL;
}

static UINT32 GpuRd32(UINT64 pa)            { volatile ULONG *r = GpuReg(pa); return r ? READ_REGISTER_ULONG(r) : 0; }
static VOID   GpuWr32(UINT64 pa, UINT32 v)  { volatile ULONG *r = GpuReg(pa); if (r) WRITE_REGISTER_ULONG(r, v); }
static VOID   GpuStall(UINT32 us)
{
    while (us > 1000) { KeStallExecutionProcessor(1000); us -= 1000; }
    KeStallExecutionProcessor(us);
}

#define STATIC          static
#define GPU_NO_PMIC
#define GPU_R32(pa)     GpuRd32 (pa)
#define GPU_W32(pa, v)  GpuWr32 ((pa), (v))
#define GPU_STALL(us)   GpuStall (us)
#define GPU_LOG(x)      Log x
#define GPU_MEMCPY(d, s, n) RtlCopyMemory ((d), (s), (n))
#define GPU_MEMSET(d, v, n) RtlFillMemory ((d), (n), (UCHAR)(v))
#define GPU_BARRIER()   __dsb (_ARM64_BARRIER_SY)
#pragma warning(disable: 4505)
#pragma warning(disable: 4201 4214)
#include "..\..\uefi\Platforms\Motorola\cancunnPkg\Drivers\MwGpuDxe\GpuCore.c"
#pragma warning(push)
#pragma warning(disable: 4200 4214 4100 4127 4324)
#include "GpuFw.c"
#include "GpuMem.c"
#pragma warning(pop)

static GPU_FW g_Fw;
static GPU_MEMCTX g_TestCtx;
static PUCHAR g_FwImage;
static ULONG  g_FwImageLen;

static BOOLEAN FwAllocBlock(GPU_BLOCK *b, ULONG size)
{
    PHYSICAL_ADDRESS lo, hi, bound;
    lo.QuadPart = 0;
    hi.QuadPart = 0xFFFFFFFFLL;
    bound.QuadPart = 0;
    b->Va = (IMG_UINT8 *)MmAllocateContiguousMemorySpecifyCache(size, lo, hi, bound, MmWriteCombined);
    if (!b->Va) return FALSE;
    b->Pa = (IMG_UINT64)MmGetPhysicalAddress(b->Va).QuadPart;
    b->Size = size;
    return TRUE;
}

static VOID FwFreeBlock(GPU_BLOCK *b)
{
    if (b->Va) MmFreeContiguousMemorySpecifyCache(b->Va, b->Size, MmWriteCombined);
    b->Va = NULL;
}

static VOID FwFree(VOID)
{
    FwFreeBlock(&g_Fw.Main);
    FwFreeBlock(&g_Fw.Cfg);
    FwFreeBlock(&g_Fw.Pt);
    FwFreeBlock(&g_TestCtx.Tables);
    if (g_FwImage) ExFreePoolWithTag(g_FwImage, TAG);
    g_FwImage = NULL;
}

static BOOLEAN FwLoad(VOID)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\SystemRoot\\System32\\drivers\\rgx.fw");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    FILE_STANDARD_INFORMATION info;
    HANDLE h;
    NTSTATUS s;

    if (g_FwImage) return TRUE;
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    s = ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                     FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(s)) { Log("MwGpu: no rgx.fw (%x), firmware not started\n", s); return FALSE; }
    s = ZwQueryInformationFile(h, &io, &info, sizeof(info), FileStandardInformation);
    if (NT_SUCCESS(s) && (info.EndOfFile.QuadPart < 0x2000 || info.EndOfFile.QuadPart > 0x100000)) s = STATUS_INVALID_IMAGE_FORMAT;
    if (NT_SUCCESS(s)) {
        g_FwImageLen = (ULONG)info.EndOfFile.QuadPart;
        g_FwImage = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, g_FwImageLen, TAG);
        s = g_FwImage ? ZwReadFile(h, NULL, NULL, NULL, &io, g_FwImage, g_FwImageLen, NULL, NULL) : STATUS_NO_MEMORY;
        if (NT_SUCCESS(s) && io.Information != g_FwImageLen) s = STATUS_END_OF_FILE;
    }
    ZwClose(h);
    if (!NT_SUCCESS(s)) { Log("MwGpu: reading rgx.fw failed (%x)\n", s); FwFree(); return FALSE; }
    if (!FwAllocBlock(&g_Fw.Main, GPU_FW_MAIN_SIZE) || !FwAllocBlock(&g_Fw.Cfg, GPU_FW_CFG_SIZE) ||
        !FwAllocBlock(&g_Fw.Pt, GPU_FW_PT_SIZE)) {
        Log("MwGpu: can't allocate firmware memory\n");
        FwFree();
        return FALSE;
    }
    Log("MwGpu: rgx.fw %u bytes; firmware memory main %llx config %llx tables %llx\n", g_FwImageLen, g_Fw.Main.Pa,
        g_Fw.Cfg.Pa, g_Fw.Pt.Pa);
    return TRUE;
}

typedef struct {
    WDFINTERRUPT Interrupt;
    volatile LONG Powered;
    BOOLEAN FwRunning;
    ULONG64 Bvnc;
} DEVCTX, *PDEVCTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVCTX, Ctx)

static ULONG Rgx(ULONG off) { return READ_REGISTER_ULONG((volatile ULONG *)(g_Win[WIN_RGX].Va + off)); }
static VOID  RgxW(ULONG off, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(g_Win[WIN_RGX].Va + off), v); }

static BOOLEAN EvtIsr(WDFINTERRUPT Interrupt, ULONG MessageId)
{
    PDEVCTX c = Ctx(WdfInterruptGetDevice(Interrupt));
    ULONG st;
    UNREFERENCED_PARAMETER(MessageId);
    if (g_Log) CNT(CNT_IRQ)++;
    if (!c->Powered || !g_Win[WIN_RGX].Va) return FALSE;
    st = Rgx(RGX_CR_IRQ_OS0_EVENT_STATUS);
    if (!st) return FALSE;
    RgxW(RGX_CR_IRQ_OS0_EVENT_CLEAR, st);
    if (g_Log) CNT(CNT_IRQ_OURS)++;
    if (c->FwRunning) WdfInterruptQueueDpcForIsr(Interrupt);
    return TRUE;
}

static VOID EvtDpc(WDFINTERRUPT Interrupt, WDFOBJECT Object)
{
    PDEVCTX c = Ctx(WdfInterruptGetDevice(Interrupt));
    UNREFERENCED_PARAMETER(Object);
    if (c->FwRunning) GpuFwDrainFwccb(&g_Fw);
}

static NTSTATUS EvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    ULONG i, n = WdfCmResourceListGetCount(Translated);
    UNREFERENCED_PARAMETER(Device); UNREFERENCED_PARAMETER(Raw);
    for (i = 0; i < n; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
        if (d->Type == CmResourceTypeMemory) {
            Log("MwGpu: resource memory %llx len %x\n", (ULONG64)d->u.Memory.Start.QuadPart, d->u.Memory.Length);
            if ((ULONG64)d->u.Memory.Start.QuadPart == g_Win[WIN_RGX].Pa && !g_Win[WIN_RGX].Va) {
                g_Win[WIN_RGX].Va = (PUCHAR)MmMapIoSpaceEx(d->u.Memory.Start, g_Win[WIN_RGX].Len,
                                                          PAGE_READWRITE | PAGE_NOCACHE);
            }
        } else if (d->Type == CmResourceTypeInterrupt) {
            Log("MwGpu: resource interrupt vector %x level %x\n", d->u.Interrupt.Vector, d->u.Interrupt.Level);
        }
    }
    for (i = 1; i < ARRAY_SIZE(g_Win); i++) {
        if (!g_Win[i].Va) g_Win[i].Va = (PUCHAR)MapPa(g_Win[i].Pa, g_Win[i].Len);
    }
    for (i = 0; i < ARRAY_SIZE(g_Win); i++) {
        if (!g_Win[i].Va) {
            Log("MwGpu: can't map %llx\n", g_Win[i].Pa);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    ULONG i;
    UNREFERENCED_PARAMETER(Device); UNREFERENCED_PARAMETER(Translated);
    for (i = 0; i < ARRAY_SIZE(g_Win); i++) {
        if (g_Win[i].Va) { MmUnmapIoSpace(g_Win[i].Va, g_Win[i].Len); g_Win[i].Va = NULL; }
    }
    FwFree();
    return STATUS_SUCCESS;
}

static NTSTATUS EvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Previous)
{
    PDEVCTX c = Ctx(Device);
    ULONG lo, hi, i;
    UNREFERENCED_PARAMETER(Previous);
    if (g_Log) CNT(CNT_D0)++;
    GpuLogState("D0 entry, as found");
    if (!GpuPowerOn(390)) {
        GpuLogState("power-on failed");
        GpuPowerOff();
        return STATUS_DEVICE_NOT_CONNECTED;
    }
    if (!GpuMtcmos(GPU_SPM_MFG2, "MFG2", FALSE, TRUE)) {
        Log("MwGpu: MFG2 didn't come up, continuing with MFG1 only\n");
    }
    lo = Rgx(RGX_CR_CORE_ID);
    hi = Rgx(RGX_CR_CORE_ID + 4);
    c->Bvnc = ((ULONG64)hi << 32) | lo;
    if (g_Log) CNT(CNT_BVNC) = c->Bvnc;
    Log("MwGpu: BVNC %u.%u.%u.%u (CORE_ID %08x%08x), SYS_BUS_SECURE %08x, IRQ_OS0_EVENT_STATUS %08x\n",
        hi >> 16, hi & 0xFFFF, lo >> 16, lo & 0xFFFF, hi, lo, Rgx(RGX_CR_SYS_BUS_SECURE),
        Rgx(RGX_CR_IRQ_OS0_EVENT_STATUS));
    for (i = 0; i < 0x40; i += 16) {
        Log("MwGpu:   +%03x: %08x %08x %08x %08x\n", i, Rgx(i), Rgx(i + 4), Rgx(i + 8), Rgx(i + 12));
    }
    if ((hi >> 16) != 35 || (lo >> 16) != 408) {
        Log("MwGpu: unexpected core id, powering off\n");
        GpuPowerOff();
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    InterlockedExchange(&c->Powered, 1);

    c->FwRunning = FALSE;
    if (FwLoad()) {
        for (i = 0; i < 2 && !c->FwRunning; i++) {
            if (!GpuFwPrepare(&g_Fw, g_FwImage, g_FwImageLen)) {
                Log("MwGpu: firmware image preparation failed\n");
                break;
            }
            c->FwRunning = GpuFwStart(&g_Fw, 1000, i == 1);
            Log("MwGpu: firmware %s\n", c->FwRunning ? "STARTED" : "did not start");
            if (!c->FwRunning) GpuFwStop();
        }
        if (c->FwRunning) {
            GpuStall(5000);
            GpuFwHealthCheck(&g_Fw);
            GpuFwHealthCheck(&g_Fw);
            if ((g_TestCtx.Tables.Va != NULL || FwAllocBlock(&g_TestCtx.Tables, GPU_MEMCTX_TABLES)) &&
                GpuMemCtxInit(&g_TestCtx, &g_Fw) &&
                GpuMemCtxMap(&g_TestCtx, RGX_GENERAL_HEAP_BASE, g_Fw.Main.Pa, 1, FALSE)) {
                Log("MwGpu: test memory context: PC %llx, %u table pages, FWMEMCONTEXT at %08x\n",
                    g_TestCtx.Tables.Pa, g_TestCtx.Next, g_TestCtx.FwCtxAddr);
                GpuFwMmuInvalidate(&g_Fw, RGXFWIF_MMUCACHEDATA_FLAGS_PT | RGXFWIF_MMUCACHEDATA_FLAGS_PD |
                                   RGXFWIF_MMUCACHEDATA_FLAGS_PC | RGXFWIF_MMUCACHEDATA_FLAGS_CTX_ALL |
                                   RGXFWIF_MMUCACHEDATA_FLAGS_INTERRUPT);
            } else {
                Log("MwGpu: test memory context setup failed\n");
            }
            GpuFwDrainFwccb(&g_Fw);
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Target)
{
    PDEVCTX c = Ctx(Device);
    Log("MwGpu: D0 exit (target D%u), interrupts %llu (ours %llu), firmware messages %u\n", (ULONG)Target - WdfPowerDeviceD0,
        g_Log ? CNT(CNT_IRQ) : 0, g_Log ? CNT(CNT_IRQ_OURS) : 0, g_Fw.FwccbMsgs);
    if (c->FwRunning) {
        GpuFwLogBoot(&g_Fw, "D0 exit");
        GpuFwPowerOffReq(&g_Fw);
        GpuFwDumpTrace(&g_Fw, 30);
        GpuFwStop();
        c->FwRunning = FALSE;
    }
    InterlockedExchange(&c->Powered, 0);
    GpuPowerOff();
    GpuLogState("after off");
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_INTERRUPT_CONFIG ic;
    WDFDEVICE dev;
    NTSTATUS s;
    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = EvtReleaseHardware;
    pnp.EvtDeviceD0Entry = EvtD0Entry;
    pnp.EvtDeviceD0Exit = EvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, DEVCTX);
    s = WdfDeviceCreate(&Init, &attr, &dev);
    if (!NT_SUCCESS(s)) { Log("MwGpu: WdfDeviceCreate %x\n", s); return s; }

    WDF_INTERRUPT_CONFIG_INIT(&ic, EvtIsr, EvtDpc);
    s = WdfInterruptCreate(dev, &ic, WDF_NO_OBJECT_ATTRIBUTES, &Ctx(dev)->Interrupt);
    if (!NT_SUCCESS(s)) { Log("MwGpu: WdfInterruptCreate %x\n", s); return s; }
    Log("MwGpu: device added\n");
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    NTSTATUS s;
    LogInit();
    Log("MwGpu: driver entry (PowerVR BXM-8-256 stage 2: power, id, interrupt, firmware boot)\n");
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    s = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
    if (!NT_SUCCESS(s)) Log("MwGpu: WdfDriverCreate %x\n", s);
    return s;
}
