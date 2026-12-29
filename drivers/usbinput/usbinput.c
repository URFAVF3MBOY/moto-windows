#include <ntddk.h>
#include <wdf.h>
#include <wdmsec.h>
#include <hidport.h>

#define IOCTL_MWHID_REPORT CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define REP_KEYS   1
#define REP_MOUSE  2
#define LEN_KEYS   9
#define LEN_MOUSE  7
#define LEN_MAX    9
#define RING       128

typedef struct { UCHAR Len, Data[LEN_MAX]; } REPORT;
typedef struct {
    WDFDEVICE   Control;
    WDFQUEUE    ReadQueue;
    WDFSPINLOCK Lock;
    REPORT      Ring[RING];
    ULONG       Head, Count;
    UCHAR       Lights;
} DEVCTX, *PDEVCTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVCTX, Ctx)
typedef struct { PDEVCTX Dev; } CTLCTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(CTLCTX, CtlCtx)

static const UCHAR g_Desc[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, REP_KEYS,
    0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x75, 0x08, 0x95, 0x01, 0x81, 0x03,
    0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x75, 0x01, 0x95, 0x05, 0x91, 0x02, 0x75, 0x03, 0x95, 0x01, 0x91, 0x03,
    0x05, 0x07, 0x19, 0x00, 0x2A, 0xFF, 0x00, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x06, 0x81, 0x00,
    0xC0,
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, REP_MOUSE,
    0x09, 0x01, 0xA1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x08, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x16, 0x01, 0x80, 0x26, 0xFF, 0x7F, 0x75, 0x10, 0x95, 0x02, 0x81, 0x06,
    0x09, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06,
    0xC0, 0xC0
};
static const HID_DESCRIPTOR g_HidDesc = { sizeof(HID_DESCRIPTOR), HID_HID_DESCRIPTOR_TYPE, 0x0100, 0, 1,
                                          { HID_REPORT_DESCRIPTOR_TYPE, sizeof(g_Desc) } };

static VOID Deliver(PDEVCTX c)
{
    for (;;) {
        WDFREQUEST req = NULL;
        UCHAR     *out;
        NTSTATUS   st = STATUS_SUCCESS;
        WdfSpinLockAcquire(c->Lock);
        if (c->Count && NT_SUCCESS(WdfIoQueueRetrieveNextRequest(c->ReadQueue, &req))) {
            const REPORT *r = &c->Ring[c->Head];
            st = WdfRequestRetrieveOutputBuffer(req, r->Len, &out, NULL);
            if (NT_SUCCESS(st)) {
                RtlCopyMemory(out, r->Data, r->Len);
                WdfRequestSetInformation(req, r->Len);
                c->Head = (c->Head + 1) % RING;
                c->Count--;
            }
        } else {
            req = NULL;
        }
        WdfSpinLockRelease(c->Lock);
        if (!req) return;
        WdfRequestComplete(req, st);
    }
}
static VOID Push(PDEVCTX c, const UCHAR *data, UCHAR len)
{
    WdfSpinLockAcquire(c->Lock);
    if (c->Count == RING) { c->Head = (c->Head + 1) % RING; c->Count--; }
    REPORT *r = &c->Ring[(c->Head + c->Count++) % RING];
    r->Len = len;
    RtlCopyMemory(r->Data, data, len);
    WdfSpinLockRelease(c->Lock);
    Deliver(c);
}
static VOID LetGo(PDEVCTX c)
{
    UCHAR z[LEN_MAX] = { REP_KEYS };
    Push(c, z, LEN_KEYS);
    z[0] = REP_MOUSE;
    Push(c, z, LEN_MOUSE);
}

static VOID EvtControlIoctl(WDFQUEUE Queue, WDFREQUEST Request, size_t OutLen, size_t InLen, ULONG Code)
{
    PDEVCTX  c = CtlCtx(WdfIoQueueGetDevice(Queue))->Dev;
    UCHAR   *b, r[LEN_MAX];
    NTSTATUS st = STATUS_INVALID_PARAMETER;
    if (Code != IOCTL_MWHID_REPORT) { WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST); return; }
    if (InLen == 0) st = STATUS_SUCCESS;
    else if (InLen <= LEN_MAX && NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request, InLen, &b, NULL)) &&
             ((b[0] == REP_KEYS && InLen == LEN_KEYS) || (b[0] == REP_MOUSE && InLen == LEN_MOUSE))) {
        RtlCopyMemory(r, b, InLen);
        Push(c, r, (UCHAR)InLen);
        st = STATUS_SUCCESS;
    }
    if (NT_SUCCESS(st) && OutLen >= 1 && NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, 1, &b, NULL))) {
        b[0] = c->Lights;
        WdfRequestSetInformation(Request, 1);
    }
    WdfRequestComplete(Request, st);
}
static VOID EvtControlClose(WDFFILEOBJECT File) { LetGo(CtlCtx(WdfFileObjectGetDevice(File))->Dev); }

static NTSTATUS MakeControl(WDFDRIVER Driver, PDEVCTX c)
{
    DECLARE_CONST_UNICODE_STRING(name, L"\\Device\\usbinput");
    DECLARE_CONST_UNICODE_STRING(link, L"\\DosDevices\\usbinput");
    WDF_OBJECT_ATTRIBUTES a;
    WDF_FILEOBJECT_CONFIG fc;
    WDF_IO_QUEUE_CONFIG   qc;
    WDFDEVICE             dev;
    NTSTATUS              st;
    PWDFDEVICE_INIT       init = WdfControlDeviceInitAllocate(Driver, &SDDL_DEVOBJ_SYS_ALL_ADM_ALL);
    if (!init) return STATUS_INSUFFICIENT_RESOURCES;
    WdfDeviceInitSetExclusive(init, TRUE);
    st = WdfDeviceInitAssignName(init, &name);
    if (!NT_SUCCESS(st)) { WdfDeviceInitFree(init); return st; }
    WDF_FILEOBJECT_CONFIG_INIT(&fc, WDF_NO_EVENT_CALLBACK, WDF_NO_EVENT_CALLBACK, EvtControlClose);
    WdfDeviceInitSetFileObjectConfig(init, &fc, WDF_NO_OBJECT_ATTRIBUTES);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, CTLCTX);
    st = WdfDeviceCreate(&init, &a, &dev);
    if (!NT_SUCCESS(st)) { WdfDeviceInitFree(init); return st; }
    CtlCtx(dev)->Dev = c;
    st = WdfDeviceCreateSymbolicLink(dev, &link);
    if (NT_SUCCESS(st)) {
        WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchSequential);
        qc.EvtIoDeviceControl = EvtControlIoctl;
        st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    }
    if (!NT_SUCCESS(st)) { WdfObjectDelete(dev); return st; }
    WdfControlFinishInitializing(dev);
    c->Control = dev;
    return STATUS_SUCCESS;
}
static NTSTATUS EvtPrepare(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    PDEVCTX c = Ctx(Device);
    UNREFERENCED_PARAMETER(Raw); UNREFERENCED_PARAMETER(Translated);
    return c->Control ? STATUS_SUCCESS : MakeControl(WdfDeviceGetDriver(Device), c);
}
static NTSTATUS EvtRelease(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    PDEVCTX c = Ctx(Device);
    UNREFERENCED_PARAMETER(Translated);
    if (c->Control) { WdfObjectDelete(c->Control); c->Control = NULL; }
    return STATUS_SUCCESS;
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
        a.Size = sizeof(a); a.VendorID = 0x0E8D; a.ProductID = 0x1121; a.VersionNumber = 1;
        st = CopyOut(Request, &a, sizeof(a));
        break;
    }
    case IOCTL_HID_READ_REPORT:
        st = WdfRequestForwardToIoQueue(Request, c->ReadQueue);
        if (NT_SUCCESS(st)) { Deliver(c); return; }
        break;
    case IOCTL_HID_WRITE_REPORT:
    case IOCTL_HID_SET_OUTPUT_REPORT: {
        const HID_XFER_PACKET *p = WdfRequestWdmGetIrp(Request)->UserBuffer;
        if (p && p->reportBuffer && p->reportBufferLen >= 2 && p->reportId == REP_KEYS) {
            c->Lights = p->reportBuffer[1];
            WdfRequestSetInformation(Request, p->reportBufferLen);
            st = STATUS_SUCCESS;
        } else st = STATUS_INVALID_PARAMETER;
        break;
    }
    case IOCTL_HID_ACTIVATE_DEVICE:
    case IOCTL_HID_DEACTIVATE_DEVICE:
        st = STATUS_SUCCESS;
        break;
    }
    WdfRequestComplete(Request, st);
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES a;
    WDF_IO_QUEUE_CONFIG   qc;
    WDFDEVICE dev;
    NTSTATUS  st;
    UNREFERENCED_PARAMETER(Driver);
    WdfFdoInitSetFilter(Init);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepare;
    pnp.EvtDeviceReleaseHardware = EvtRelease;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, DEVCTX);
    st = WdfDeviceCreate(&Init, &a, &dev);
    if (!NT_SUCCESS(st)) return st;
    PDEVCTX c = Ctx(dev);
    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.ParentObject = dev;
    st = WdfSpinLockCreate(&a, &c->Lock);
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
