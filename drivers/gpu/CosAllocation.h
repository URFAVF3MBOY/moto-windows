#pragma once

#pragma warning(disable : 4201)

#include <wingdi.h>
#include <d3d10umddi.h>
#include <d3d12umddi.h>

enum CosHwLayout
{
    Linear,
    Tiled
};

enum CosHwFormat
{
    X565d,
    X8888,
    X565,
    X32,
    X16,
    X8,
    D24S8
};

#define MW_SCAN_MARK 0x6E616373u

struct CosAllocationExchange
{
    static const int kMagic = 'caex';

    UINT                    m_magic;

    D3D10DDIRESOURCE_TYPE   m_resourceDimension;

    D3D10DDI_MIPINFO        m_mip0Info;
    UINT                    m_usage;
    UINT                    m_bindFlags;
    UINT                    m_mapFlags;
    UINT                    m_miscFlags;
    DXGI_FORMAT             m_format;
    DXGI_SAMPLE_DESC        m_sampleDesc;
    UINT                    m_mipLevels;
    UINT                    m_arraySize;

    bool                    m_isPrimary;
    DXGI_DDI_PRIMARY_DESC   m_primaryDesc;

    CosHwLayout             m_hwLayout;
    UINT                    m_hwWidthPixels;
    UINT                    m_hwHeightPixels;
    UINT                    m_hwSizeBytes;

    bool                    m_shared;
    bool                    m_cpuVisible;
    UINT64                  m_dataSize;
    D3D12DDI_TEXTURE_LAYOUT m_textureLayout;
};

struct CosAllocationGroupExchange
{
    int     m_dummy;
};

