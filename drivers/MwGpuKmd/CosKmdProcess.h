#pragma once

struct CosKmdProcess
{
    int m_dummy;
    PVOID m_memCtx;
    volatile LONG m_mwContexts;
    volatile LONG m_mwMade, m_mwDevices, m_mwDevicesMade;
    BOOLEAN m_mwKept;
};

