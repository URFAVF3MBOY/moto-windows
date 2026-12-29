// Copyright (c) Microsoft Corporation.  All rights reserved.
#include "precomp.h"

#include "device.h"
#include "driver.h"
#include "driver.tmh"

NTSTATUS DriverEntry(
    _In_ PDRIVER_OBJECT driverObject, 
    _In_ PUNICODE_STRING registryPath)
{
    NTSTATUS status = STATUS_SUCCESS;
    WDF_DRIVER_CONFIG driverConfig{};
    WDF_OBJECT_ATTRIBUTES attributes;

    WPP_INIT_TRACING(driverObject, registryPath);
    
    TraceEntry();

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.EvtCleanupCallback = EvtWifiDriverContextCleanup;

    WDF_DRIVER_CONFIG_INIT(&driverConfig, EvtWifiDriverDeviceAdd);
    driverConfig.DriverPoolTag = WIFI_DRIVER_DEFAULT_POOL_TAG;

    status = WdfDriverCreate(driverObject, registryPath, &attributes, &driverConfig, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status))
    {
        WFCError("WdfDriverCreate failed %!STATUS!", status);
        WPP_CLEANUP(driverObject);
        return status;
    }

    TraceExit(status);

    return status;
}

NTSTATUS EvtWifiDriverDeviceAdd(_In_ WDFDRIVER driver, _Inout_ PWDFDEVICE_INIT deviceInit)
{
    UNREFERENCED_PARAMETER(driver);

    TraceEntry();

    NTSTATUS status = STATUS_SUCCESS;

    status = NetDeviceInitConfig(deviceInit);
    if (!NT_SUCCESS(status))
    {
        WFCError("NetDeviceInitConfig failed, status=0x%x", status);
        goto Exit;
    }

    status = WifiDeviceInitConfig(deviceInit);
    if (!NT_SUCCESS(status))
    {
        WFCError("WifiDeviceInitConfig failed, status=0x%x", status);
        goto Exit;
    }

    WDF_PNPPOWER_EVENT_CALLBACKS pnpPowerCallbacks;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpPowerCallbacks);
    pnpPowerCallbacks.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
    pnpPowerCallbacks.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(deviceInit, &pnpPowerCallbacks);

    
    WDFDEVICE wdfIhvDevice{};
    WDF_OBJECT_ATTRIBUTES ihvDeviceAttributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&ihvDeviceAttributes, WIFI_IHV_DEVICE_CONTEXT);

    status = WdfDeviceCreate(&deviceInit, &ihvDeviceAttributes, &wdfIhvDevice);
    if (!NT_SUCCESS(status))
    {
        WFCError("WdfDeviceCreate failed, status=0x%x", status);
        goto Exit;
    }
    
    status = WdfDeviceCreateDeviceInterface(wdfIhvDevice, &GUID_WIFICX_SAMPLE_CLIENT_INTERFACE, nullptr);
    if (!NT_SUCCESS(status))
    {
        WFCError("WdfDeviceCreateDeviceInterface failed with status=0x%x", status);
        goto Exit;
    }

    WIFI_DEVICE_CONFIG wifiDeviceConfig;
    WIFI_DEVICE_CONFIG_INIT(
        &wifiDeviceConfig,
        WDI_VERSION_LATEST,
        EvtWifiDeviceSendCommand,
        EvtWifiDeviceCreateAdapter,
        EvtWifiDeviceCreateWifiDirectDevice);

    status = WifiDeviceInitialize(wdfIhvDevice, &wifiDeviceConfig);
    if (!NT_SUCCESS(status))
    {
        WFCError("WifiDeviceInitialize failed, status=0x%x", status);
        goto Exit;
    }

    auto deviceIhvContext = WifiGetIhvDeviceContext(wdfIhvDevice);
    deviceIhvContext->WdfDevice = wdfIhvDevice;
    deviceIhvContext->WdfTriageInfoPtr = WdfGetTriageInfo();

    deviceIhvContext->TlvContext.AllocationContext = 0;
    deviceIhvContext->TlvContext.PeerVersion = WifiDeviceGetOsWdiVersion(wdfIhvDevice);

Exit:
    TraceExit(status);
    return status;
}

void EvtWifiDriverContextCleanup(_In_ WDFOBJECT DriverObject)
{
#ifndef _KERNEL_MODE
    UNREFERENCED_PARAMETER(DriverObject);
#endif

    WPP_CLEANUP(WdfDriverWdmGetDriverObject(static_cast<WDFDRIVER>(DriverObject)));
}
