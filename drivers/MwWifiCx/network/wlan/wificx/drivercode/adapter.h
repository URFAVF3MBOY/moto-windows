// Copyright (C) Microsoft Corporation. All rights reserved.
#pragma once
#include "device.h"
#include "netvadapter.h"

#define MaxNumOfPeers 1

typedef struct _WIFI_IHV_NETADAPTER_CONTEXT
{
    PWIFI_IHV_DEVICE_CONTEXT WifiDeviceContext;
    NETADAPTER NetAdapter;
} WIFI_IHV_NETADAPTER_CONTEXT, * PWIFI_IHV_NETADAPTER_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(WIFI_IHV_NETADAPTER_CONTEXT, WifiGetIhvNetAdapterContext);

class WifiNetvAdapter : public NetvAdapter
{
public:
    WifiNetvAdapter(NETADAPTER Handle, WDFDEVICE Device);

    NTSTATUS
        Initialize();

    NTSTATUS
        AdapterStart();

    NTSTATUS
        CreateRxQueue(NETRXQUEUE_INIT* NetRxQueueInit);

    NTSTATUS
        CreateTxQueue(NETTXQUEUE_INIT* NetTxQueueInit);

    void Destroy(void);

    bool CanReportWifiWakeSourceTypeClientDriverDiagnostic;

};

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(WifiNetvAdapter, WifiNetvAdapterGetContext);