/*
 * d3d11test: Direct3D 11 on the PowerVR adapter (MwGpuKmd + its user-mode driver MwGpuUmd.dll). Lists the DXGI
 * adapters, creates a device on the PowerVR one (or the one named), prints the feature level, clears a 64x64
 * render target, draws a triangle with shaders compiled at run time (d3dcompiler_47.dll) and reads both back
 * through a staging texture.
 *   d3d11test.exe [adapter index]
 * SPDX-License-Identifier: MIT
 */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

static const char g_hlsl[] =
    "float4 vs(float2 p : POSITION) : SV_Position { return float4(p, 0.0, 1.0); }\n"
    "float4 ps() : SV_Target { return float4(1.0, 0.0, 0.0, 1.0); }\n";

static ID3DBlob *compile(const char *entry, const char *target)
{
    ID3DBlob *b = NULL, *err = NULL;
    HRESULT hr = D3DCompile(g_hlsl, sizeof(g_hlsl) - 1, "tri", NULL, NULL, entry, target, 0, 0, &b, &err);
    if (FAILED(hr)) printf("D3DCompile %s: %08lx %s\n", entry, hr, err ? (char *)ID3D10Blob_GetBufferPointer(err) : "");
    return b;
}

static const char *fl_name(D3D_FEATURE_LEVEL f)
{
    switch (f) {
    case D3D_FEATURE_LEVEL_11_1: return "11_1"; case D3D_FEATURE_LEVEL_11_0: return "11_0";
    case D3D_FEATURE_LEVEL_10_1: return "10_1"; case D3D_FEATURE_LEVEL_10_0: return "10_0";
    case D3D_FEATURE_LEVEL_9_3: return "9_3"; case D3D_FEATURE_LEVEL_9_2: return "9_2"; case D3D_FEATURE_LEVEL_9_1: return "9_1";
    default: return "?";
    }
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    IDXGIFactory1 *f = NULL;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f))) { printf("CreateDXGIFactory1 failed\n"); return 1; }
    IDXGIAdapter1 *pick = NULL;
    int want = argc > 1 ? atoi(argv[1]) : -1;
    UINT cflags = argc > 2 ? (UINT)strtoul(argv[2], NULL, 0) : 0;
    IDXGIAdapter1 *a;
    for (UINT i = 0; IDXGIFactory1_EnumAdapters1(f, i, &a) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 d;
        IDXGIAdapter1_GetDesc1(a, &d);
        printf("adapter %u: \"%ls\" vendor %04x device %04x luid %08lx:%08lx flags %x, dedicated %zu MB, shared %zu MB\n",
               i, d.Description, d.VendorId, d.DeviceId, d.AdapterLuid.HighPart, d.AdapterLuid.LowPart, d.Flags,
               d.DedicatedVideoMemory >> 20, d.SharedSystemMemory >> 20);
        if ((want < 0 && wcsstr(d.Description, L"PowerVR")) || (int)i == want) { if (pick) IDXGIAdapter1_Release(pick); pick = a; }
        else IDXGIAdapter1_Release(a);
    }
    if (!pick) { printf("no PowerVR adapter\n"); return 1; }
    static const D3D_FEATURE_LEVEL fls[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3, D3D_FEATURE_LEVEL_9_2, D3D_FEATURE_LEVEL_9_1 };
    ID3D11Device *dev = NULL; ID3D11DeviceContext *ctx = NULL; D3D_FEATURE_LEVEL got = 0;
    HRESULT hr = D3D11CreateDevice((IDXGIAdapter *)pick, D3D_DRIVER_TYPE_UNKNOWN, NULL, cflags, fls, ARRAYSIZE(fls),
                                   D3D11_SDK_VERSION, &dev, &got, &ctx);
    if (hr == E_INVALIDARG)
        hr = D3D11CreateDevice((IDXGIAdapter *)pick, D3D_DRIVER_TYPE_UNKNOWN, NULL, cflags, fls + 1, ARRAYSIZE(fls) - 1,
                               D3D11_SDK_VERSION, &dev, &got, &ctx);
    printf("D3D11CreateDevice: %08lx, feature level %s\n", hr, fl_name(got));
    printf("loaded: MwGpuUmd.dll %s, vulkan-1.dll %s, pvr_vk.dll %s\n", GetModuleHandleA("MwGpuUmd.dll") ? "yes" : "no",
           GetModuleHandleA("vulkan-1.dll") ? "yes" : "no", GetModuleHandleA("pvr_vk.dll") ? "yes" : "no");
    if (FAILED(hr)) return 1;

    D3D11_TEXTURE2D_DESC td = { 64, 64, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0 };
    ID3D11Texture2D *rt = NULL, *st = NULL; ID3D11RenderTargetView *rtv = NULL;
    hr = ID3D11Device_CreateTexture2D(dev, &td, NULL, &rt);
    printf("render target: %08lx\n", hr);
    if (FAILED(hr)) return 1;
    hr = ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)rt, NULL, &rtv);
    printf("view: %08lx\n", hr);
    if (FAILED(hr)) return 1;
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = ID3D11Device_CreateTexture2D(dev, &td, NULL, &st);
    printf("staging: %08lx\n", hr);
    if (FAILED(hr)) return 1;
    const float col[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
    ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, col);
    ID3DBlob *vsb = compile("vs", "vs_4_0"), *psb = compile("ps", "ps_4_0");
    ID3D11VertexShader *vs = NULL; ID3D11PixelShader *ps = NULL;
    if (!vsb || !psb) return 1;
    hr = ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), NULL, &vs);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb), NULL, &ps);
    printf("shaders: %08lx\n", hr);
    if (FAILED(hr)) return 1;
    static const float verts[6] = { -0.5f, -0.5f, 0.0f, 0.6f, 0.5f, -0.5f };
    D3D11_BUFFER_DESC bd = { sizeof(verts), D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0 };
    D3D11_SUBRESOURCE_DATA sd = { verts, 0, 0 };
    ID3D11Buffer *vb = NULL; ID3D11InputLayout *il = NULL; ID3D11RasterizerState *rs = NULL;
    D3D11_INPUT_ELEMENT_DESC ie = { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
    D3D11_RASTERIZER_DESC rd = { D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0.0f, 0.0f, TRUE, FALSE, FALSE, FALSE };
    hr = ID3D11Device_CreateBuffer(dev, &bd, &sd, &vb);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateInputLayout(dev, &ie, 1, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), &il);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRasterizerState(dev, &rd, &rs);
    printf("vertex buffer, layout, rasterizer: %08lx\n", hr);
    if (FAILED(hr)) return 1;
    UINT stride = 8, off = 0;
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &vb, &stride, &off);
    ID3D11DeviceContext_IASetInputLayout(ctx, il);
    ID3D11DeviceContext_RSSetState(ctx, rs);
    D3D11_VIEWPORT vp = { 0, 0, 64, 64, 0, 1 };
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)rt);
    D3D11_MAPPED_SUBRESOURCE m;
    hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m);
    printf("map: %08lx\n", hr);
    if (FAILED(hr)) return 1;
    unsigned px = *(unsigned *)m.pData, px2 = *(unsigned *)((char *)m.pData + 32 * m.RowPitch + 32 * 4);
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
    printf("pixels: corner %08x (want ffbf8040, the clear), centre %08x (want ff0000ff, the triangle)\n", px, px2);
    printf(px == 0xffbf8040 && px2 == 0xff0000ff ? "D3D11 clear + triangle on the PowerVR adapter: OK\n" : "D3D11 clear + triangle: WRONG\n");
    return 0;
}
