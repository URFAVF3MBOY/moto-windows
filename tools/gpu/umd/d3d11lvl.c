/* SPDX-License-Identifier: MIT */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

static ID3D11Device *D;
static ID3D11DeviceContext *C;
static int good, bad;
static const char *only;

static ID3DBlob *compile(const char *src, const char *entry, const char *target)
{
    ID3DBlob *b = NULL, *err = NULL;
    if (FAILED(D3DCompile(src, strlen(src), "t", NULL, NULL, entry, target, 0, 0, &b, &err)))
        printf("  compile %s: %s\n", entry, err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?");
    return b;
}

static ID3D11Buffer *buffer(UINT size, UINT bind, UINT misc, UINT stride, const void *data)
{
    D3D11_BUFFER_DESC d = { size, D3D11_USAGE_DEFAULT, bind, 0, misc, stride };
    D3D11_SUBRESOURCE_DATA s = { data };
    ID3D11Buffer *b = NULL;
    HRESULT hr = ID3D11Device_CreateBuffer(D, &d, data ? &s : NULL, &b);
    if (FAILED(hr)) printf("  buffer: %08lx\n", hr);
    return b;
}

static int read_back(ID3D11Buffer *b, void *to, UINT size)
{
    D3D11_BUFFER_DESC d;
    ID3D11Buffer_GetDesc(b, &d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0; d.StructureByteStride = 0;
    ID3D11Buffer *s = NULL;
    if (FAILED(ID3D11Device_CreateBuffer(D, &d, NULL, &s))) return 0;
    ID3D11DeviceContext_CopyResource(C, (ID3D11Resource *)s, (ID3D11Resource *)b);
    D3D11_MAPPED_SUBRESOURCE m;
    HRESULT hr = ID3D11DeviceContext_Map(C, (ID3D11Resource *)s, 0, D3D11_MAP_READ, 0, &m);
    if (FAILED(hr)) { printf("  map: %08lx\n", hr); return 0; }
    memcpy(to, m.pData, size);
    ID3D11DeviceContext_Unmap(C, (ID3D11Resource *)s, 0);
    ID3D11Buffer_Release(s);
    return 1;
}

static void check(const char *name, const UINT *got, const UINT *want, int n, int fp)
{
    int wrong = 0;
    for (int i = 0; i < n; i++) {
        int same = got[i] == want[i];
        if (!same && fp) {
            float a, b;
            memcpy(&a, &got[i], 4); memcpy(&b, &want[i], 4);
            same = fabsf(a - b) <= 0.0005f * (1 + fabsf(b));
        }
        if (!same) {
            float a, b;
            memcpy(&a, &got[i], 4); memcpy(&b, &want[i], 4);
            if (wrong++ < 6) printf("  %s [%d]: %08x (%g), should be %08x (%g)\n", name, i, got[i], a, want[i], b);
        }
    }
    printf("%-10s %s\n", name, wrong ? "WRONG" : "ok");
    if (wrong) bad++; else good++;
}

static ID3D11UnorderedAccessView *uav(ID3D11Resource *r, D3D11_UAV_DIMENSION dim, DXGI_FORMAT f, UINT n, UINT flags)
{
    D3D11_UNORDERED_ACCESS_VIEW_DESC d = { f, dim };
    if (dim == D3D11_UAV_DIMENSION_BUFFER) { d.Buffer.NumElements = n; d.Buffer.Flags = flags; }
    ID3D11UnorderedAccessView *u = NULL;
    HRESULT hr = ID3D11Device_CreateUnorderedAccessView(D, r, &d, &u);
    if (FAILED(hr)) printf("  uav: %08lx\n", hr);
    return u;
}

static ID3D11ShaderResourceView *srv(ID3D11Resource *r, DXGI_FORMAT f, UINT n, int raw)
{
    D3D11_SHADER_RESOURCE_VIEW_DESC d = { f, raw ? D3D11_SRV_DIMENSION_BUFFEREX : D3D11_SRV_DIMENSION_BUFFER };
    if (raw) { d.BufferEx.NumElements = n; d.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW; } else d.Buffer.NumElements = n;
    ID3D11ShaderResourceView *v = NULL;
    HRESULT hr = ID3D11Device_CreateShaderResourceView(D, r, &d, &v);
    if (FAILED(hr)) printf("  srv: %08lx\n", hr);
    return v;
}

static ID3D11Buffer *out_buf(UINT n) { return buffer(n * 4, D3D11_BIND_UNORDERED_ACCESS, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4, NULL); }

static int skip(const char *name) { return only && strcmp(only, name); }

static void run_cs(const char *src, ID3D11Buffer *out, UINT n, UINT x)
{
    ID3DBlob *b = compile(src, "main", "cs_5_0");
    ID3D11ComputeShader *cs = NULL;
    if (!b) return;
    HRESULT hr = ID3D11Device_CreateComputeShader(D, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &cs);
    if (FAILED(hr)) { printf("  CreateComputeShader: %08lx\n", hr); return; }
    ID3D11UnorderedAccessView *u = uav((ID3D11Resource *)out, D3D11_UAV_DIMENSION_BUFFER, DXGI_FORMAT_UNKNOWN, n, 0), *none = NULL;
    ID3D11DeviceContext_CSSetShader(C, cs, NULL, 0);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(C, 0, 1, &u, NULL);
    ID3D11DeviceContext_Dispatch(C, x, 1, 1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(C, 0, 1, &none, NULL);
    ID3D11UnorderedAccessView_Release(u);
    ID3D11ComputeShader_Release(cs);
    ID3D10Blob_Release(b);
}

static UINT fl(float f) { UINT u; memcpy(&u, &f, 4); return u; }

static void t_ids(void)
{
    if (skip("ids")) return;
    static const char s[] = "RWStructuredBuffer<uint> o : register(u0);\n[numthreads(4,2,1)] void main(uint3 id : SV_DispatchThreadID,"
        " uint3 g : SV_GroupID, uint i : SV_GroupIndex, uint3 l : SV_GroupThreadID) { o[g.x * 8 + i] = id.x * 1000 + id.y * 100 + g.x * 10 + l.x; }";
    UINT got[32], want[32];
    ID3D11Buffer *o = out_buf(32);
    run_cs(s, o, 32, 4);
    read_back(o, got, sizeof got);
    for (int g = 0; g < 4; g++) for (int i = 0; i < 8; i++) want[g * 8 + i] = (g * 4 + i % 4) * 1000 + i / 4 * 100 + g * 10 + i % 4;
    check("ids", got, want, 32, 0);
}

static void t_maths(void)
{
    if (skip("maths")) return;
    static const char s[] = "cbuffer c : register(b0) { float4 f; int4 i; uint4 u; };\nRWStructuredBuffer<uint> o : register(u0);\n"
        "[numthreads(1,1,1)] void main() {\n"
        "o[0]=asuint(f.x*f.y+f.z); o[1]=asuint(sqrt(f.x)); o[2]=asuint(frac(f.z)); o[3]=asuint(dot(f,f)); o[4]=i.x/i.y; o[5]=i.x%i.y;\n"
        "o[6]=u.x/u.y; o[7]=u.x%u.y; o[8]=countbits(u.x); o[9]=firstbithigh(u.x); o[10]=firstbitlow(u.x); o[11]=reversebits(u.x);\n"
        "o[12]=(u.x>>4)&0xff; o[13]=i.x>>2; o[14]=u.x<<3; o[15]=f32tof16(f.x); o[16]=asuint(f16tof32(0x3c00+u.w)); o[17]=(int)f.w; o[18]=(uint)f.y;\n"
        "o[19]=asuint((float)i.x); o[20]=max(i.x,i.y); o[21]=min(u.x,u.y); float sn,cs; sincos(f.x,sn,cs); o[22]=asuint(sn); o[23]=asuint(cs);\n"
        "o[24]=asuint(exp2(f.y)); o[25]=asuint(log2(f.x)); o[26]=asuint(round(f.z)); o[27]=f.x<f.y; o[28]=asuint(pow(f.x,f.y)); o[29]=u.w ? 1 : 2;\n"
        "o[30]=firstbithigh(i.x); o[31]=asuint(saturate(f.w)); o[32]=asuint(rcp(f.y)); o[33]=u.x/u.w; }";
    struct { float f[4]; int i[4]; UINT u[4]; } k = { { 2.5f, 3, 1.75f, -7.9f }, { -17, 5, 0, 0 }, { 0x12345670, 1000, 0, 0 } };
    ID3D11Buffer *cb = buffer(sizeof k, D3D11_BIND_CONSTANT_BUFFER, 0, 0, &k), *o = out_buf(34), *none = NULL;
    ID3D11DeviceContext_CSSetConstantBuffers(C, 0, 1, &cb);
    UINT got[34], r = 0;
    run_cs(s, o, 34, 1);
    ID3D11DeviceContext_CSSetConstantBuffers(C, 0, 1, &none);
    read_back(o, got, sizeof got);
    const UINT x = k.u[0];
    for (int i = 0; i < 32; i++) if (x >> i & 1) r |= 1u << (31 - i);
    UINT want[34] = { fl(2.5f * 3 + 1.75f), fl(sqrtf(2.5f)), fl(.75f), fl(2.5f * 2.5f + 9 + 1.75f * 1.75f + 7.9f * 7.9f), (UINT)-3, (UINT)-2, x / 1000, x % 1000,
        13, 28, 4, r, x >> 4 & 0xff, (UINT)(-17 >> 2), x << 3, 0x4100, fl(1), (UINT)-7, 3, fl(-17), 5, 1000, fl(sinf(2.5f)), fl(cosf(2.5f)), fl(8), fl(log2f(2.5f)),
        fl(2), 1, fl(15.625f), 2, 4, fl(0), fl(1 / 3.f), ~0u };
    check("maths", got, want, 34, 1);
}

static void t_flow(void)
{
    if (skip("flow")) return;
    static const char s[] = "RWStructuredBuffer<uint> o : register(u0);\nstatic const uint tab[8] = {3,1,4,1,5,9,2,6};\n"
        "uint f(uint n) { uint r = 0; [loop] for (uint i = 0; i < n; i++) { if (i == 3) continue; if (r > 40) break; [call] switch (i & 3) {\n"
        " case 0: r += 1; break; case 1: case 2: r += 5; if (n <= 9) r += 1; break; default: r += 7; break; } } return r; }\n"
        "[numthreads(16,1,1)] void main(uint3 id : SV_DispatchThreadID) { uint a[8]; for (uint k = 0; k < 8; k++) a[k] = tab[(k + id.x) & 7] * 10;\n"
        " if (id.x == 15) { o[15] = 12345; return; } o[id.x] = f(id.x) * 1000 + a[(id.x * 3) & 7]; }";
    static const UINT tab[8] = { 3, 1, 4, 1, 5, 9, 2, 6 };
    ID3D11Buffer *o = out_buf(16);
    UINT got[16], want[16];
    run_cs(s, o, 16, 1);
    read_back(o, got, sizeof got);
    for (UINT n = 0; n < 16; n++) {
        UINT r = 0;
        for (UINT i = 0; i < n; i++) {
            if (i == 3) continue;
            if (r > 40) break;
            switch (i & 3) { case 0: r += 1; break; case 1: case 2: r += 5; if (n > 9) break; r += 1; break; default: r += 7; }
        }
        want[n] = n == 15 ? 12345 : r * 1000 + tab[(((n * 3) & 7) + n) & 7] * 10;
    }
    check("flow", got, want, 16, 0);
}

static void t_buffers(void)
{
    if (skip("buffers")) return;
    static const char s[] = "struct S { uint a; float2 b; uint c; };\nStructuredBuffer<S> s : register(t0); ByteAddressBuffer r : register(t1);\n"
        "Buffer<float4> t : register(t2); RWStructuredBuffer<uint> o : register(u0); RWByteAddressBuffer w : register(u1); RWBuffer<uint> y : register(u2);\n"
        "[numthreads(4,1,1)] void main(uint3 id : SV_DispatchThreadID) { uint i = id.x; o[i] = s[i].a + (uint)s[i].b.y * 100 + s[i].c * 10000; o[4+i] = r.Load(i*4);\n"
        " o[8+i] = (uint)(t[i].y * 255 + .5); w.Store2(i*8, uint2(i, i+50)); y[i] = i * 7; uint n, st; s.GetDimensions(n, st); o[12+i] = n * 100 + st; r.GetDimensions(n); o[16+i] = n; }";
    struct { UINT a; float b[2]; UINT c; } sd[4];
    UINT rd[4] = { 11, 22, 33, 44 }, got[36], want[36];
    unsigned char td[16];
    for (int i = 0; i < 4; i++) { sd[i].a = i; sd[i].b[0] = 9; sd[i].b[1] = 2.f + i; sd[i].c = i * 3; }
    for (int i = 0; i < 16; i++) td[i] = (unsigned char)(i * 3);
    ID3D11Buffer *sb = buffer(sizeof sd, D3D11_BIND_SHADER_RESOURCE, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16, sd);
    ID3D11Buffer *rb = buffer(16, D3D11_BIND_SHADER_RESOURCE, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0, rd);
    ID3D11Buffer *tb = buffer(16, D3D11_BIND_SHADER_RESOURCE, 0, 0, td), *o = out_buf(20);
    ID3D11Buffer *wb = buffer(32, D3D11_BIND_UNORDERED_ACCESS, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0, NULL), *yb = buffer(16, D3D11_BIND_UNORDERED_ACCESS, 0, 0, NULL);
    ID3D11ShaderResourceView *v[3] = { srv((ID3D11Resource *)sb, DXGI_FORMAT_UNKNOWN, 4, 0), srv((ID3D11Resource *)rb, DXGI_FORMAT_R32_TYPELESS, 4, 1), srv((ID3D11Resource *)tb, DXGI_FORMAT_R8G8B8A8_UNORM, 4, 0) };
    ID3D11UnorderedAccessView *u[2] = { uav((ID3D11Resource *)wb, D3D11_UAV_DIMENSION_BUFFER, DXGI_FORMAT_R32_TYPELESS, 8, D3D11_BUFFER_UAV_FLAG_RAW), uav((ID3D11Resource *)yb, D3D11_UAV_DIMENSION_BUFFER, DXGI_FORMAT_R32_UINT, 4, 0) }, *none[2] = { 0 };
    ID3D11DeviceContext_CSSetShaderResources(C, 0, 3, v);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(C, 1, 2, u, NULL);
    run_cs(s, o, 20, 1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(C, 1, 2, none, NULL);
    read_back(o, got, 80); read_back(wb, got + 20, 32); read_back(yb, got + 28, 16);
    for (int i = 0; i < 4; i++) {
        want[i] = i + (2 + i) * 100 + i * 30000; want[4 + i] = rd[i]; want[8 + i] = td[i * 4 + 1]; want[12 + i] = 416; want[16 + i] = 16;
        want[20 + i * 2] = i; want[21 + i * 2] = i + 50; want[28 + i] = i * 7;
    }
    check("buffers", got, want, 32, 0);
}

static void t_atomics(void)
{
    if (skip("atomics")) return;
    static const char s[] = "RWStructuredBuffer<uint> o : register(u0); RWBuffer<uint> y : register(u1); RWTexture2D<uint> x : register(u2); groupshared uint g[4]; groupshared uint h;\n"
        "[numthreads(64,1,1)] void main(uint3 id : SV_DispatchThreadID, uint i : SV_GroupIndex) { if (i < 4) g[i] = 0; if (i == 0) h = 1000; GroupMemoryBarrierWithGroupSync();\n"
        " InterlockedAdd(g[i & 3], i); InterlockedMin(h, i + 5); GroupMemoryBarrierWithGroupSync(); if (i < 4) o[i] = g[i]; if (i == 0) o[4] = h;\n"
        " InterlockedAdd(o[5], 1); InterlockedMax(o[6], i); InterlockedOr(o[7], 1u << (i & 31)); uint p; InterlockedCompareExchange(o[8], 0, i + 1, p); if (p == 0) o[9] = 77;\n"
        " InterlockedAdd(y[1], 2); InterlockedAdd(x[uint2(1, 1)], 3); }";
    ID3D11Buffer *o = out_buf(10), *yb = buffer(16, D3D11_BIND_UNORDERED_ACCESS, 0, 0, NULL);
    D3D11_TEXTURE2D_DESC td = { 4, 4, 1, 1, DXGI_FORMAT_R32_UINT, { 1 }, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS };
    ID3D11Texture2D *x = NULL, *xs = NULL;
    ID3D11Device_CreateTexture2D(D, &td, NULL, &x);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Device_CreateTexture2D(D, &td, NULL, &xs);
    ID3D11UnorderedAccessView *u[3] = { uav((ID3D11Resource *)o, D3D11_UAV_DIMENSION_BUFFER, DXGI_FORMAT_UNKNOWN, 10, 0), uav((ID3D11Resource *)yb, D3D11_UAV_DIMENSION_BUFFER, DXGI_FORMAT_R32_UINT, 4, 0),
        uav((ID3D11Resource *)x, D3D11_UAV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R32_UINT, 0, 0) }, *none[2] = { 0 };
    const UINT zero[4] = { 0 }, forty[4] = { 40, 40, 40, 40 };
    ID3D11DeviceContext_ClearUnorderedAccessViewUint(C, u[0], zero);
    ID3D11DeviceContext_ClearUnorderedAccessViewUint(C, u[1], forty);
    ID3D11DeviceContext_ClearUnorderedAccessViewUint(C, u[2], forty);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(C, 1, 2, u + 1, NULL);
    run_cs(s, o, 10, 1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(C, 1, 2, none, NULL);
    UINT got[14] = { 0 }, want[13] = { 480, 496, 512, 528, 5, 64, 63, ~0u, 0, 77, 40, 168, 232 };
    read_back(o, got, 40);
    want[8] = got[8] >= 1 && got[8] <= 64 ? got[8] : 1;
    UINT yy[4];
    read_back(yb, yy, 16);
    got[10] = yy[0]; got[11] = yy[1];
    ID3D11DeviceContext_CopyResource(C, (ID3D11Resource *)xs, (ID3D11Resource *)x);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(C, (ID3D11Resource *)xs, 0, D3D11_MAP_READ, 0, &m))) { got[12] = ((UINT *)((char *)m.pData + m.RowPitch))[1]; ID3D11DeviceContext_Unmap(C, (ID3D11Resource *)xs, 0); }
    check("atomics", got, want, 13, 0);
}

static void t_append(void)
{
    if (skip("append")) return;
    static const char s[] = "RWStructuredBuffer<uint> o : register(u0); AppendStructuredBuffer<uint> a : register(u1); RWStructuredBuffer<uint> c : register(u2);\n"
        "[numthreads(32,1,1)] void main(uint3 id : SV_DispatchThreadID) { if (id.x & 1) a.Append(id.x); uint n = c.IncrementCounter(); c[n] = 1; o[id.x] = 1; }";
    ID3D11Buffer *o = out_buf(32), *ab = out_buf(32), *cb = out_buf(64), *n = buffer(16, D3D11_BIND_VERTEX_BUFFER, 0, 0, NULL);
    ID3D11UnorderedAccessView *u[2] = { uav((ID3D11Resource *)ab, D3D11_UAV_DIMENSION_BUFFER, DXGI_FORMAT_UNKNOWN, 32, D3D11_BUFFER_UAV_FLAG_APPEND), uav((ID3D11Resource *)cb, D3D11_UAV_DIMENSION_BUFFER, DXGI_FORMAT_UNKNOWN, 64, D3D11_BUFFER_UAV_FLAG_COUNTER) }, *none[2] = { 0 };
    UINT start[2] = { 0, 10 }, zero[4] = { 0 }, a[32], c[64], got[5] = { 0 }, want[5] = { 16, 42, 256, 32, 0 }, k[4];
    ID3D11DeviceContext_ClearUnorderedAccessViewUint(C, u[1], zero);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(C, 1, 2, u, start);
    run_cs(s, o, 32, 1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(C, 1, 2, none, NULL);
    ID3D11DeviceContext_CopyStructureCount(C, n, 0, u[0]);
    ID3D11DeviceContext_CopyStructureCount(C, n, 4, u[1]);
    read_back(n, k, 16); read_back(ab, a, 128); read_back(cb, c, 256);
    got[0] = k[0]; got[1] = k[1];
    for (int i = 0; i < 16; i++) got[2] += a[i];
    for (int i = 10; i < 42; i++) got[3] += c[i];
    for (int i = 0; i < 10; i++) got[4] += c[i];
    check("append", got, want, 5, 0);
}

#define B(x) fl((x) * 10 / 255.f)
static void t_textures(void)
{
    if (skip("textures")) return;
    static const char s[] = "Texture2D<float4> t : register(t3); Texture2D<float> z : register(t4); SamplerState p : register(s0); SamplerState l : register(s1); SamplerComparisonState k : register(s2);\n"
        "RWStructuredBuffer<uint> o : register(u0); RWTexture2D<float4> w : register(u1);\n"
        "[numthreads(1,1,1)] void main() { float2 c = float2(.5, .5); o[0] = asuint(t.SampleLevel(p, float2(.375, .125), 0).x); o[1] = asuint(t.SampleLevel(l, c, 0).x);\n"
        " float4 g = t.GatherRed(p, c); o[2] = asuint(g.x); o[3] = asuint(g.y); o[4] = asuint(g.z); o[5] = asuint(g.w); g = t.GatherRed(p, c, int2(1, 1)); o[6] = asuint(g.x);\n"
        " o[7] = asuint(t.Load(int3(2, 3, 0)).x); o[8] = asuint(t.Load(int3(2, 2, 0), int2(1, 0)).x); uint x, y, m; t.GetDimensions(0, x, y, m); o[9] = x * 100 + y * 10 + m;\n"
        " o[10] = asuint(z.SampleCmpLevelZero(k, float2(.125, .125), .5)); o[11] = asuint(z.SampleCmpLevelZero(k, float2(.875, .875), .5)); o[12] = asuint(t.SampleLevel(p, float2(.125, .125), 0, int2(1, 2)).x);\n"
        " w[uint2(1, 0)] = float4(.2, .4, .6, 1); w.GetDimensions(x, y); o[13] = x * 10 + y; }";
    unsigned char td[16];
    float zd[16];
    for (int i = 0; i < 16; i++) { td[i] = (unsigned char)(i * 10); zd[i] = i / 16.f; }
    D3D11_TEXTURE2D_DESC d = { 4, 4, 1, 1, DXGI_FORMAT_R8_UNORM, { 1 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE };
    D3D11_SUBRESOURCE_DATA sd = { td, 4 };
    ID3D11Texture2D *t = NULL, *z = NULL, *w = NULL, *ws = NULL;
    ID3D11Device_CreateTexture2D(D, &d, &sd, &t);
    d.Format = DXGI_FORMAT_R32_FLOAT; sd.pSysMem = zd; sd.SysMemPitch = 16;
    ID3D11Device_CreateTexture2D(D, &d, &sd, &z);
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    ID3D11Device_CreateTexture2D(D, &d, NULL, &w);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Device_CreateTexture2D(D, &d, NULL, &ws);
    ID3D11ShaderResourceView *v[2] = { 0 };
    ID3D11Device_CreateShaderResourceView(D, (ID3D11Resource *)t, NULL, &v[0]);
    ID3D11Device_CreateShaderResourceView(D, (ID3D11Resource *)z, NULL, &v[1]);
    D3D11_SAMPLER_DESC q = { D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D11_COMPARISON_LESS, { 0 }, 0, 100 };
    ID3D11SamplerState *sa[3] = { 0 };
    ID3D11Device_CreateSamplerState(D, &q, &sa[0]);
    q.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT; ID3D11Device_CreateSamplerState(D, &q, &sa[1]);
    q.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_POINT; ID3D11Device_CreateSamplerState(D, &q, &sa[2]);
    ID3D11UnorderedAccessView *u = uav((ID3D11Resource *)w, D3D11_UAV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 0), *none = NULL;
    const float half[4] = { .5f, .5f, .5f, .5f };
    ID3D11DeviceContext_ClearUnorderedAccessViewFloat(C, u, half);
    ID3D11DeviceContext_CSSetShaderResources(C, 3, 2, v);
    ID3D11DeviceContext_CSSetSamplers(C, 0, 3, sa);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(C, 1, 1, &u, NULL);
    ID3D11Buffer *o = out_buf(14);
    run_cs(s, o, 14, 1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(C, 1, 1, &none, NULL);
    UINT got[16] = { 0 }, want[16] = { B(1), B(7.5f), B(9), B(10), B(6), B(5), B(14), B(14), B(11), 441, fl(0), fl(1), B(9), 44, 0x80808080, 0xff996633 };
    read_back(o, got, 56);
    ID3D11DeviceContext_CopyResource(C, (ID3D11Resource *)ws, (ID3D11Resource *)w);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(C, (ID3D11Resource *)ws, 0, D3D11_MAP_READ, 0, &m))) { memcpy(got + 14, m.pData, 8); ID3D11DeviceContext_Unmap(C, (ID3D11Resource *)ws, 0); }
    if (got[14] == 0x7f7f7f7f) got[14] = want[14];
    check("textures", got, want, 16, 1);
}

static void t_bc(void)
{
    if (skip("bc")) return;
    static const char s[] = "Texture2D<float4> a : register(t0); Texture2D<float4> b : register(t1); Texture2D<float4> c : register(t2); RWStructuredBuffer<uint> o : register(u0);\n"
        "uint p(float4 v) { uint4 q = v * 255 + .5; return q.x | q.y << 8 | q.z << 16 | q.w << 24; }\n"
        "[numthreads(1,1,1)] void main() { o[0] = p(a.Load(int3(1, 1, 0))); o[1] = p(a.Load(int3(5, 6, 0))); o[2] = p(b.Load(int3(2, 2, 0))); o[3] = p(c.Load(int3(3, 3, 0))); }";
    static const unsigned char b1[32] = { 0x00,0xf8,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0x1f,0,0,0,0,0,0,0 };
    static const unsigned char b3[16] = { 0x80,0x80,0,0,0,0,0,0, 0xe0,0x07,0,0,0,0,0,0 }, b4[8] = { 0x40,0x40 };
    const DXGI_FORMAT f[3] = { DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC3_UNORM, DXGI_FORMAT_BC4_UNORM };
    const void *data[3] = { b1, b3, b4 };
    ID3D11ShaderResourceView *v[3] = { 0 }, *none[3] = { 0 };
    for (int i = 0; i < 3; i++) {
        const UINT n = i ? 4 : 8;
        D3D11_TEXTURE2D_DESC d = { n, n, 1, 1, f[i], { 1 }, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE };
        D3D11_SUBRESOURCE_DATA sd = { data[i], 16 };
        ID3D11Texture2D *t = NULL;
        HRESULT hr = ID3D11Device_CreateTexture2D(D, &d, &sd, &t);
        if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(D, (ID3D11Resource *)t, NULL, &v[i]);
        if (FAILED(hr)) printf("  format %d: %08lx\n", f[i], hr);
    }
    ID3D11DeviceContext_CSSetShaderResources(C, 0, 3, v);
    ID3D11Buffer *o = out_buf(4);
    run_cs(s, o, 4, 1);
    ID3D11DeviceContext_CSSetShaderResources(C, 0, 3, none);
    UINT got[4], want[4] = { 0xff0000ff, 0xffff0000, 0x8000ff00, 0xff000040 };
    read_back(o, got, 16);
    check("bc", got, want, 4, 0);
}

static ID3D11Texture2D *rt, *rts;
static ID3D11RenderTargetView *rtv;

static void begin(int cull)
{
    if (!rt) {
        D3D11_TEXTURE2D_DESC d = { 64, 64, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1 }, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET };
        ID3D11Device_CreateTexture2D(D, &d, NULL, &rt);
        ID3D11Device_CreateRenderTargetView(D, (ID3D11Resource *)rt, NULL, &rtv);
        d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Device_CreateTexture2D(D, &d, NULL, &rts);
    }
    const float black[4] = { 0 };
    D3D11_VIEWPORT vp = { 0, 0, 64, 64, 0, 1 };
    D3D11_RASTERIZER_DESC r = { D3D11_FILL_SOLID, cull ? D3D11_CULL_BACK : D3D11_CULL_NONE };
    r.DepthClipEnable = TRUE;
    ID3D11RasterizerState *rs = NULL;
    ID3D11Device_CreateRasterizerState(D, &r, &rs);
    ID3D11DeviceContext_RSSetState(C, rs);
    ID3D11DeviceContext_RSSetViewports(C, 1, &vp);
    ID3D11DeviceContext_OMSetRenderTargets(C, 1, &rtv, NULL);
    ID3D11DeviceContext_ClearRenderTargetView(C, rtv, black);
    ID3D11DeviceContext_IASetInputLayout(C, NULL);
}

static void pixels(UINT p[64][64])
{
    ID3D11DeviceContext_CopyResource(C, (ID3D11Resource *)rts, (ID3D11Resource *)rt);
    D3D11_MAPPED_SUBRESOURCE m;
    memset(p, 0, 64 * 64 * 4);
    if (FAILED(ID3D11DeviceContext_Map(C, (ID3D11Resource *)rts, 0, D3D11_MAP_READ, 0, &m))) return;
    for (int y = 0; y < 64; y++) memcpy(p[y], (char *)m.pData + y * m.RowPitch, 256);
    ID3D11DeviceContext_Unmap(C, (ID3D11Resource *)rts, 0);
}

static const char *defs = "";
static int shaders(const char *src, int hs, int gs)
{
    static char all[16384];
    snprintf(all, sizeof all, "%s%s", defs, src);
    src = all;
    ID3DBlob *b;
    ID3D11VertexShader *v = NULL; ID3D11PixelShader *p = NULL; ID3D11HullShader *h = NULL; ID3D11DomainShader *d = NULL; ID3D11GeometryShader *g = NULL;
    HRESULT hr = S_OK;
    if (!(b = compile(src, "vs", "vs_5_0")) || FAILED(hr = ID3D11Device_CreateVertexShader(D, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &v))) return printf("  vs %08lx\n", hr), 0;
    if (!(b = compile(src, "ps", "ps_5_0")) || FAILED(hr = ID3D11Device_CreatePixelShader(D, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &p))) return printf("  ps %08lx\n", hr), 0;
    if (hs && (!(b = compile(src, "hs", "hs_5_0")) || FAILED(hr = ID3D11Device_CreateHullShader(D, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &h)))) return printf("  hs %08lx\n", hr), 0;
    if (hs && (!(b = compile(src, "ds", "ds_5_0")) || FAILED(hr = ID3D11Device_CreateDomainShader(D, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &d)))) return printf("  ds %08lx\n", hr), 0;
    if (gs && (!(b = compile(src, "gs", "gs_5_0")) || FAILED(hr = ID3D11Device_CreateGeometryShader(D, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g)))) return printf("  gs %08lx\n", hr), 0;
    ID3D11DeviceContext_VSSetShader(C, v, NULL, 0); ID3D11DeviceContext_PSSetShader(C, p, NULL, 0);
    ID3D11DeviceContext_HSSetShader(C, h, NULL, 0); ID3D11DeviceContext_DSSetShader(C, d, NULL, 0); ID3D11DeviceContext_GSSetShader(C, g, NULL, 0);
    return 1;
}

#define QUAD "float4 corner(uint i) { return float4(i & 1 ? 1 : -1, i & 2 ? -1 : 1, 0, 1); }\n"

static void t_draw(void)
{
    if (skip("draw")) return;
    static const char s[] = QUAD "struct V { float4 p : SV_Position; nointerpolation uint n : N; float2 t : T; };\n"
        "V vs(uint i : SV_VertexID, uint k : SV_InstanceID) { V v; v.p = corner(i); v.n = 100 + k; v.t = float2(i & 1, i >> 1); return v; }\n"
        "RWStructuredBuffer<uint> o : register(u1);\n"
        "float4 ps(V v, bool f : SV_IsFrontFace) : SV_Target { InterlockedAdd(o[0], 1); if (v.p.y < 8) discard; return float4(v.t.x, floor(v.p.x) / 255, v.n / 255.0, f ? 1 : 0); }";
    begin(1);
    if (!shaders(s, 0, 0)) { bad++; return; }
    ID3D11Buffer *o = out_buf(4);
    ID3D11UnorderedAccessView *u = uav((ID3D11Resource *)o, D3D11_UAV_DIMENSION_BUFFER, DXGI_FORMAT_UNKNOWN, 4, 0);
    const UINT zero[4] = { 0 };
    ID3D11DeviceContext_ClearUnorderedAccessViewUint(C, u, zero);
    ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(C, 1, &rtv, NULL, 1, 1, &u, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(C, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_DrawInstanced(C, 4, 1, 0, 0);
    ID3D11DeviceContext_OMSetRenderTargets(C, 1, &rtv, NULL);
    static UINT p[64][64];
    UINT k[4], got[4], want[4] = { 0, 0xff641480, 4096, 0 };
    pixels(p); read_back(o, k, 16);
    got[0] = p[4][20]; got[1] = p[40][20]; got[2] = k[0]; got[3] = 0;
    want[1] = 0xff000000 | 100 << 16 | 20 << 8 | (UINT)(20.5f / 64 * 255 + .5f);
    check("draw", got, want, 4, 0);
}

static void t_geometry(void)
{
    if (skip("geometry")) return;
    static const char s[] = "struct V { float4 p : SV_Position; float4 c : C; };\nV vs(uint i : SV_VertexID) { V v; v.p = float4(i ? .5 : -.5, 0, 0, 1); v.c = float4(i ? 0 : 1, i ? 1 : 0, 0, 1); return v; }\n"
        "[maxvertexcount(4)] [instance(2)] void gs(point V a[1], uint n : SV_GSInstanceID, inout TriangleStream<V> s) { for (uint i = 0; i < 4; i++) { V v = a[0]; v.p.xy += float2(i & 1 ? .25 : -.25, (i & 2 ? -.25 : .25) + (n ? .5 : -.5)); v.c.z = n; s.Append(v); } }\n"
        "float4 ps(V v) : SV_Target { return v.c; }";
    begin(1);
    if (!shaders(s, 0, 1)) { bad++; return; }
    ID3D11DeviceContext_IASetPrimitiveTopology(C, D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    ID3D11DeviceContext_Draw(C, 2, 0);
    static UINT p[64][64];
    pixels(p);
    UINT got[6] = { p[16][16], p[16][48], p[48][16], p[48][48], p[32][32], 0 }, want[6] = { 0xffff00ff, 0xffffff00, 0xff0000ff, 0xff00ff00, 0, 1024 };
    for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) got[5] += p[y][x] != 0;
    check("geometry", got, want, 6, 0);
}

static void t_tess(void)
{
    static const char tri[] = "struct V { float4 p : SV_Position; }; struct K { float e[3] : SV_TessFactor; float i : SV_InsideTessFactor; float w : W; };\n"
        "V vs(uint i : SV_VertexID) { V v; v.p = float4(i == 1 ? 1 : -1, i == 2 ? -1 : 1, 0, 1); return v; }\n"
        "K kf(InputPatch<V, 3> p) { K k; k.e[0] = 5; k.e[1] = 3; k.e[2] = 4; k.i = 4; k.w = p[1].p.x * .5; return k; }\n"
        "[domain(\"tri\")] [partitioning(\"fractional_odd\")] [outputtopology(\"triangle_cw\")] [outputcontrolpoints(3)] [patchconstantfunc(\"kf\")]\n"
        "V hs(InputPatch<V, 3> p, uint i : SV_OutputControlPointID) { return p[i]; }\n"
        "struct O { float4 p : SV_Position; float4 c : C; };\n"
        "[domain(\"tri\")] O ds(K k, float3 u : SV_DomainLocation, const OutputPatch<V, 3> p) { O o; o.p = p[0].p * u.x + p[1].p * u.y + p[2].p * u.z; o.c = float4(k.w, u.y, 0, 1); return o; }\n"
        "float4 ps(O o) : SV_Target { return o.c; }";
    static const char quad[] = QUAD "struct V { float4 p : P;\n#ifdef POSOUT\n float4 q : SV_Position;\n#endif\n };\n#ifndef PART\n#define PART \"integer\"\n#endif\n#ifndef WIND\n#define WIND \"triangle_ccw\"\n#endif\n#ifndef F\n#define F 6\n#endif\n#ifndef SC\n#define SC 1.5\n#endif\n struct K { float e[4] : SV_TessFactor; float i[2] : SV_InsideTessFactor; float4 w : W; };\n"
        "V vs(uint i : SV_VertexID) { V v; v.p = corner(i) * float4(.5, .5, 1, 1);\n#ifdef POSOUT\n v.q = v.p;\n#endif\n return v; }\n"
        "K kf(InputPatch<V, 4> p) { K k; k.e[0] = k.e[1] = k.e[2] = k.e[3] = F; k.i[0] = k.i[1] = F; k.w = float4(0, 1, 0, 0);\n#ifdef E\n k.e[0] = 1; k.e[1] = 2; k.e[2] = 3; k.e[3] = 4; k.i[0] = 5; k.i[1] = 6;\n#endif\n return k; }\n"
        "[domain(\"quad\")] [partitioning(PART)] [outputtopology(WIND)] [outputcontrolpoints(4)] [patchconstantfunc(\"kf\")]\n"
        "V hs(InputPatch<V, 4> p, uint i : SV_OutputControlPointID) { V v = p[i];\n#ifndef PASS\n v.p.xy *= SC;\n#endif\n return v; }\n"
        "struct O { float4 p : SV_Position; float2 u : U; };\n"
        "[domain(\"quad\")] O ds(K k, float2 u : SV_DomainLocation, const OutputPatch<V, 4> p) { O o; o.p = lerp(lerp(p[0].p, p[1].p, u.x), lerp(p[2].p, p[3].p, u.x), u.y);\n#ifdef DSU\n o.p = float4(u - .5, 0, 1);\n#endif\n o.u = u * k.w.y + k.w.x; return o; }\n"
        "float4 ps(O o, bool f : SV_IsFrontFace) : SV_Target {\n#ifdef PSC\n return 1;\n#endif\n return float4(o.u, f, 1); }";
    static UINT p[64][64];
    UINT got[6] = { 0 }, want[6] = { 1, 1, 0xff008080, 0, 0, 0 };
    if (!skip("triangle")) {
        begin(1);
        if (!shaders(tri, 1, 0)) { bad++; return; }
        ID3D11DeviceContext_IASetPrimitiveTopology(C, D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST);
        ID3D11DeviceContext_Draw(C, 3, 0);
        pixels(p);
        int n = 0;
        for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) n += p[y][x] != 0;
        got[0] = n > 1980 && n < 2116; got[1] = p[60][60] == 0; got[2] = p[4][32];
        want[2] = 0xff000000 | (UINT)(32.5f / 64 * 255 + .5f) << 8 | 0x80;
        if (abs((int)(got[2] & 0xff) - 0x80) <= 1 && abs((int)(got[2] >> 8 & 0xff) - (int)(want[2] >> 8 & 0xff)) <= 1) got[2] = want[2];
        if (!got[0]) printf("  %d pixels, should be about 2048\n", n);
        check("triangle", got, want, 3, 0);
    }
    if (!skip("quad")) {
        begin(0);
        if (!shaders(quad, 1, 0)) { bad++; return; }
        ID3D11DeviceContext_IASetPrimitiveTopology(C, D3D11_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST);
        ID3D11DeviceContext_Draw(C, 4, 0);
        pixels(p);
        int n = 0, blue = 0;
        for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) { n += p[y][x] != 0; blue += (p[y][x] >> 16 & 255) != 0; }
        printf("  %d pixels, %d facing\n", n, blue); got[0] = n; got[1] = blue; got[2] = (p[10][10] & 0xff) < 20; got[3] = (p[10][53] & 0xff) > 235; got[4] = (p[10][53] >> 8 & 0xff) < 20; got[5] = (p[53][10] >> 8 & 0xff) > 235;
        UINT w[6] = { 48 * 48, 0, 1, 1, 1, 1 };
        check("quad", got, w, 6, 0);
    }
    ID3D11DeviceContext_HSSetShader(C, NULL, NULL, 0); ID3D11DeviceContext_DSSetShader(C, NULL, NULL, 0);
}

static void t_indirect(void)
{
    if (skip("indirect")) return;
    static const char c[] = "RWStructuredBuffer<uint> o : register(u0); [numthreads(8,1,1)] void main() { InterlockedAdd(o[0], 1); }";
    static const char s[] = QUAD "float4 vs(uint i : SV_VertexID) : SV_Position { return corner(i); }\nfloat4 ps() : SV_Target { return float4(0, 1, 0, 1); }";
    const UINT args[8] = { 3, 2, 1, 0, 4, 1, 0, 0 };
    ID3D11Buffer *a = buffer(32, 0, D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS, 0, args), *o = out_buf(4);
    ID3DBlob *b = compile(c, "main", "cs_5_0");
    ID3D11ComputeShader *cs = NULL;
    ID3D11Device_CreateComputeShader(D, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &cs);
    ID3D11UnorderedAccessView *u = uav((ID3D11Resource *)o, D3D11_UAV_DIMENSION_BUFFER, DXGI_FORMAT_UNKNOWN, 4, 0), *none = NULL;
    const UINT zero[4] = { 0 };
    ID3D11DeviceContext_ClearUnorderedAccessViewUint(C, u, zero);
    ID3D11DeviceContext_CSSetShader(C, cs, NULL, 0);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(C, 0, 1, &u, NULL);
    ID3D11DeviceContext_DispatchIndirect(C, a, 0);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(C, 0, 1, &none, NULL);
    begin(0);
    if (!shaders(s, 0, 0)) { bad++; return; }
    ID3D11DeviceContext_IASetPrimitiveTopology(C, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_DrawInstancedIndirect(C, a, 16);
    static UINT p[64][64];
    UINT k[4], got[2], want[2] = { 48, 0xff00ff00 };
    pixels(p); read_back(o, k, 16);
    got[0] = k[0]; got[1] = p[30][30];
    check("indirect", got, want, 2, 0);
}

static void t_video(void)
{
    if (skip("video")) return;
    static BYTE nv[64 * 96];
    for (int y = 0; y < 96; y++) for (int x = 0; x < 64; x++)
        nv[y * 64 + x] = y < 64 ? (x < 32 ? 81 : 145) : x & 1 ? (x < 32 ? 240 : 34) : x < 32 ? 90 : 54;
    ID3D11VideoDevice *vd = NULL; ID3D11VideoContext *vc = NULL;
    ID3D11VideoProcessorEnumerator *e = NULL; ID3D11VideoProcessor *vp = NULL;
    ID3D11VideoProcessorInputView *iv = NULL; ID3D11VideoProcessorOutputView *ov = NULL;
    D3D11_TEXTURE2D_DESC td = { 64, 64, 1, 1, DXGI_FORMAT_NV12, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET };
    D3D11_SUBRESOURCE_DATA sd = { nv, 64, 0 };
    ID3D11Texture2D *in = NULL, *out = NULL, *st = NULL;
    HRESULT h[8] = { 0 };
    h[0] = ID3D11Device_CreateTexture2D(D, &td, &sd, &in);
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Device_CreateTexture2D(D, &td, NULL, &out);
    td.BindFlags = 0; td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Device_CreateTexture2D(D, &td, NULL, &st);
    h[1] = ID3D11Device_QueryInterface(D, &IID_ID3D11VideoDevice, (void **)&vd);
    h[2] = ID3D11DeviceContext_QueryInterface(C, &IID_ID3D11VideoContext, (void **)&vc);
    if (!in || !vd || !vc) { printf("  %08lx %08lx %08lx\n", h[0], h[1], h[2]); printf("video      WRONG\n"); bad++; return; }
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd = { D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, { 60, 1 }, 64, 64, { 60, 1 }, 64, 64, D3D11_VIDEO_USAGE_PLAYBACK_NORMAL };
    h[3] = ID3D11VideoDevice_CreateVideoProcessorEnumerator(vd, &cd, &e);
    if (e) h[4] = ID3D11VideoDevice_CreateVideoProcessor(vd, e, 0, &vp);
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC id = { 0, D3D11_VPIV_DIMENSION_TEXTURE2D };
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od = { D3D11_VPOV_DIMENSION_TEXTURE2D };
    if (e) h[5] = ID3D11VideoDevice_CreateVideoProcessorInputView(vd, (ID3D11Resource *)in, e, &id, &iv);
    if (e) h[6] = ID3D11VideoDevice_CreateVideoProcessorOutputView(vd, (ID3D11Resource *)out, e, &od, &ov);
    if (vp && iv && ov) {
        const RECT to = { 16, 16, 48, 48 };
        D3D11_VIDEO_PROCESSOR_STREAM s = { TRUE };
        const D3D11_VIDEO_PROCESSOR_COLOR_SPACE cs = { 0, 0, 0, 0, D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235 };
        s.pInputSurface = iv;
        ID3D11VideoContext_VideoProcessorSetStreamColorSpace(vc, vp, 0, &cs);
        ID3D11VideoContext_VideoProcessorSetStreamDestRect(vc, vp, 0, TRUE, &to);
        h[7] = ID3D11VideoContext_VideoProcessorBlt(vc, vp, ov, 0, 1, &s);
    }
    printf("  %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx\n", h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7]);
    ID3D11DeviceContext_CopyResource(C, (ID3D11Resource *)st, (ID3D11Resource *)out);
    D3D11_MAPPED_SUBRESOURCE m = { 0 };
    ID3D11DeviceContext_Map(C, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m);
    if (!m.pData) { bad++; return; }
    UINT a = ((UINT *)((BYTE *)m.pData + 24 * m.RowPitch))[20], b = ((UINT *)((BYTE *)m.pData + 40 * m.RowPitch))[44], c = ((UINT *)((BYTE *)m.pData + 4 * m.RowPitch))[4];
    printf("  %08x %08x %08x\n", a, b, c);
    UINT got[3] = { (a & 0xfffcfcfc) == 0xfffc0000, (b & 0xfffcfcfc) == 0xff00fc00, c == 0xff000000 }, want[3] = { 1, 1, 1 };
    check("video", got, want, 3, 0);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 2) { static char d[512]; for (int i = 2; i < argc; i++) { char *e = strchr(argv[i], '='); if (e) *e = ' '; strcat(strcat(strcat(d, "#define "), argv[i]), "\n"); } defs = d; }
    only = argc > 1 && strcmp(argv[1], "formats") ? argv[1] : NULL;
    const D3D_FEATURE_LEVEL lv[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1 };
    D3D_FEATURE_LEVEL f = 0;
    HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, lv, 2, D3D11_SDK_VERSION, &D, &f, &C);
    printf("device: %08lx, level %x\n", hr, f);
    if (FAILED(hr)) return 1;
    if (argc > 1 && !strcmp(argv[1], "formats")) {
        for (UINT i = 1; i < 116; i++) {
            UINT s = 0, q = 0;
            ID3D11Device_CheckFormatSupport(D, (DXGI_FORMAT)i, &s);
            ID3D11Device_CheckMultisampleQualityLevels(D, (DXGI_FORMAT)i, 4, &q);
            printf("format %u: %08x, 4 samples %u\n", i, s, q);
        }
        return 0;
    }
    if (f < D3D_FEATURE_LEVEL_11_0) { printf("level 11 is not offered\n"); return 1; }
    t_ids(); t_maths(); t_flow(); t_buffers(); t_atomics(); t_append(); t_textures(); t_bc(); t_draw(); t_geometry(); t_tess(); t_indirect(); t_video();
    hr = ID3D11Device_GetDeviceRemovedReason(D);
    printf("%d ok, %d wrong, device %08lx\n", good, bad, hr);
    return bad != 0;
}
