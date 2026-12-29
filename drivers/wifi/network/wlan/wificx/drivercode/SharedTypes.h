// Copyright (C) Microsoft Corporation. All rights reserved.
#pragma once

#include "precomp.h"
#include <initguid.h>

DEFINE_GUID(GUID_WIFICX_SAMPLE_CLIENT_INTERFACE, 0xbb67559a, 0x06f6, 0x4eb0, 0x81, 0xe9, 0x21, 0xfd, 0xc3, 0xb6, 0x0e, 0xfb);
#define WIFI_DRIVER_DEFAULT_POOL_TAG 'shiW'

DEFINE_GUID(GUID_OEM_SAMPLE_DEVICE_SERVICE,
    0x2d6f9a14, 0x3a1d, 0x4f0a, 0x9b, 0x7e, 0x1c, 0x2e, 0x3a, 0x4b, 0x5c, 0x6d);

#define OEM_DEVICE_SERVICE_OPCODE_HELLO   0x00000001

#define OEM_DEVICE_SERVICE_REQUEST_STRING   "Hello, My Driver"
#define OEM_DEVICE_SERVICE_RESPONSE_STRING  "Nice to meet you, My OEM"