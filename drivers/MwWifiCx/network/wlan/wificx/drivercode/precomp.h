// Copyright (C) Microsoft Corporation. All rights reserved.
#pragma once

#ifdef _KERNEL_MODE
    #include <ntddk.h>
#else
    #include <windows.h>
    #include <ndis/types.h>
    #include <ndis/status.h>
    #include <ntddndis.h>
#endif
#include <wdf.h>

#include <netadaptercx.h>
#include <netiodef.h>

#include <wificx.h>
#include "umkmfusion.h"
#include "MwConnsys.h"
#include "dot11wificxintf.h"
#include "dot11wificxtypes.hpp"
#include "TLVGeneratorParser.hpp"
#include "SharedTypes.h"

#include "trace.h"

inline void* operator new(size_t, void* p) noexcept { return p; }
inline void  operator delete(void*, void*) noexcept { }
