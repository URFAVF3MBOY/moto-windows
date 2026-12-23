//
// Copyright (C) Microsoft. All rights reserved.
//

#include "CosKmd.h"

#include "CosKmdLogging.h"
#include "MwLog.h"

namespace {

    bool cosLogIsDebuggerPresent (
        bool Refresh = false
        ) throw ()
    {
        //
        // NOTE: we do not care about possible multithreading issues here as in
        // the worst case we will refresh debuggers status more than once. Such
        // negligible side-effect doesn't warrant complexity and performance "tax"
        // associated with "proper" synchronization...
        //
        static bool debuggerPresenceInitialized = false;

        if (!debuggerPresenceInitialized) {
            KdRefreshDebuggerNotPresent();
            debuggerPresenceInitialized = true;
        } else if (Refresh != false) {
            KdRefreshDebuggerNotPresent();
        }

        return (KD_DEBUGGER_ENABLED && !KD_DEBUGGER_NOT_PRESENT);
    }

}

int _CosLogBugcheck (
    ULONG Level
    )
{
    MwLog("MwGpuKmd: critical error (level %u) from %p, not bugchecking\n", Level, _ReturnAddress());
    return 1;
}

int _CosLogDebug (
    ULONG Level
    )
{
    static PCSTR levelDescriptions[] = {
        "[%s]",
        "critical error",
        "noncritical error",
        "warning",
        "information",
        "trace"
    };

    volatile void* returnAddress = _ReturnAddress();
    volatile PCSTR levelDescriptionSz =
        levelDescriptions[(Level < ARRAYSIZE(levelDescriptions)) ? Level : 0];
    DbgPrintEx(
        DPFLTR_DEFAULT_ID,
        DPFLTR_ERROR_LEVEL,
        "\n*** COSDOD %s detected @%p.\n",
        levelDescriptionSz,
        returnAddress);

    if (!cosLogIsDebuggerPresent(false)) return 1;

    for (;;) {
        char response[2] = {0};
        DbgPrompt(
            "Break to debug, Ignore, ignore All (bi)? ",
            response,
            sizeof(response));

        if ((response[0] == 'B') || (response[0] == 'b')) {
            break;
        } else if ((response[0] == 'I') || (response[0] == 'i')) {
            break;
        }
    }

    return 1;
}

