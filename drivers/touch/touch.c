/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <ntddk.h>
#include <wdf.h>
#include <hidport.h>

#define MAX_CONTACTS   10
#define TOUCH_MAX_X    4319
#define TOUCH_MAX_Y    9599
#define PKT_LEN        72

#define SPI_CFG0       0x00
#define SPI_CFG1       0x04
#define SPI_TX_SRC     0x08
#define SPI_RX_DST     0x0C
#define SPI_CMD        0x18
#define SPI_STATUS0    0x1C
#define SPI_PAD_SEL    0x24
#define SPI_CFG2       0x28
#define SPI_TX_SRC_64  0x2C
#define SPI_RX_DST_64  0x30
#define SPI_CFG3       0x40
#define CMD_ACT        (1u << 0)
#define CMD_RST        (1u << 2)
#define CMD_RX_DMA     (1u << 10)
#define CMD_TX_DMA     (1u << 11)
#define CMD_TXMSBF     (1u << 12)
#define CMD_RXMSBF     (1u << 13)
#define SCK_HALF       10

#define EINT_STA       0x000
#define EINT_ACK       0x040
#define EINT_MASK_SET  0x0C0
#define EINT_MASK_CLR  0x100
#define EINT_SENS_CLR  0x1C0
#define EINT_POL_CLR   0x380
#define EINT_DOM_EN    0x400
#define TP_EINT_BIT    (1u << 9)

#define DBG_PA         0x23CF00000ULL
typedef struct {
    CHAR   Magic[8];
    ULONG  Boots, Stage;
    LONG   AddStatus, PrepStatus, D0Status, VhfStatus;
    ULONG  Isr, IsrOther, Timer, TimerHit, SpiTimeout, BadAck, NotFinger, Reports;
    ULONG  EintSta, EintMask, EintDom, LastAck;
    UCHAR  LastRx[24];
    ULONG  GetFeat, LastIoctl, Ioctls, ReadReq, RptDesc, Dropped;
    LONG   LastIoctlStatus;
} MW_DBG;
static volatile MW_DBG *g_Dbg;
static PCALLBACK_OBJECT g_Boost;
#define DBG(f, v)    do { if (g_Dbg) { g_Dbg->f = (v); } } while (0)
static VOID DevCopy(volatile UCHAR *d, const UCHAR *s, ULONG n) { while (n--) *d++ = *s++; }
#define DBGINC(f)    do { if (g_Dbg) { g_Dbg->f++; } } while (0)

#define TXT_PA         0x23CF10000ULL
#define TXT_MAX        (0xF0000 - 16)
static KEVENT  g_TextStop;
static PVOID   g_TextThread;

static VOID TextCaptureThread(PVOID Ctx)
{
    PHYSICAL_ADDRESS  pa;
    PUCHAR            out, buf;
    LARGE_INTEGER     delay;
    UNREFERENCED_PARAMETER(Ctx);
    pa.QuadPart = TXT_PA;
    out = MmMapIoSpaceEx(pa, TXT_MAX + 16, PAGE_READWRITE | PAGE_NOCACHE);
    buf = ExAllocatePool2(POOL_FLAG_NON_PAGED, TXT_MAX, 'tTwM');
    delay.QuadPart = -30000000LL;
    while (out != NULL && buf != NULL) {
        UNICODE_STRING    name;
        OBJECT_ATTRIBUTES oa;
        IO_STATUS_BLOCK   iosb;
        HANDLE            h;
        RtlInitUnicodeString(&name, L"\\??\\X:\\mwinfo.txt");
        InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
        if (NT_SUCCESS(ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_OPEN,
                FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
            if (NT_SUCCESS(ZwReadFile(h, NULL, NULL, NULL, &iosb, buf, TXT_MAX, NULL, NULL))) {
                ULONG n = (ULONG)iosb.Information, i;
                for (i = 0; i < n; i++) ((volatile UCHAR *)out)[16 + i] = buf[i];
                *(volatile ULONG *)(out + 8) = n;
                for (i = 0; i < 8; i++) ((volatile UCHAR *)out)[i] = (UCHAR)"MWTXT001"[i];
                KeMemoryBarrier();
            }
            ZwClose(h);
        }
        if (KeWaitForSingleObject(&g_TextStop, Executive, KernelMode, FALSE, &delay) == STATUS_SUCCESS) break;
    }
    if (out) MmUnmapIoSpace(out, TXT_MAX + 16);
    if (buf) ExFreePoolWithTag(buf, 'tTwM');
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID TextCaptureStop(VOID)
{
    if (g_TextThread == NULL) return;
    KeSetEvent(&g_TextStop, IO_NO_INCREMENT, FALSE);
    KeWaitForSingleObject(g_TextThread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(g_TextThread);
    g_TextThread = NULL;
}

typedef struct _DEVICE_CONTEXT {
    volatile UCHAR  *Spi;
    volatile UCHAR  *Eint;
    SIZE_T           SpiLen, EintLen;
    PUCHAR           Tx, Rx;
    PHYSICAL_ADDRESS TxPa, RxPa;
    WDFINTERRUPT     Interrupt;
    WDFTIMER         Poll;
    WDFQUEUE         ReadQueue;
    BOOLEAN          Down[MAX_CONTACTS];
} DEVICE_CONTEXT, *PDEVICE_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVICE_CONTEXT, GetCtx)

#define RD(b, o)     READ_REGISTER_ULONG((volatile ULONG *)((b) + (o)))
#define WR(b, o, v)  WRITE_REGISTER_ULONG((volatile ULONG *)((b) + (o)), (v))

#pragma pack(push, 1)
typedef struct { UCHAR Tip; UCHAR Id; USHORT X; USHORT Y; } HID_CONTACT;
typedef struct { UCHAR ReportId; HID_CONTACT C[MAX_CONTACTS]; UCHAR Count; } HID_TOUCH_REPORT;
#pragma pack(pop)

#define CONTACT_COLLECTION \
    0x05, 0x0D, 0x09, 0x22, 0xA1, 0x02,             \
    0x55, 0x00, 0x65, 0x00, 0x35, 0x00, 0x45, 0x00, \
    0x09, 0x42, 0x09, 0x32, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02, \
    0x75, 0x06, 0x95, 0x01, 0x81, 0x03,             \
    0x09, 0x51, 0x25, 0x0F, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02, \
    0x05, 0x01, 0x75, 0x10, 0x55, 0x0E, 0x65, 0x11, \
    0x09, 0x30, 0x26, 0xDF, 0x10, 0x46, 0xB2, 0x02, 0x81, 0x02, \
    0x09, 0x31, 0x26, 0x7F, 0x25, 0x46, 0x02, 0x06, 0x81, 0x02, \
    0xC0

static const UCHAR g_ReportDescriptor[] = {
    0x05, 0x0D, 0x09, 0x04, 0xA1, 0x01,
    0x85, 0x01,
    CONTACT_COLLECTION, CONTACT_COLLECTION, CONTACT_COLLECTION, CONTACT_COLLECTION, CONTACT_COLLECTION,
    CONTACT_COLLECTION, CONTACT_COLLECTION, CONTACT_COLLECTION, CONTACT_COLLECTION, CONTACT_COLLECTION,
    0x55, 0x00, 0x65, 0x00, 0x35, 0x00, 0x45, 0x00,
    0x05, 0x0D, 0x09, 0x54, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02,
    0x85, 0x02, 0x09, 0x55, 0x25, 0x0A, 0xB1, 0x02,
    0xC0
};

static VOID SpiInit(PDEVICE_CONTEXT c)
{
    WR(c->Spi, SPI_CMD, CMD_RST);
    WR(c->Spi, SPI_CMD, 0);
    WR(c->Spi, SPI_CFG2, ((SCK_HALF - 1) << 16) | (SCK_HALF - 1));
    WR(c->Spi, SPI_CFG0, ((SCK_HALF * 2 - 1) << 16) | (SCK_HALF * 2 - 1));
    WR(c->Spi, SPI_CFG1, SCK_HALF * 2 - 1);
    WR(c->Spi, SPI_CMD, CMD_TXMSBF | CMD_RXMSBF);
    WR(c->Spi, SPI_PAD_SEL, 0);
    WR(c->Spi, SPI_CFG3, 0);
}

static NTSTATUS SpiXfer(PDEVICE_CONTEXT c, ULONG Len)
{
    ULONG cmd, t;
    WR(c->Spi, SPI_CFG1, ((Len - 1) << 16) | (SCK_HALF * 2 - 1));
    WR(c->Spi, SPI_TX_SRC, c->TxPa.LowPart);
    WR(c->Spi, SPI_RX_DST, c->RxPa.LowPart);
    WR(c->Spi, SPI_TX_SRC_64, (ULONG)c->TxPa.HighPart);
    WR(c->Spi, SPI_RX_DST_64, (ULONG)c->RxPa.HighPart);
    (VOID)RD(c->Spi, SPI_STATUS0);
    cmd = RD(c->Spi, SPI_CMD) | CMD_TX_DMA | CMD_RX_DMA;
    WR(c->Spi, SPI_CMD, cmd);
    WR(c->Spi, SPI_CMD, cmd | CMD_ACT);
    for (t = 0; t < 2000; t++) {
        if (RD(c->Spi, SPI_STATUS0) & 1) {
            WR(c->Spi, SPI_CMD, cmd & ~(CMD_TX_DMA | CMD_RX_DMA | CMD_ACT));
            KeMemoryBarrier();
            return STATUS_SUCCESS;
        }
        KeStallExecutionProcessor(1);
    }
    SpiInit(c);
    return STATUS_IO_TIMEOUT;
}

static VOID ReadAndReport(PDEVICE_CONTEXT c)
{
    HID_TOUCH_REPORT  r;
    PUCHAR            pkt;
    ULONG             i, n = 0;

    RtlZeroMemory(c->Tx, PKT_LEN + 3);
    c->Tx[0] = 0x83;
    if (!NT_SUCCESS(SpiXfer(c, PKT_LEN + 3))) {
        DBGINC(SpiTimeout);
        return;
    }
    if (g_Dbg) {
        DevCopy((volatile UCHAR *)g_Dbg->LastRx, c->Rx, sizeof(g_Dbg->LastRx));
        g_Dbg->LastAck = c->Rx[1];
    }
    if (c->Rx[1] != 0xA3) {
        DBGINC(BadAck);
        return;
    }
    pkt = c->Rx + 3;
    if (pkt[0] != 0x5B && pkt[0] != 0x5A) {
        DBGINC(NotFinger);
        return;
    }

    RtlZeroMemory(&r, sizeof(r));
    r.ReportId = 1;
    for (i = 0; i < MAX_CONTACTS; i++) {
        PUCHAR f  = pkt + 4 + i * 5;
        USHORT x  = (USHORT)((f[0] << 8) | f[1]);
        USHORT y  = (USHORT)((f[2] << 8) | f[3]);
        BOOLEAN on = (x != 0xFFFF) && (x <= TOUCH_MAX_X) && (y <= TOUCH_MAX_Y);
        if (on || c->Down[i]) {
            r.C[n].Tip = on ? 0x03 : 0x00;
            r.C[n].Id  = (UCHAR)i;
            r.C[n].X   = on ? x : 0;
            r.C[n].Y   = on ? y : 0;
            n++;
        }
        c->Down[i] = on;
    }
    if (n == 0) {
        return;
    }
    if (g_Boost) ExNotifyCallback(g_Boost, (PVOID)300, NULL);
    r.Count = (UCHAR)n;

    {
        WDFREQUEST req;
        PVOID      out;
        size_t     outLen;
        if (!NT_SUCCESS(WdfIoQueueRetrieveNextRequest(c->ReadQueue, &req))) {
            DBGINC(Dropped);
            return;
        }
        if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(req, sizeof(r), &out, &outLen))) {
            RtlCopyMemory(out, &r, sizeof(r));
            WdfRequestCompleteWithInformation(req, STATUS_SUCCESS, sizeof(r));
        } else {
            WdfRequestComplete(req, STATUS_BUFFER_TOO_SMALL);
        }
    }
    DBGINC(Reports);
}

static BOOLEAN EvtIsr(WDFINTERRUPT Interrupt, ULONG MessageID)
{
    PDEVICE_CONTEXT c = GetCtx(WdfInterruptGetDevice(Interrupt));
    UNREFERENCED_PARAMETER(MessageID);
    if (!(RD(c->Eint, EINT_STA) & TP_EINT_BIT)) {
        DBGINC(IsrOther);
        return FALSE;
    }
    DBGINC(Isr);
    WR(c->Eint, EINT_ACK, TP_EINT_BIT);
    WdfInterruptQueueDpcForIsr(Interrupt);
    return TRUE;
}

static VOID EvtDpc(WDFINTERRUPT Interrupt, WDFOBJECT Object)
{
    UNREFERENCED_PARAMETER(Object);
    ReadAndReport(GetCtx(WdfInterruptGetDevice(Interrupt)));
}

static VOID EvtPoll(WDFTIMER Timer)
{
    PDEVICE_CONTEXT c = GetCtx(WdfTimerGetParentObject(Timer));
    ULONG sta;
    if (c->Eint == NULL) {
        return;
    }
    DBGINC(Timer);
    WdfInterruptAcquireLock(c->Interrupt);
    sta = RD(c->Eint, EINT_STA);
    DBG(EintSta, sta);
    if (sta & TP_EINT_BIT) {
        WR(c->Eint, EINT_ACK, TP_EINT_BIT);
    }
    WdfInterruptReleaseLock(c->Interrupt);
    if (sta & TP_EINT_BIT) {
        DBGINC(TimerHit);
        ReadAndReport(c);
    }
}

static const HID_DESCRIPTOR g_HidDescriptor = {
    sizeof(HID_DESCRIPTOR), HID_HID_DESCRIPTOR_TYPE, 0x0100, 0x00, 1,
    { HID_REPORT_DESCRIPTOR_TYPE, sizeof(g_ReportDescriptor) }
};

static NTSTATUS CopyOut(WDFREQUEST req, const VOID *src, size_t len)
{
    PVOID  out;
    size_t outLen;
    NTSTATUS st = WdfRequestRetrieveOutputBuffer(req, len, &out, &outLen);
    if (NT_SUCCESS(st)) {
        RtlCopyMemory(out, src, len);
        WdfRequestSetInformation(req, len);
    }
    return st;
}

static VOID EvtIoctl(WDFQUEUE Queue, WDFREQUEST Request, size_t OutLen, size_t InLen, ULONG Code)
{
    PDEVICE_CONTEXT c = GetCtx(WdfIoQueueGetDevice(Queue));
    NTSTATUS        st = STATUS_NOT_SUPPORTED;
    UNREFERENCED_PARAMETER(OutLen); UNREFERENCED_PARAMETER(InLen);
    DBGINC(Ioctls);
    DBG(LastIoctl, Code);

    switch (Code) {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR:
        st = CopyOut(Request, &g_HidDescriptor, sizeof(g_HidDescriptor));
        break;
    case IOCTL_HID_GET_REPORT_DESCRIPTOR:
        DBGINC(RptDesc);
        st = CopyOut(Request, g_ReportDescriptor, sizeof(g_ReportDescriptor));
        break;
    case IOCTL_HID_GET_DEVICE_ATTRIBUTES: {
        HID_DEVICE_ATTRIBUTES a;
        RtlZeroMemory(&a, sizeof(a));
        a.Size = sizeof(a); a.VendorID = 0x222A; a.ProductID = 0x7807; a.VersionNumber = 1;
        st = CopyOut(Request, &a, sizeof(a));
        break;
    }
    case IOCTL_HID_READ_REPORT:
        DBGINC(ReadReq);
        st = WdfRequestForwardToIoQueue(Request, c->ReadQueue);
        if (NT_SUCCESS(st)) {
            return;
        }
        break;
    case IOCTL_HID_GET_FEATURE: {
        PHID_XFER_PACKET pkt = (PHID_XFER_PACKET)WdfRequestWdmGetIrp(Request)->UserBuffer;
        DBGINC(GetFeat);
        if (pkt && pkt->reportId == 2 && pkt->reportBufferLen >= 2) {
            pkt->reportBuffer[0] = 2;
            pkt->reportBuffer[1] = MAX_CONTACTS;
            WdfRequestSetInformation(Request, 2);
            st = STATUS_SUCCESS;
        } else {
            st = STATUS_INVALID_PARAMETER;
        }
        break;
    }
    case IOCTL_HID_SET_FEATURE:
    case IOCTL_HID_ACTIVATE_DEVICE:
    case IOCTL_HID_DEACTIVATE_DEVICE:
    case IOCTL_HID_SEND_IDLE_NOTIFICATION_REQUEST:
        st = STATUS_SUCCESS;
        break;
    default:
        st = STATUS_NOT_SUPPORTED;
        break;
    }
    DBG(LastIoctlStatus, st);
    WdfRequestComplete(Request, st);
}

static NTSTATUS EvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    PDEVICE_CONTEXT   c = GetCtx(Device);
    ULONG             i, mem = 0;
    PHYSICAL_ADDRESS  lo, hi, bound;
    UNREFERENCED_PARAMETER(Raw);

    for (i = 0; i < WdfCmResourceListGetCount(Translated); i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
        if (d->Type != CmResourceTypeMemory) {
            continue;
        }
        if (mem == 0) {
            c->SpiLen = d->u.Memory.Length;
            c->Spi = MmMapIoSpaceEx(d->u.Memory.Start, d->u.Memory.Length, PAGE_READWRITE | PAGE_NOCACHE);
        } else if (mem == 1) {
            c->EintLen = d->u.Memory.Length;
            c->Eint = MmMapIoSpaceEx(d->u.Memory.Start, d->u.Memory.Length, PAGE_READWRITE | PAGE_NOCACHE);
        }
        mem++;
    }
    if (c->Spi == NULL || c->Eint == NULL) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    lo.QuadPart = 0; hi.QuadPart = 0xFFFFFFFF; bound.QuadPart = 0;
    c->Tx = MmAllocateContiguousMemorySpecifyCache(2 * PAGE_SIZE, lo, hi, bound, MmNonCached);
    if (c->Tx == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    c->Rx   = c->Tx + PAGE_SIZE;
    c->TxPa = MmGetPhysicalAddress(c->Tx);
    c->RxPa = MmGetPhysicalAddress(c->Rx);

    SpiInit(c);

    WR(c->Eint, EINT_MASK_SET, TP_EINT_BIT);
    WR(c->Eint, EINT_SENS_CLR, TP_EINT_BIT);
    WR(c->Eint, EINT_POL_CLR, TP_EINT_BIT);
    WR(c->Eint, EINT_DOM_EN, RD(c->Eint, EINT_DOM_EN) | TP_EINT_BIT);
    WR(c->Eint, EINT_ACK, TP_EINT_BIT);
    WR(c->Eint, EINT_MASK_CLR, TP_EINT_BIT);
    DBG(Stage, 3);
    DBG(EintMask, RD(c->Eint, 0x080));
    DBG(EintDom, RD(c->Eint, EINT_DOM_EN));
    return STATUS_SUCCESS;
}

static NTSTATUS EvtReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    PDEVICE_CONTEXT c = GetCtx(Device);
    UNREFERENCED_PARAMETER(Translated);
    if (c->Poll) { WdfTimerStop(c->Poll, TRUE); }
    if (c->Eint) { WR(c->Eint, EINT_MASK_SET, TP_EINT_BIT); MmUnmapIoSpace((PVOID)c->Eint, c->EintLen); c->Eint = NULL; }
    if (c->Spi)  { MmUnmapIoSpace((PVOID)c->Spi, c->SpiLen); c->Spi = NULL; }
    if (c->Tx)   { MmFreeContiguousMemory(c->Tx); c->Tx = NULL; }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Prev)
{
    UNREFERENCED_PARAMETER(Prev);
    DBG(Stage, 4);
    DBG(D0Status, 0);
    WdfTimerStart(GetCtx(Device)->Poll, WDF_REL_TIMEOUT_IN_MS(8));
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES        attr;
    WDF_INTERRUPT_CONFIG         ic;
    WDF_IO_QUEUE_CONFIG          qc;
    WDFDEVICE                    dev;
    PDEVICE_CONTEXT              c;
    NTSTATUS                     st;
    WDF_TIMER_CONFIG             tc;
    UNREFERENCED_PARAMETER(Driver);
    DBG(Stage, 2);

    WdfFdoInitSetFilter(Init);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = EvtReleaseHardware;
    pnp.EvtDeviceD0Entry         = EvtD0Entry;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, DEVICE_CONTEXT);
    st = WdfDeviceCreate(&Init, &attr, &dev);
    DBG(AddStatus, st);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    c = GetCtx(dev);

    WDF_INTERRUPT_CONFIG_INIT(&ic, EvtIsr, EvtDpc);
    st = WdfInterruptCreate(dev, &ic, WDF_NO_OBJECT_ATTRIBUTES, &c->Interrupt);
    if (!NT_SUCCESS(st)) {
        DBG(AddStatus, st);
        return st;
    }

    WDF_TIMER_CONFIG_INIT_PERIODIC(&tc, EvtPoll, 8);
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = dev;
    st = WdfTimerCreate(&tc, &attr, &c->Poll);
    if (!NT_SUCCESS(st)) {
        DBG(AddStatus, st);
        return st;
    }

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoInternalDeviceControl = EvtIoctl;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(st)) {
        DBG(AddStatus, st);
        return st;
    }
    WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchManual);
    qc.PowerManaged = WdfFalse;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &c->ReadQueue);
    DBG(VhfStatus, st);
    return st;
}

static VOID EvtCleanup(WDFOBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
    TextCaptureStop();
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG     cfg;
    WDF_OBJECT_ATTRIBUTES attr;
    PHYSICAL_ADDRESS      pa;
    {
        UNICODE_STRING    bn = RTL_CONSTANT_STRING(L"\\Callback\\MwBoost");
        OBJECT_ATTRIBUTES bo;
        InitializeObjectAttributes(&bo, &bn, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT | OBJ_KERNEL_HANDLE, NULL, NULL);
        if (!NT_SUCCESS(ExCreateCallback(&g_Boost, &bo, TRUE, TRUE))) g_Boost = NULL;
    }
    pa.QuadPart = DBG_PA;
    g_Dbg = MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (g_Dbg) {
        if (RtlCompareMemory((PVOID)g_Dbg->Magic, "MWTPDBG1", 8) != 8) {
            ULONG i;
            for (i = 0; i < sizeof(MW_DBG); i++) ((volatile UCHAR *)g_Dbg)[i] = 0;
            DevCopy((volatile UCHAR *)g_Dbg->Magic, (const UCHAR *)"MWTPDBG1", 8);
        }
        g_Dbg->Boots++;
        g_Dbg->Stage = 1;
    }
    KeInitializeEvent(&g_TextStop, NotificationEvent, FALSE);
    if (NT_SUCCESS(RtlCheckRegistryKey(RTL_REGISTRY_CONTROL, L"MiniNT"))) {
        HANDLE th;
        if (NT_SUCCESS(PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, TextCaptureThread, NULL))) {
            if (!NT_SUCCESS(ObReferenceObjectByHandle(th, SYNCHRONIZE, *PsThreadType, KernelMode, &g_TextThread, NULL))) g_TextThread = NULL;
            ZwClose(th);
        }
    }
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.EvtCleanupCallback = EvtCleanup;
    {
        NTSTATUS st = WdfDriverCreate(DriverObject, RegistryPath, &attr, &cfg, WDF_NO_HANDLE);
        if (!NT_SUCCESS(st)) TextCaptureStop();
        return st;
    }
}
