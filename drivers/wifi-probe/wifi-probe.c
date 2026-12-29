#include <ntddk.h>
#include <wdf.h>
#include "MwConnsys.h"

static VOID BringUpThread(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    MwConnsysStart(TRUE);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NTSTATUS EvtPrepareHardware(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST xlat)
{
    HANDLE thread;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(dev);
    UNREFERENCED_PARAMETER(raw);
    UNREFERENCED_PARAMETER(xlat);
    st = MwConnsysMap();
    if (!NT_SUCCESS(st)) {
        return st;
    }
    MwLog(1, "wifi-probe: driver start\n");
    st = PsCreateSystemThread(&thread, THREAD_ALL_ACCESS, NULL, NULL, NULL, BringUpThread, NULL);
    if (NT_SUCCESS(st)) {
        ZwClose(thread);
    } else {
        MwLog(2, "wifi-probe: thread %x\n", st);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDFDEVICE dev;
    UNREFERENCED_PARAMETER(drv);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    return WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &dev);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    return WdfDriverCreate(drv, reg, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
