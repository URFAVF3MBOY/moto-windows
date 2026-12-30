// SPDX-License-Identifier: MIT
#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../drivers/gpu/MwUapi.h"
#pragma comment(lib, "gdi32.lib")

int main(int argc, char **argv)
{
    D3DKMT_ENUMADAPTERS2 ea = { 0 };
    if (D3DKMTEnumAdapters2(&ea) < 0 || !ea.NumAdapters) return 1;
    D3DKMT_ADAPTERINFO *ai = (D3DKMT_ADAPTERINFO *)calloc(ea.NumAdapters, sizeof(*ai));
    ea.pAdapters = ai;
    if (!ai || D3DKMTEnumAdapters2(&ea) < 0) return 1;
    if (argc > 2 && !strcmp(argv[1], "fault")) {
        for (ULONG i = 0; i < ea.NumAdapters; i++) {
            MW_ESC_FAULTCOUNT f = { 0 };
            D3DKMT_ESCAPE esc = { 0 };
            f.Hdr.Magic = MW_ESCAPE_MAGIC; f.Hdr.Op = MW_ESC_FAULTS; f.Hdr.Status = -1;
            f.TestPid = strtoul(argv[2], NULL, 10);
            esc.hAdapter = ai[i].hAdapter;
            esc.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
            esc.pPrivateDriverData = &f;
            esc.PrivateDriverDataSize = sizeof(f);
            if (D3DKMTEscape(&esc) >= 0 && f.Hdr.Status != -1) {
                printf("status %x, %u before this one\n", f.Hdr.Status, f.Count);
                return f.Hdr.Status != 0;
            }
        }
        fprintf(stderr, "mwtest: no adapter answers\n");
        return 1;
    }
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
            printf("switches %x starts %u resumes %u\n", e.Flags, e.Starts, e.Resumes);
            return 0;
        }
    }
    fprintf(stderr, "mwtest: no adapter answers\n");
    return 1;
}
