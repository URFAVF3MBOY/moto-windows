#include <ntddk.h>
#include <wdf.h>
#include <hidport.h>
#include <ntstrsafe.h>

#define PMIF_PA    0x1C804000ull

#define KP_MEM1       0x04
#define KP_DEBOUNCE   0x18
#define KP_EN         0x24

#define PMIF_CH2      0x880
#define PMIF_ACC      (PMIF_CH2 + 0x00)
#define PMIF_RDATA    (PMIF_CH2 + 0x14)
#define PMIF_VLD      (PMIF_CH2 + 0x24)
#define PMIF_STA      (PMIF_CH2 + 0x28)
#define ACC_READ      ((3u << 30) | (4u << 24))
#define TOPSTATUS     0x01E

#define KEY_VOL_UP    0x01
#define KEY_VOL_DOWN  0x02
#define KEY_POWER     0x04

#define POLL_DOWN_MS  20
#define POLL_IDLE_MS  50

#define BEAT_PA       0x23C800000ull
#define BEAT_LEN      0x8000
#define BEAT_CORES    8
#define BEAT_MS       100
#define BEAT_REGS     0x1000
#define BEAT_REGLEN   0x1000
#define SLAVE5        (1u << 24)

typedef struct { volatile LONG64 Count, Ticks, Time, Pad; } BEAT;
typedef struct {
    UCHAR   Magic[8];
    ULONG64 Freq, Start, Chip;
    ULONG64 Pad[4];
    BEAT    Core[BEAT_CORES];
} BEATPAGE;

typedef struct {
    WDFDEVICE       Device;
    WDFINTERRUPT    KpInt;
    WDFTIMER        Timer;
    WDFQUEUE        ReadQueue;
    WDFSPINLOCK     Lock;
    WDFWORKITEM     LogWork;
    volatile UCHAR *Kp, *Pmif;
    SIZE_T          KpLen;
    UCHAR           Keys;
    BOOLEAN         Dirty;
    BOOLEAN         Swap;
    ULONG           KpInts, Reports, BusFails;
    UCHAR           Top, LastPmic;
    BEATPAGE       *Beat;
    KTIMER          BeatTimer[BEAT_CORES];
    KDPC            BeatDpc[BEAT_CORES];
    UCHAR           Seen;
} DEVCTX, *PDEVCTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVCTX, Ctx)

static ULONG R32(volatile UCHAR *b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static VOID  W32(volatile UCHAR *b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }

static const UCHAR g_Desc[] = {
    0x05, 0x01, 0x09, 0x0D, 0xA1, 0x01,
    0x85, 0x01,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01,
    0x05, 0x01, 0x09, 0x0D, 0xA1, 0x02,
    0x05, 0x0C, 0x09, 0xE9, 0x81, 0x02,
    0x09, 0xEA, 0x81, 0x02,
    0x05, 0x01, 0x09, 0x81, 0x81, 0x02,
    0x95, 0x05, 0x81, 0x03,
    0xC0, 0xC0
};
static const HID_DESCRIPTOR g_HidDesc = { sizeof(HID_DESCRIPTOR), HID_HID_DESCRIPTOR_TYPE, 0x0100, 0, 1,
                                          { HID_REPORT_DESCRIPTOR_TYPE, sizeof(g_Desc) } };

static BOOLEAN PmifWait(PDEVCTX c, ULONG state)
{
    for (ULONG i = 0; i < 200; i++) {
        if (((R32(c->Pmif, PMIF_STA) >> 1) & 7) == state) return TRUE;
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}
static LONG PmicReadOnce(PDEVCTX c, ULONG reg)
{
    if (!PmifWait(c, 0)) return -1;
    W32(c->Pmif, PMIF_ACC, ACC_READ | reg);
    if (!PmifWait(c, 6)) return -1;
    LONG v = (LONG)(R32(c->Pmif, PMIF_RDATA) & 0xFF);
    W32(c->Pmif, PMIF_VLD, 1);
    return v;
}
static LONG PmicRead(PDEVCTX c, ULONG reg)
{
    for (ULONG i = 0; i < 4; i++) {
        LONG a = PmicReadOnce(c, reg), b = PmicReadOnce(c, reg);
        if (a >= 0 && a == b) return a;
    }
    c->BusFails++;
    return -1;
}
static WDFREQUEST TakeReport(PDEVCTX c, NTSTATUS *st)
{
    WDFREQUEST req;
    UCHAR     *out;
    if (!c->Dirty || !NT_SUCCESS(WdfIoQueueRetrieveNextRequest(c->ReadQueue, &req))) return NULL;
    *st = WdfRequestRetrieveOutputBuffer(req, 2, &out, NULL);
    if (NT_SUCCESS(*st)) {
        out[0] = 1;
        out[1] = c->Keys;
        WdfRequestSetInformation(req, 2);
        c->Dirty = FALSE;
        c->Reports++;
    }
    return req;
}
static VOID Deliver(PDEVCTX c)
{
    NTSTATUS st = STATUS_SUCCESS;
    WdfSpinLockAcquire(c->Lock);
    WDFREQUEST req = TakeReport(c, &st);
    WdfSpinLockRelease(c->Lock);
    if (req) WdfRequestComplete(req, st);
}

static VOID Scan(PDEVCTX c)
{
    BOOLEAN again = FALSE;
    WdfSpinLockAcquire(c->Lock);
    if (c->Kp == NULL) { WdfSpinLockRelease(c->Lock); return; }
    UCHAR keys = (R32(c->Kp, KP_MEM1) & 1) ? 0 : KEY_VOL_UP;
    LONG top = PmicRead(c, TOPSTATUS);
    if (top >= 0) {
        c->Top = (UCHAR)top;
        c->LastPmic = (UCHAR)(((top & 0x02) ? 0 : KEY_POWER) | ((top & 0x08) ? 0 : KEY_VOL_DOWN));
    }
    c->Seen |= (UCHAR)~(keys | c->LastPmic);
    keys &= c->Seen;
    c->LastPmic &= c->Seen;
    if (c->Swap) {
        UCHAR v = keys | (c->LastPmic & KEY_VOL_DOWN);
        keys = (UCHAR)(((v & KEY_VOL_UP) ? KEY_VOL_DOWN : 0) | ((v & KEY_VOL_DOWN) ? KEY_VOL_UP : 0) | (c->LastPmic & KEY_POWER));
    } else {
        keys |= c->LastPmic;
    }
    const BOOLEAN changed = keys != c->Keys;
    if (changed) { c->Keys = keys; c->Dirty = TRUE; }
    again = keys != 0;
    WdfSpinLockRelease(c->Lock);
    Deliver(c);
    if (changed) WdfWorkItemEnqueue(c->LogWork);
    if (again) WdfTimerStart(c->Timer, WDF_REL_TIMEOUT_IN_MS(POLL_DOWN_MS));
    else WdfTimerStart(c->Timer, WDF_REL_TIMEOUT_IN_MS(POLL_IDLE_MS));
}

static BOOLEAN KpIsr(WDFINTERRUPT Interrupt, ULONG Id)
{
    UNREFERENCED_PARAMETER(Id);
    Ctx(WdfInterruptGetDevice(Interrupt))->KpInts++;
    WdfInterruptQueueDpcForIsr(Interrupt);
    return TRUE;
}
static VOID IntDpc(WDFINTERRUPT Interrupt, WDFOBJECT Object)
{
    UNREFERENCED_PARAMETER(Object);
    Scan(Ctx(WdfInterruptGetDevice(Interrupt)));
}
static VOID TimerFn(WDFTIMER Timer) { Scan(Ctx(WdfTimerGetParentObject(Timer))); }

#define SVC_KEY L"MwButtons"
static VOID LogFn(WDFWORKITEM Item)
{
    PDEVCTX c = Ctx(WdfWorkItemGetParentObject(Item));
    WCHAR s[160];
    RtlStringCbPrintfW(s, sizeof(s), L"keys %x top %02x, keypad ints %lu, reports %lu, bus fails %lu",
                       c->Keys, c->Top, c->KpInts, c->Reports, c->BusFails);
    RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, SVC_KEY, L"Now", REG_SZ, s, (ULONG)((wcslen(s) + 1) * sizeof(WCHAR)));
}
static BOOLEAN ReadFlag(PWSTR name)
{
    ULONG v = 0, zero = 0;
    RTL_QUERY_REGISTRY_TABLE t[2];
    RtlZeroMemory(t, sizeof(t));
    t[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    t[0].Name = name;
    t[0].EntryContext = &v;
    t[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    t[0].DefaultData = &zero;
    t[0].DefaultLength = sizeof(zero);
    RtlQueryRegistryValues(RTL_REGISTRY_SERVICES, SVC_KEY, t, NULL, NULL);
    return v == 1;
}

static NTSTATUS CopyOut(WDFREQUEST req, const VOID *src, size_t len)
{
    PVOID out;
    NTSTATUS st = WdfRequestRetrieveOutputBuffer(req, len, &out, NULL);
    if (NT_SUCCESS(st)) { RtlCopyMemory(out, src, len); WdfRequestSetInformation(req, len); }
    return st;
}
static VOID EvtIoctl(WDFQUEUE Queue, WDFREQUEST Request, size_t OutLen, size_t InLen, ULONG Code)
{
    PDEVCTX  c = Ctx(WdfIoQueueGetDevice(Queue));
    NTSTATUS st = STATUS_NOT_SUPPORTED;
    UNREFERENCED_PARAMETER(OutLen); UNREFERENCED_PARAMETER(InLen);
    switch (Code) {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR: st = CopyOut(Request, &g_HidDesc, sizeof(g_HidDesc)); break;
    case IOCTL_HID_GET_REPORT_DESCRIPTOR: st = CopyOut(Request, g_Desc, sizeof(g_Desc)); break;
    case IOCTL_HID_GET_DEVICE_ATTRIBUTES: {
        HID_DEVICE_ATTRIBUTES a = { 0 };
        a.Size = sizeof(a); a.VendorID = 0x0E8D; a.ProductID = 0x6363; a.VersionNumber = 1;
        st = CopyOut(Request, &a, sizeof(a));
        break;
    }
    case IOCTL_HID_READ_REPORT:
        st = WdfRequestForwardToIoQueue(Request, c->ReadQueue);
        if (NT_SUCCESS(st)) { Deliver(c); return; }
        break;
    case IOCTL_HID_ACTIVATE_DEVICE:
    case IOCTL_HID_DEACTIVATE_DEVICE:
        st = STATUS_SUCCESS;
        break;
    }
    WdfRequestComplete(Request, st);
}

static volatile UCHAR *Map(ULONGLONG pa, SIZE_T len)
{
    PHYSICAL_ADDRESS p;
    p.QuadPart = (LONGLONG)pa;
    return MmMapIoSpaceEx(p, len, PAGE_READWRITE | PAGE_NOCACHE);
}
static VOID BeatFn(PKDPC Dpc, PVOID Context, PVOID A, PVOID B)
{
    BEAT *b = Context;
    LARGE_INTEGER t;
    UNREFERENCED_PARAMETER(Dpc); UNREFERENCED_PARAMETER(A); UNREFERENCED_PARAMETER(B);
    KeQuerySystemTimePrecise(&t);
    b->Ticks = KeQueryPerformanceCounter(NULL).QuadPart;
    b->Time = t.QuadPart;
    b->Count++;
}
static VOID BeatStop(PDEVCTX c)
{
    if (!c->Beat) return;
    for (ULONG i = 0; i < BEAT_CORES; i++) KeCancelTimer(&c->BeatTimer[i]);
    KeFlushQueuedDpcs();
    MmUnmapIoSpace(c->Beat, BEAT_LEN);
    c->Beat = NULL;
}
static VOID BeatStart(PDEVCTX c)
{
    LARGE_INTEGER t, f;
    PHYSICAL_ADDRESS pa;
    ULONG bad = 0;
    if (c->Beat || !ReadFlag(L"Beat")) return;
    pa.QuadPart = BEAT_PA;
    c->Beat = MmMapIoSpaceEx(pa, BEAT_LEN, PAGE_READWRITE | PAGE_WRITECOMBINE);
    if (!c->Beat) return;
    RtlZeroMemory(c->Beat, BEAT_LEN);
    KeQuerySystemTimePrecise(&t);
    KeQueryPerformanceCounter(&f);
    c->Beat->Freq = (ULONG64)f.QuadPart;
    c->Beat->Start = (ULONG64)t.QuadPart;
    RtlCopyMemory(c->Beat->Magic, "MWBEAT01", 8);
    for (ULONG i = 0; i < BEAT_CORES && i < KeQueryActiveProcessorCount(NULL); i++) {
        PROCESSOR_NUMBER n = { 0, (UCHAR)i, 0 };
        LARGE_INTEGER due;
        KeInitializeTimer(&c->BeatTimer[i]);
        KeInitializeDpc(&c->BeatDpc[i], BeatFn, &c->Beat->Core[i]);
        KeSetTargetProcessorDpcEx(&c->BeatDpc[i], &n);
        KeSetImportanceDpc(&c->BeatDpc[i], HighImportance);
        due.QuadPart = -10000LL * (BEAT_MS + (LONG)i);
        KeSetTimerEx(&c->BeatTimer[i], due, BEAT_MS, &c->BeatDpc[i]);
    }
    c->Beat->Chip = 1;
    for (ULONG s = 0; s < 2; s++) {
        volatile UCHAR *out = (volatile UCHAR *)c->Beat + BEAT_REGS + s * BEAT_REGLEN;
        for (ULONG i = 0; i < BEAT_REGLEN && bad < 16; i++) {
            LONG v = PmicRead(c, i | (s ? SLAVE5 : 0));
            if (v < 0) bad++;
            out[i] = (UCHAR)(v < 0 ? 0xEE : v);
        }
    }
    c->Beat->Chip = bad ? 3 : 2;
}
static NTSTATUS EvtPrepare(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    PDEVCTX c = Ctx(Device);
    volatile UCHAR *kp = NULL;
    UNREFERENCED_PARAMETER(Raw);
    for (ULONG i = 0; i < WdfCmResourceListGetCount(Translated); i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
        if (d->Type == CmResourceTypeMemory && !kp) {
            c->KpLen = d->u.Memory.Length;
            kp = Map((ULONGLONG)d->u.Memory.Start.QuadPart, c->KpLen);
        }
    }
    c->Pmif = Map(PMIF_PA, PAGE_SIZE);
    c->Kp = kp;
    return kp && c->Pmif ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}
static NTSTATUS EvtRelease(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    PDEVCTX c = Ctx(Device);
    UNREFERENCED_PARAMETER(Translated);
    WdfTimerStop(c->Timer, TRUE);
    if (c->Kp) MmUnmapIoSpace((PVOID)c->Kp, c->KpLen);
    if (c->Pmif) MmUnmapIoSpace((PVOID)c->Pmif, PAGE_SIZE);
    c->Kp = c->Pmif = NULL;
    return STATUS_SUCCESS;
}
static NTSTATUS EvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Prev)
{
    PDEVCTX c = Ctx(Device);
    UNREFERENCED_PARAMETER(Prev);
    c->Swap = ReadFlag(L"SwapVolume");
    c->Seen = c->Keys = 0;
    c->LastPmic = KEY_POWER | KEY_VOL_DOWN;
    WRITE_REGISTER_USHORT((volatile USHORT *)(c->Kp + KP_DEBOUNCE), 1024);
    WRITE_REGISTER_USHORT((volatile USHORT *)(c->Kp + KP_EN), 1);
    BeatStart(c);
    WdfTimerStart(c->Timer, WDF_REL_TIMEOUT_IN_MS(POLL_IDLE_MS));
    return STATUS_SUCCESS;
}
static NTSTATUS EvtD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Target)
{
    PDEVCTX c = Ctx(Device);
    UNREFERENCED_PARAMETER(Target);
    WdfTimerStop(c->Timer, TRUE);
    BeatStop(c);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES a;
    WDF_INTERRUPT_CONFIG  ic;
    WDF_IO_QUEUE_CONFIG   qc;
    WDF_TIMER_CONFIG      tc;
    WDF_WORKITEM_CONFIG   wc;
    WDFDEVICE dev;
    NTSTATUS  st;
    UNREFERENCED_PARAMETER(Driver);
    WdfFdoInitSetFilter(Init);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepare;
    pnp.EvtDeviceReleaseHardware = EvtRelease;
    pnp.EvtDeviceD0Entry = EvtD0Entry;
    pnp.EvtDeviceD0Exit = EvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, DEVCTX);
    st = WdfDeviceCreate(&Init, &a, &dev);
    if (!NT_SUCCESS(st)) return st;
    PDEVCTX c = Ctx(dev);
    c->Device = dev;

    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.ParentObject = dev;
    st = WdfSpinLockCreate(&a, &c->Lock);
    if (!NT_SUCCESS(st)) return st;
    WDF_INTERRUPT_CONFIG_INIT(&ic, KpIsr, IntDpc);
    st = WdfInterruptCreate(dev, &ic, WDF_NO_OBJECT_ATTRIBUTES, &c->KpInt);
    if (!NT_SUCCESS(st)) return st;
    WDF_TIMER_CONFIG_INIT(&tc, TimerFn);
    st = WdfTimerCreate(&tc, &a, &c->Timer);
    if (!NT_SUCCESS(st)) return st;
    WDF_WORKITEM_CONFIG_INIT(&wc, LogFn);
    st = WdfWorkItemCreate(&wc, &a, &c->LogWork);
    if (!NT_SUCCESS(st)) return st;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoInternalDeviceControl = EvtIoctl;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(st)) return st;
    WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchManual);
    qc.PowerManaged = WdfFalse;
    return WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &c->ReadQueue);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
