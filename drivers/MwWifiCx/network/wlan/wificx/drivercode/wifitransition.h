// Copyright (C) Microsoft Corporation. All rights reserved.
#pragma once
#include "precomp.h"
#include "wifiHAL.h"
#include "wifirequest.h"

struct TransitionContext
{
    WDFDEVICE Device;
    PWIFI_IHV_DEVICE_CONTEXT DevCtx;
    WIFIREQUEST WifiRequest;
    PWDI_MESSAGE_HEADER Header;
    void* RawBuffer;
    UINT InLen;
    UINT OutLen;
};

NTSTATUS RunTransitionByMessage(TransitionContext& ctx, UINT16 messageId);