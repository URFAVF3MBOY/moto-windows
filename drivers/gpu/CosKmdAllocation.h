#pragma once

struct CosKmdAllocation : public CosAllocationExchange
{
    volatile LONG64 m_mwAperturePage;
    volatile LONG   m_mwScreen;
    volatile LONG   m_mwScreenPages;
    volatile LONG64 m_mwWaitPa, m_mwWaitValue;
};

struct CosKmdDeviceAllocation
{
    D3DKMT_HANDLE       m_hKMAllocation;
    CosKmdAllocation   *m_pCosKmdAllocation;
};
