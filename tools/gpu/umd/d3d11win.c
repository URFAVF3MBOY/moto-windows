/*
 * d3d11win: Direct3D 11 in a window on the PowerVR adapter. A DXGI swap chain, a spinning triangle with per-vertex
 * colours over a slowly changing background, presented every frame; prints frames per second.
 *   d3d11win.exe [seconds (default 20)] [adapter index] [-vsync] [-nomap] [-nopresent]
 * -nomap keeps the rotation fixed (no constant buffer update), -nopresent draws without presenting (debugging).
 * Output (when started without a console) goes to C:\mwgpu\logs\d3d11win.log.
 * SPDX-License-Identifier: MIT
 */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "user32.lib")

static FILE *g_log;
#define LOG(...) do { fprintf(g_log, __VA_ARGS__); fflush(g_log); } while (0)

static const char g_hlsl[] =
    "cbuffer c : register(b0) { float4 rot; };\n"
    "struct v2p { float4 pos : SV_Position; float4 col : COLOR; };\n"
    "v2p vs(float2 p : POSITION, float4 c : COLOR) {\n"
    "  v2p o; float2 r = float2(p.x * rot.x - p.y * rot.y, p.x * rot.y + p.y * rot.x);\n"
    "  o.pos = float4(r.x / rot.z, r.y, 0.0, 1.0); o.col = c; return o; }\n"
    "float4 ps(v2p i) : SV_Target { return i.col; }\n";

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    if (m == WM_KEYDOWN && w == VK_ESCAPE) { DestroyWindow(h); return 0; }
    return DefWindowProcW(h, m, w, l);
}

static ID3DBlob *compile(const char *entry, const char *target)
{
    ID3DBlob *b = NULL, *err = NULL;
    HRESULT hr = D3DCompile(g_hlsl, sizeof(g_hlsl) - 1, "win", NULL, NULL, entry, target, 0, 0, &b, &err);
    if (FAILED(hr)) LOG("D3DCompile %s: %08lx %s\n", entry, hr, err ? (char *)ID3D10Blob_GetBufferPointer(err) : "");
    return b;
}

int main(int argc, char **argv)
{
    double secs = 20; int want = -1, vsync = 0, nomap = 0, nopresent = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-vsync")) vsync = 1;
        else if (!strcmp(argv[i], "-nomap")) nomap = 1;
        else if (!strcmp(argv[i], "-nopresent")) nopresent = 1;
        else if (i == 1) secs = atof(argv[i]);
        else want = atoi(argv[i]);
    }
    g_log = GetStdHandle(STD_OUTPUT_HANDLE) && GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) != FILE_TYPE_UNKNOWN
            ? stdout : fopen("C:\\mwgpu\\logs\\d3d11win.log", "w");
    if (!g_log) g_log = stdout;

    IDXGIFactory1 *f = NULL; IDXGIAdapter1 *pick = NULL, *a;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f))) { LOG("CreateDXGIFactory1 failed\n"); return 1; }
    for (UINT i = 0; IDXGIFactory1_EnumAdapters1(f, i, &a) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 d; IDXGIAdapter1_GetDesc1(a, &d);
        if ((want < 0 && wcsstr(d.Description, L"PowerVR")) || (int)i == want) { LOG("adapter %u: %ls\n", i, d.Description); pick = a; break; }
        IDXGIAdapter1_Release(a);
    }
    if (!pick) { LOG("no adapter\n"); return 1; }

    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"d3d11win";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassW(&wc);
    RECT rc = { 0, 0, 800, 600 };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST, L"d3d11win", L"D3D11 on PowerVR (d3d11win)", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                100, 100, rc.right - rc.left, rc.bottom - rc.top, NULL, NULL, wc.hInstance, NULL);
    if (!hwnd) { LOG("CreateWindow failed %lu\n", GetLastError()); return 1; }

    DXGI_SWAP_CHAIN_DESC sd = { 0 };
    sd.BufferDesc.Width = 800; sd.BufferDesc.Height = 600; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 1;
    sd.OutputWindow = hwnd; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    static const D3D_FEATURE_LEVEL fls[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    IDXGISwapChain *sc = NULL; ID3D11Device *dev = NULL; ID3D11DeviceContext *ctx = NULL; D3D_FEATURE_LEVEL got = 0;
    HRESULT hr = D3D11CreateDeviceAndSwapChain((IDXGIAdapter *)pick, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, fls, ARRAYSIZE(fls),
                                               D3D11_SDK_VERSION, &sd, &sc, &dev, &got, &ctx);
    LOG("D3D11CreateDeviceAndSwapChain: %08lx, feature level %x\n", hr, got);
    if (FAILED(hr)) return 1;
    LOG("renderer: %s\n", GetModuleHandleA("pvr_vk.dll") ? "GPU (zink, pvr_vk.dll)" : "CPU (softpipe)");

    ID3D11Texture2D *bb = NULL; ID3D11RenderTargetView *rtv = NULL;
    hr = IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&bb);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)bb, NULL, &rtv);
    LOG("back buffer view: %08lx\n", hr);
    if (FAILED(hr)) return 1;

    ID3DBlob *vsb = compile("vs", "vs_4_0"), *psb = compile("ps", "ps_4_0");
    if (!vsb || !psb) return 1;
    ID3D11VertexShader *vs = NULL; ID3D11PixelShader *ps = NULL; ID3D11InputLayout *il = NULL;
    ID3D11Buffer *vb = NULL, *cb = NULL; ID3D11RasterizerState *rs = NULL;
    static const float verts[] = { 0.0f, 0.7f, 1, 0, 0, 1,   0.6f, -0.45f, 0, 1, 0, 1,   -0.6f, -0.45f, 0, 0, 1, 1 };
    D3D11_INPUT_ELEMENT_DESC ie[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 } };
    D3D11_BUFFER_DESC bd = { sizeof(verts), D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0 };
    D3D11_SUBRESOURCE_DATA srd = { verts, 0, 0 };
    D3D11_BUFFER_DESC cbd = { 16, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
    D3D11_RASTERIZER_DESC rd = { D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0.0f, 0.0f, TRUE, FALSE, FALSE, FALSE };
    hr = ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), NULL, &vs);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb), NULL, &ps);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateInputLayout(dev, ie, 2, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), &il);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateBuffer(dev, &bd, &srd, &vb);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateBuffer(dev, &cbd, NULL, &cb);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRasterizerState(dev, &rd, &rs);
    LOG("pipeline objects: %08lx\n", hr);
    if (FAILED(hr)) return 1;

    LARGE_INTEGER freq, t0, t, tl; QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&t0); tl = t0;
    unsigned frames = 0, total = 0;
    for (;;) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) goto done;
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        QueryPerformanceCounter(&t);
        double el = (double)(t.QuadPart - t0.QuadPart) / freq.QuadPart;
        if (el > secs) break;
        float rot[4] = { (float)cos(el * 1.5), (float)sin(el * 1.5), 800.0f / 600.0f, 0 };
        D3D11_MAPPED_SUBRESOURCE m;
        if ((!nomap || !total) && SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            memcpy(m.pData, rot, sizeof(rot)); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)cb, 0);
        }
        const float bg[4] = { 0.1f + 0.1f * (float)sin(el * 0.7), 0.12f, 0.2f + 0.1f * (float)cos(el * 0.5), 1.0f };
        ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, bg);
        D3D11_VIEWPORT vp = { 0, 0, 800, 600, 0, 1 };
        UINT stride = 24, off = 0;
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
        ID3D11DeviceContext_RSSetState(ctx, rs);
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
        ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_IASetInputLayout(ctx, il);
        ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &vb, &stride, &off);
        ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
        ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &cb);
        ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
        ID3D11DeviceContext_Draw(ctx, 3, 0);
        if (nopresent) { ID3D11DeviceContext_Flush(ctx); hr = S_OK; }
        else hr = IDXGISwapChain_Present(sc, vsync, 0);
        if (FAILED(hr)) { LOG("Present: %08lx\n", hr); break; }
        frames++; total++;
        if ((double)(t.QuadPart - tl.QuadPart) / freq.QuadPart >= 2.0) {
            LOG("%.1f fps\n", frames * (double)freq.QuadPart / (double)(t.QuadPart - tl.QuadPart));
            frames = 0; tl = t;
        }
    }
done:
    QueryPerformanceCounter(&t);
    LOG("%u frames in %.1f s\n", total, (double)(t.QuadPart - t0.QuadPart) / freq.QuadPart);
    return 0;
}
