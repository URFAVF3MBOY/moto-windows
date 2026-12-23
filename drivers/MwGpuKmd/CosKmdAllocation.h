#pragma once

struct CosKmdAllocation : public CosAllocationExchange
{
    volatile LONG64 m_mwAperturePage;
};

struct CosKmdDeviceAllocation
{
    D3DKMT_HANDLE       m_hKMAllocation;
    CosKmdAllocation   *m_pCosKmdAllocation;
};
