/* SPDX-License-Identifier: MIT */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d11_1.h>
#include <dxgi.h>
#include <stdio.h>
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    IDXGIFactory1 *f; IDXGIAdapter1 *a, *pick = NULL;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f))) return 1;
    for (UINT i = 0; IDXGIFactory1_EnumAdapters1(f, i, &a) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 d;
        IDXGIAdapter1_GetDesc1(a, &d);
        if (!pick && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) { pick = a; printf("adapter %ls\n", d.Description); }
    }
    ID3D11Device *dev = NULL; ID3D11DeviceContext *ctx = NULL; D3D_FEATURE_LEVEL fl = 0;
    HRESULT hr = D3D11CreateDevice((IDXGIAdapter *)pick, D3D_DRIVER_TYPE_UNKNOWN, NULL,
                                   D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0,
                                   D3D11_SDK_VERSION, &dev, &fl, &ctx);
    printf("device %08lx level %x\n", hr, fl);
    if (FAILED(hr)) {
        hr = D3D11CreateDevice((IDXGIAdapter *)pick, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx);
        printf("without video: %08lx level %x\n", hr, fl);
        if (FAILED(hr)) return 1;
    }
    D3D11_FEATURE_DATA_D3D11_OPTIONS o = { 0 };
    hr = ID3D11Device_CheckFeatureSupport(dev, D3D11_FEATURE_D3D11_OPTIONS, &o, sizeof o);
    printf("options %08lx: discard %d clearview %d cb offsets %d partial %d no-overwrite %d\n", hr, o.DiscardAPIsSeenByDriver,
           o.ClearView, o.ConstantBufferOffsetting, o.ConstantBufferPartialUpdate, o.MapNoOverwriteOnDynamicConstantBuffer);
    UINT s = 0; hr = ID3D11Device_CheckFormatSupport(dev, DXGI_FORMAT_NV12, &s); printf("NV12 %08lx support %08x\n", hr, s);
    ID3D11VideoDevice *v = NULL;
    hr = ID3D11Device_QueryInterface(dev, &IID_ID3D11VideoDevice, (void **)&v);
    printf("video device %08lx\n", hr);
    if (FAILED(hr)) return 2;
    UINT n = ID3D11VideoDevice_GetVideoDecoderProfileCount(v);
    printf("%u profiles\n", n);
    for (UINT i = 0; i < n; i++) {
        GUID g; BOOL ok = 0; UINT c = 0;
        ID3D11VideoDevice_GetVideoDecoderProfile(v, i, &g);
        ID3D11VideoDevice_CheckVideoDecoderFormat(v, &g, DXGI_FORMAT_NV12, &ok);
        D3D11_VIDEO_DECODER_DESC d = { g, 1280, 720, DXGI_FORMAT_NV12 };
        hr = ID3D11VideoDevice_GetVideoDecoderConfigCount(v, &d, &c);
        printf("%08lx-%04x: NV12 %d, configs %u (%08lx)\n", g.Data1, g.Data2, ok, c, hr);
        for (UINT k = 0; k < c; k++) {
            D3D11_VIDEO_DECODER_CONFIG cf; ID3D11VideoDecoder *dec = NULL;
            hr = ID3D11VideoDevice_GetVideoDecoderConfig(v, &d, k, &cf);
            printf("  config %u: %08lx raw %u buffers %u\n", k, hr, cf.ConfigBitstreamRaw, cf.ConfigMinRenderTargetBuffCount);
            hr = ID3D11VideoDevice_CreateVideoDecoder(v, &d, &cf, &dec);
            printf("  decoder %08lx\n", hr);
        }
    }
    return 0;
}
