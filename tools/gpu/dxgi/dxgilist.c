#define COBJMACROS
#include <windows.h>
#include <dxgi1_6.h>
#include <stdio.h>
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dxguid.lib")

int main(void)
{
    IDXGIFactory1 *f;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f))) { printf("CreateDXGIFactory1 failed\n"); return 1; }
    IDXGIAdapter1 *a;
    for (UINT i = 0; IDXGIFactory1_EnumAdapters1(f, i, &a) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 d;
        IDXGIAdapter1_GetDesc1(a, &d);
        printf("%u: %ls\n   vendor 0x%04x device 0x%04x subsys 0x%08x rev %u  luid %08lx:%08lx  flags 0x%x"
               "  vram %llu MB  shared %llu MB\n", i, d.Description, d.VendorId, d.DeviceId, d.SubSysId, d.Revision,
               (unsigned long)d.AdapterLuid.HighPart, d.AdapterLuid.LowPart, d.Flags,
               (unsigned long long)d.DedicatedVideoMemory >> 20, (unsigned long long)d.SharedSystemMemory >> 20);
        IDXGIOutput *o;
        for (UINT j = 0; IDXGIAdapter1_EnumOutputs(a, j, &o) == S_OK; j++) {
            DXGI_OUTPUT_DESC od; IDXGIOutput_GetDesc(o, &od);
            printf("   output %u: %ls\n", j, od.DeviceName);
            IDXGIOutput_Release(o);
        }
        IDXGIAdapter1_Release(a);
    }
    return 0;
}
