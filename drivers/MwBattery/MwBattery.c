#include <ntddk.h>
#include <wdf.h>
#include <batclass.h>

#define TAG               'tBwM'
#define I2C_DATA_PORT     0x00
#define I2C_SLAVE_ADDR    0x94
#define I2C_INTR_MASK     0x08
#define I2C_INTR_STAT     0x0C
#define I2C_CONTROL       0x10
#define I2C_TRANSFER_LEN  0x14
#define I2C_TRANSAC_LEN   0x18
#define I2C_START         0x24
#define I2C_FIFO_ADDR_CLR 0x38
#define I2C_TRANSFER_AUX  0x44
#define CTL_RS            (1u << 1)
#define CTL_DMA_EN        (1u << 2)
#define CTL_DIR_CHANGE    (1u << 4)
#define ST_COMP           (1u << 0)
#define ST_ACKERR         (1u << 1)
#define ST_HS_NACKERR     (1u << 2)
#define ST_ARB_LOST       (1u << 3)
#define ST_RS_TRANSFER    (1u << 4)
#define ST_ALL            (ST_COMP | ST_ACKERR | ST_HS_NACKERR | ST_ARB_LOST | ST_RS_TRANSFER)
#define START_TRANSAC     (1u << 0)
#define START_RS_MUL_TRIG (1u << 14)

#define MT6375_PMU        0x34
#define MT6375_BM         0x1A
#define BM_FGADC_CON2     0x6F
#define BM_FGADC_CON3     0x70
#define BM_FGADC_CAR      0x78
#define BM_FGADC_CUR      0xE7
#define BM_SYSTEM_INFO    0xF9
#define PMU_CHG_STAT0     0xE0

#define FULL_UAH          5025700LL
#define NOMINAL_MV        3870LL
#define FULL_MWH          ((ULONG)(FULL_UAH * NOMINAL_MV / 1000000LL))
#define CAR_PAH           84700LL
#define CUR_NUA           607700LL

typedef struct {
    WDFDEVICE   Device;
    WDFWAITLOCK Lock;
    WDFTIMER    Timer;
    PVOID       ClassHandle;
    ULONG       Tag;
    volatile UCHAR *I2c;
    BOOLEAN     Started;
    LONG        Soc0;
    LONG        Car0;
    LONG        LastCurrentMa;
    LONG        LastSocTenths;
    BOOLEAN     Online;
} DEVCTX, *PDEVCTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVCTX, Ctx)

static USHORT R16(PDEVCTX c, ULONG o) { return READ_REGISTER_USHORT((volatile USHORT *)(c->I2c + o)); }
static VOID   W16(PDEVCTX c, ULONG o, USHORT v) { WRITE_REGISTER_USHORT((volatile USHORT *)(c->I2c + o), v); }

static NTSTATUS I2cXfer(PDEVCTX c, UCHAR addr, const UCHAR *w, ULONG wlen, UCHAR *r, ULONG rlen)
{
    USHORT ctl, st = 0;
    ULONG  i, t;
    if (c->I2c == NULL || wlen == 0 || wlen > 16 || rlen > 16) return STATUS_INVALID_PARAMETER;
    ctl = R16(c, I2C_CONTROL) & (USHORT)~(CTL_DIR_CHANGE | CTL_RS | CTL_DMA_EN);
    if (rlen) ctl |= CTL_DIR_CHANGE | CTL_RS;
    W16(c, I2C_CONTROL, ctl);
    W16(c, I2C_SLAVE_ADDR, (USHORT)(addr << 1));
    W16(c, I2C_INTR_STAT, ST_ALL);
    W16(c, I2C_FIFO_ADDR_CLR, 1);
    W16(c, I2C_INTR_MASK, ST_ALL);
    W16(c, I2C_TRANSFER_LEN, (USHORT)wlen);
    W16(c, I2C_TRANSFER_AUX, (USHORT)rlen);
    W16(c, I2C_TRANSAC_LEN, rlen ? 2 : 1);
    for (i = 0; i < wlen; i++) WRITE_REGISTER_UCHAR((volatile UCHAR *)(c->I2c + I2C_DATA_PORT), w[i]);
    W16(c, I2C_START, START_TRANSAC | START_RS_MUL_TRIG);
    for (t = 0; t < 2000; t++) {
        st = R16(c, I2C_INTR_STAT);
        if (st & (ST_COMP | ST_ACKERR | ST_HS_NACKERR | ST_ARB_LOST)) break;
        KeStallExecutionProcessor(10);
    }
    W16(c, I2C_INTR_STAT, st);
    W16(c, I2C_INTR_MASK, 0);
    if (!(st & ST_COMP) || (st & (ST_ACKERR | ST_HS_NACKERR | ST_ARB_LOST))) {
        W16(c, I2C_FIFO_ADDR_CLR, 1);
        return STATUS_IO_DEVICE_ERROR;
    }
    for (i = 0; i < rlen; i++) r[i] = READ_REGISTER_UCHAR((volatile UCHAR *)(c->I2c + I2C_DATA_PORT));
    return STATUS_SUCCESS;
}

static NTSTATUS RegRead(PDEVCTX c, UCHAR addr, UCHAR reg, UCHAR *buf, ULONG n) { return I2cXfer(c, addr, &reg, 1, buf, n); }
static NTSTATUS RegWrite(PDEVCTX c, UCHAR addr, UCHAR reg, UCHAR v) { UCHAR b[2] = { reg, v }; return I2cXfer(c, addr, b, 2, NULL, 0); }

static NTSTATUS GaugeRead(PDEVCTX c, LONG *car, LONG *curMa)
{
    UCHAR con3, st = 0, b[4], ib[2];
    ULONG i;
    NTSTATUS s = RegRead(c, MT6375_BM, BM_FGADC_CON3, &con3, 1);
    if (!NT_SUCCESS(s)) return s;
    RegWrite(c, MT6375_BM, BM_FGADC_CON3, con3 | 0x01);
    for (i = 0; i < 100; i++) { if (NT_SUCCESS(RegRead(c, MT6375_BM, BM_FGADC_CON2, &st, 1)) && (st & 0x80)) break; }
    s = RegRead(c, MT6375_BM, BM_FGADC_CAR, b, 4);
    if (NT_SUCCESS(s)) s = RegRead(c, MT6375_BM, BM_FGADC_CUR, ib, 2);
    RegWrite(c, MT6375_BM, BM_FGADC_CON3, (UCHAR)((con3 & ~0x01) | 0x08));
    for (i = 0; i < 100; i++) { if (NT_SUCCESS(RegRead(c, MT6375_BM, BM_FGADC_CON2, &st, 1)) && !(st & 0x80)) break; }
    RegWrite(c, MT6375_BM, BM_FGADC_CON3, (UCHAR)(con3 & ~0x09));
    if (!NT_SUCCESS(s)) return s;
    *car = (LONG)((ULONG)b[0] | (ULONG)b[1] << 8 | (ULONG)b[2] << 16 | (ULONG)b[3] << 24);
    *curMa = (LONG)((LONGLONG)(SHORT)(ib[0] | ib[1] << 8) * CUR_NUA / 1000000LL);
    return STATUS_SUCCESS;
}

static NTSTATUS Measure(PDEVCTX c, LONG *socTenths, LONG *curMa, BOOLEAN *online)
{
    LONG car, cur;
    UCHAR top1 = 0;
    NTSTATUS s = GaugeRead(c, &car, &cur);
    if (!NT_SUCCESS(s)) return s;
    if (!c->Started) {
        UCHAR si[2];
        s = RegRead(c, MT6375_BM, BM_SYSTEM_INFO, si, 2);
        if (!NT_SUCCESS(s)) return s;
        c->Soc0 = (LONG)(((ULONG)si[0] | (ULONG)si[1] << 8) >> 9);
        if (c->Soc0 > 100) c->Soc0 = 100;
        c->Car0 = car;
        c->Started = TRUE;
    }
    {
        LONGLONG dPah = (LONGLONG)(car - c->Car0) * CAR_PAH;
        LONGLONG t = (LONGLONG)c->Soc0 * 10 + dPah / (FULL_UAH * 1000);
        if (t < 0) t = 0;
        if (t > 1000) t = 1000;
        *socTenths = (LONG)t;
    }
    *curMa = cur;
    *online = NT_SUCCESS(RegRead(c, MT6375_PMU, PMU_CHG_STAT0, &top1, 1)) && (top1 & 0x01);
    if (*online && cur >= 0 && cur < 60 && *socTenths >= 980) *socTenths = 1000;
    return STATUS_SUCCESS;
}

static NTSTATUS QueryTag(PVOID Context, PULONG BatteryTag)
{
    PDEVCTX c = (PDEVCTX)Context;
    *BatteryTag = c->Tag;
    return c->Tag == BATTERY_TAG_INVALID ? STATUS_NO_SUCH_DEVICE : STATUS_SUCCESS;
}

static NTSTATUS PutString(PCWSTR s, PVOID Buffer, ULONG Len, PULONG Ret)
{
    ULONG n = (ULONG)((wcslen(s) + 1) * sizeof(WCHAR));
    *Ret = n;
    if (Len < n) return STATUS_BUFFER_TOO_SMALL;
    RtlCopyMemory(Buffer, s, n);
    return STATUS_SUCCESS;
}

static NTSTATUS QueryInformation(PVOID Context, ULONG BatteryTag, BATTERY_QUERY_INFORMATION_LEVEL Level, LONG AtRate,
                                 PVOID Buffer, ULONG BufferLength, PULONG ReturnedLength)
{
    PDEVCTX c = (PDEVCTX)Context;
    UNREFERENCED_PARAMETER(AtRate);
    *ReturnedLength = 0;
    if (BatteryTag != c->Tag) return STATUS_NO_SUCH_DEVICE;
    switch (Level) {
    case BatteryInformation: {
        BATTERY_INFORMATION bi;
        RtlZeroMemory(&bi, sizeof(bi));
        bi.Capabilities = BATTERY_SYSTEM_BATTERY;
        bi.Technology = 1;
        RtlCopyMemory(bi.Chemistry, "LION", 4);
        bi.DesignedCapacity = FULL_MWH;
        bi.FullChargedCapacity = FULL_MWH;
        bi.DefaultAlert1 = FULL_MWH * 7 / 100;
        bi.DefaultAlert2 = FULL_MWH * 4 / 100;
        *ReturnedLength = sizeof(bi);
        if (BufferLength < sizeof(bi)) return STATUS_BUFFER_TOO_SMALL;
        RtlCopyMemory(Buffer, &bi, sizeof(bi));
        return STATUS_SUCCESS;
    }
    case BatteryEstimatedTime: {
        ULONG secs = BATTERY_UNKNOWN_TIME;
        if (!c->Online && c->LastCurrentMa < -20) {
            LONGLONG mwh = (LONGLONG)c->LastSocTenths * FULL_MWH / 1000;
            LONGLONG mw = (LONGLONG)(-c->LastCurrentMa) * NOMINAL_MV / 1000;
            secs = (ULONG)(mwh * 3600 / mw);
        }
        *ReturnedLength = sizeof(ULONG);
        if (BufferLength < sizeof(ULONG)) return STATUS_BUFFER_TOO_SMALL;
        *(PULONG)Buffer = secs;
        return STATUS_SUCCESS;
    }
    case BatteryDeviceName:       return PutString(L"MT6375 battery", Buffer, BufferLength, ReturnedLength);
    case BatteryManufactureName:  return PutString(L"Motorola", Buffer, BufferLength, ReturnedLength);
    case BatteryUniqueID:         return PutString(L"cancunn-bat0", Buffer, BufferLength, ReturnedLength);
    default:                      return STATUS_INVALID_DEVICE_REQUEST;
    }
}

static NTSTATUS QueryStatus(PVOID Context, ULONG BatteryTag, PBATTERY_STATUS BatteryStatus)
{
    PDEVCTX  c = (PDEVCTX)Context;
    LONG     soc, cur;
    BOOLEAN  online;
    NTSTATUS s;
    if (BatteryTag != c->Tag) return STATUS_NO_SUCH_DEVICE;
    WdfWaitLockAcquire(c->Lock, NULL);
    s = Measure(c, &soc, &cur, &online);
    if (NT_SUCCESS(s)) { c->LastSocTenths = soc; c->LastCurrentMa = cur; c->Online = online; }
    WdfWaitLockRelease(c->Lock);
    RtlZeroMemory(BatteryStatus, sizeof(*BatteryStatus));
    if (!NT_SUCCESS(s)) {
        BatteryStatus->Capacity = BATTERY_UNKNOWN_CAPACITY;
        BatteryStatus->Voltage = BATTERY_UNKNOWN_VOLTAGE;
        BatteryStatus->Rate = BATTERY_UNKNOWN_RATE;
        return STATUS_SUCCESS;
    }
    if (online) BatteryStatus->PowerState |= BATTERY_POWER_ON_LINE;
    if (cur > 20) BatteryStatus->PowerState |= BATTERY_CHARGING;
    else if (cur < -20 && !online) BatteryStatus->PowerState |= BATTERY_DISCHARGING;
    if (soc <= 40) BatteryStatus->PowerState |= BATTERY_CRITICAL;
    BatteryStatus->Capacity = (ULONG)((LONGLONG)soc * FULL_MWH / 1000);
    BatteryStatus->Voltage = (ULONG)NOMINAL_MV;
    BatteryStatus->Rate = (LONG)((LONGLONG)cur * NOMINAL_MV / 1000);
    return STATUS_SUCCESS;
}

static NTSTATUS SetStatusNotify(PVOID Context, ULONG BatteryTag, PBATTERY_NOTIFY BatteryNotify)
{
    PDEVCTX c = (PDEVCTX)Context;
    UNREFERENCED_PARAMETER(BatteryNotify);
    return BatteryTag == c->Tag ? STATUS_SUCCESS : STATUS_NO_SUCH_DEVICE;
}

static NTSTATUS DisableStatusNotify(PVOID Context) { UNREFERENCED_PARAMETER(Context); return STATUS_SUCCESS; }

static NTSTATUS SetInformation(PVOID Context, ULONG BatteryTag, BATTERY_SET_INFORMATION_LEVEL Level, PVOID Buffer)
{
    UNREFERENCED_PARAMETER(Context); UNREFERENCED_PARAMETER(BatteryTag);
    UNREFERENCED_PARAMETER(Level); UNREFERENCED_PARAMETER(Buffer);
    return STATUS_NOT_SUPPORTED;
}

static VOID EvtTimer(WDFTIMER Timer)
{
    PDEVCTX c = Ctx(WdfTimerGetParentObject(Timer));
    if (c->ClassHandle) BatteryClassStatusNotify(c->ClassHandle);
}

static NTSTATUS EvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    PDEVCTX c = Ctx(Device);
    ULONG   i;
    UNREFERENCED_PARAMETER(Raw);
    for (i = 0; i < WdfCmResourceListGetCount(Translated); i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
        if (d->Type == CmResourceTypeMemory && c->I2c == NULL) {
            c->I2c = (volatile UCHAR *)MmMapIoSpaceEx(d->u.Memory.Start, d->u.Memory.Length, PAGE_READWRITE | PAGE_NOCACHE);
        }
    }
    return c->I2c ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}

static NTSTATUS EvtReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    PDEVCTX c = Ctx(Device);
    UNREFERENCED_PARAMETER(Translated);
    if (c->I2c) { MmUnmapIoSpace((PVOID)c->I2c, PAGE_SIZE); c->I2c = NULL; }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtSelfManagedIoInit(WDFDEVICE Device)
{
    PDEVCTX               c = Ctx(Device);
    BATTERY_MINIPORT_INFO mi;
    NTSTATUS              s;
    RtlZeroMemory(&mi, sizeof(mi));
    mi.MajorVersion = BATTERY_CLASS_MAJOR_VERSION;
    mi.MinorVersion = BATTERY_CLASS_MINOR_VERSION;
    mi.Context = c;
    mi.QueryTag = QueryTag;
    mi.QueryInformation = QueryInformation;
    mi.SetInformation = SetInformation;
    mi.QueryStatus = QueryStatus;
    mi.SetStatusNotify = SetStatusNotify;
    mi.DisableStatusNotify = DisableStatusNotify;
    mi.Pdo = WdfDeviceWdmGetPhysicalDevice(Device);
    mi.DeviceName = NULL;
    c->Tag = 1;
    s = BatteryClassInitializeDevice(&mi, &c->ClassHandle);
    if (NT_SUCCESS(s)) WdfTimerStart(c->Timer, WDF_REL_TIMEOUT_IN_SEC(10));
    return s;
}

static VOID EvtSelfManagedIoCleanup(WDFDEVICE Device)
{
    PDEVCTX c = Ctx(Device);
    WdfTimerStop(c->Timer, TRUE);
    if (c->ClassHandle) { BatteryClassUnload(c->ClassHandle); c->ClassHandle = NULL; }
}

static NTSTATUS EvtWdmDeviceControl(WDFDEVICE Device, PIRP Irp)
{
    PDEVCTX  c = Ctx(Device);
    NTSTATUS s = STATUS_NOT_SUPPORTED;
    if (c->ClassHandle) s = BatteryClassIoctl(c->ClassHandle, Irp);
    if (s == STATUS_NOT_SUPPORTED) {
        IoSkipCurrentIrpStackLocation(Irp);
        s = WdfDeviceWdmDispatchPreprocessedIrp(Device, Irp);
    }
    return s;
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES        attr;
    WDF_TIMER_CONFIG             tc;
    WDFDEVICE                    dev;
    PDEVCTX                      c;
    NTSTATUS                     s;
    UCHAR                        minor = IRP_MJ_DEVICE_CONTROL;
    UNREFERENCED_PARAMETER(Driver);

    WdfDeviceInitSetPowerPolicyOwnership(Init, TRUE);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = EvtReleaseHardware;
    pnp.EvtDeviceSelfManagedIoInit = EvtSelfManagedIoInit;
    pnp.EvtDeviceSelfManagedIoCleanup = EvtSelfManagedIoCleanup;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);
    s = WdfDeviceInitAssignWdmIrpPreprocessCallback(Init, EvtWdmDeviceControl, IRP_MJ_DEVICE_CONTROL, &minor, 0);
    if (!NT_SUCCESS(s)) return s;

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, DEVCTX);
    s = WdfDeviceCreate(&Init, &attr, &dev);
    if (!NT_SUCCESS(s)) return s;
    c = Ctx(dev);
    c->Device = dev;
    c->Tag = BATTERY_TAG_INVALID;
    s = WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &c->Lock);
    if (!NT_SUCCESS(s)) return s;
    WDF_TIMER_CONFIG_INIT_PERIODIC(&tc, EvtTimer, 10000);
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = dev;
    return WdfTimerCreate(&tc, &attr, &c->Timer);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}

