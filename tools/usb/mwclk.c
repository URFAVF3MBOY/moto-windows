// SPDX-License-Identifier: MIT
#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <stdio.h>
#include <stdlib.h>
#include "../../drivers/MwGpuKmd/MwUapi.h"
#pragma comment(lib, "gdi32.lib")

int main(int argc, char **argv)
{
    D3DKMT_ENUMADAPTERS2 ea = { 0 };
    if (D3DKMTEnumAdapters2(&ea) < 0 || !ea.NumAdapters) return 1;
    D3DKMT_ADAPTERINFO *ai = (D3DKMT_ADAPTERINFO *)calloc(ea.NumAdapters, sizeof(*ai));
    ea.pAdapters = ai;
    if (!ai || D3DKMTEnumAdapters2(&ea) < 0) return 1;
    for (ULONG i = 0; i < ea.NumAdapters; i++) {
        MW_ESC_CLOCKCTL e = { 0 };
        D3DKMT_ESCAPE esc = { 0 };
        e.Hdr.Magic = MW_ESCAPE_MAGIC; e.Hdr.Op = MW_ESC_CLOCK; e.Hdr.Status = -1;
        e.Set = argc > 1; e.MaxMhz = argc > 1 ? strtoul(argv[1], NULL, 10) : 0; e.Fixed = argc == 3;
        if (argc > 3) e.Set |= (unsigned)strtoul(argv[3], NULL, 10) * 10 << 8;
        esc.hAdapter = ai[i].hAdapter;
        esc.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
        esc.pPrivateDriverData = &e;
        esc.PrivateDriverDataSize = sizeof(e);
        if (D3DKMTEscape(&esc) >= 0 && e.Hdr.Status == 0) {
            printf("GPU %u MHz (measured %u) %.2f mV, %.1f C, busy %u%%; max %u%s, heat allows %u; switches %u, heat steps %u, refused %u\n", e.Mhz,
                   e.MeasuredKhz / 1000, e.MicroVolt / 1000.0, e.TempDeci / 10.0, e.BusyPercent, e.MaxMhz, e.Fixed ? " fixed" : "", e.LimitMhz,
                   e.Switches, e.HeatDowns, e.Refused);
            return 0;
        }
    }
    fprintf(stderr, "mwclk: no adapter answers\n");
    return 1;
}
