#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <stdio.h>
#pragma comment(lib, "gdi32.lib")

static NTSTATUS qai(D3DKMT_HANDLE h, KMTQUERYADAPTERINFOTYPE t, void *p, UINT n)
{
    D3DKMT_QUERYADAPTERINFO q = { h, t, p, n };
    return D3DKMTQueryAdapterInfo(&q);
}

int main(void)
{
    D3DKMT_ADAPTERINFO ai[16];
    D3DKMT_ENUMADAPTERS2 e = { 16, ai };
    NTSTATUS st = D3DKMTEnumAdapters2(&e);
    printf("EnumAdapters2: %08lx, %u adapters\n", st, e.NumAdapters);
    for (UINT i = 0; i < e.NumAdapters; i++) {
        D3DKMT_HANDLE h = ai[i].hAdapter;
        printf("adapter %u: luid %08lx:%08lx sources %u\n", i, ai[i].AdapterLuid.HighPart, ai[i].AdapterLuid.LowPart, ai[i].NumOfSources);
        D3DKMT_ADAPTERTYPE at = { 0 };
        st = qai(h, KMTQAITYPE_ADAPTERTYPE, &at, sizeof(at));
        printf("  type %08lx: %08x (render %u display %u software %u postdevice %u hybridD %u hybridI %u indirect %u)\n", st,
               at.Value, at.RenderSupported, at.DisplaySupported, at.SoftwareDevice, at.PostDevice, at.HybridDiscrete,
               at.HybridIntegrated, at.IndirectDisplayDevice);
        D3DKMT_UMDFILENAMEINFO u = { 0 };
        u.Version = KMTUMDVERSION_DX11;
        st = qai(h, KMTQAITYPE_UMDRIVERNAME, &u, sizeof(u));
        printf("  D3D11 UMD %08lx: %ls\n", st, u.UmdFileName);
        u.Version = KMTUMDVERSION_DX10; memset(u.UmdFileName, 0, sizeof(u.UmdFileName));
        st = qai(h, KMTQAITYPE_UMDRIVERNAME, &u, sizeof(u));
        printf("  D3D10 UMD %08lx: %ls\n", st, u.UmdFileName);
        D3DKMT_DRIVERVERSION v = 0;
        st = qai(h, KMTQAITYPE_DRIVERVERSION, &v, sizeof(v));
        printf("  WDDM %08lx: %x\n", st, v);
        D3DKMT_ADAPTERREGISTRYINFO r = { 0 };
        st = qai(h, KMTQAITYPE_ADAPTERREGISTRYINFO, &r, sizeof(r));
        printf("  name %08lx: %ls / %ls\n", st, r.AdapterString, r.ChipType);
        D3DKMT_CLOSEADAPTER c = { h };
        D3DKMTCloseAdapter(&c);
    }
    return 0;
}
