// mwtest: MwGpuKmd's test switches (MW_ESC_TEST, MwUapi.h).
//   mwtest           prints the switches and how often the GPU firmware was started
//   mwtest FLAGS     sets them (hex)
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
        MW_ESC_TESTSW e = { 0 };
        D3DKMT_ESCAPE esc = { 0 };
        e.Hdr.Magic = MW_ESCAPE_MAGIC; e.Hdr.Op = MW_ESC_TEST; e.Hdr.Status = -1;
        e.Set = argc > 1; e.Flags = argc > 1 ? strtoul(argv[1], NULL, 16) : 0;
        esc.hAdapter = ai[i].hAdapter;
        esc.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
        esc.pPrivateDriverData = &e;
        esc.PrivateDriverDataSize = sizeof(e);
        if (D3DKMTEscape(&esc) >= 0 && e.Hdr.Status == 0) {
            printf("switches %x starts %u\n", e.Flags, e.Starts);
            return 0;
        }
    }
    fprintf(stderr, "mwtest: no adapter answers\n");
    return 1;
}
