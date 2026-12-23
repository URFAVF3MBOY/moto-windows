// SPDX-License-Identifier: MIT
#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../drivers/MwGpuKmd/MwUapi.h"
#pragma comment(lib, "gdi32.lib")

static int Dram(MW_ESC_DRAMCTL *e)
{
    D3DKMT_ENUMADAPTERS2 ea = { 0 };
    if (D3DKMTEnumAdapters2(&ea) < 0 || !ea.NumAdapters) return 0;
    D3DKMT_ADAPTERINFO *ai = (D3DKMT_ADAPTERINFO *)calloc(ea.NumAdapters, sizeof(*ai));
    ea.pAdapters = ai;
    if (!ai || D3DKMTEnumAdapters2(&ea) < 0) return 0;
    for (ULONG i = 0; i < ea.NumAdapters; i++) {
        D3DKMT_ESCAPE esc = { 0 };
        e->Hdr.Magic = MW_ESCAPE_MAGIC; e->Hdr.Op = MW_ESC_DRAM; e->Hdr.Status = -1;
        esc.hAdapter = ai[i].hAdapter;
        esc.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
        esc.pPrivateDriverData = e;
        esc.PrivateDriverDataSize = sizeof(*e);
        if (D3DKMTEscape(&esc) >= 0 && e->Hdr.Status == 0) return 1;
    }
    return 0;
}
static void Copy(size_t mb)
{
    size_t n = mb << 20;
    char *a = (char *)VirtualAlloc(0, n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE), *b = (char *)VirtualAlloc(0, n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    LARGE_INTEGER f, t0, t1, t2;
    volatile unsigned long long s = 0;
    if (!a || !b) return;
    memset(a, 1, n); memset(b, 2, n);
    QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    for (int k = 0; k < 4; k++) memcpy(b, a, n);
    QueryPerformanceCounter(&t1);
    for (int k = 0; k < 4; k++) { unsigned long long x = 0; for (size_t i = 0; i < n / 8; i += 8) x += ((unsigned long long *)a)[i]; s += x; }
    QueryPerformanceCounter(&t2);
    printf("one core, %zu MB: copies %.0f MB/s, reads %.0f MB/s\n", mb, 4.0 * mb * f.QuadPart / (t1.QuadPart - t0.QuadPart),
           4.0 * mb * f.QuadPart / (t2.QuadPart - t1.QuadPart));
}
int main(int argc, char **argv)
{
    static const unsigned def[] = { 0x000000, 0x000018, 0x000080, 0x0001E8, 0x0001F4, 0x0005F0, 0x1050C, 0x10900, 0x10904, 0x10908,
                                    0x1090C, 0x10924, 0x10928, 0x10944, 0x10E74, 0x10EF4, 0x10F34, 0x20000, 0x20310, 0x20388, 0x2038C, 0x20390, 0x20600 };
    MW_ESC_DRAMCTL e = { 0 };
    int i = 1, watch = 0;
    if (argc > 3 && !strcmp(argv[1], "watch")) { watch = atoi(argv[2]); i = 3; }
    if (argc > 1 && !strcmp(argv[1], "copy")) { Copy(argc > 2 ? atoi(argv[2]) : 64); return 0; }
    if (argc > 2 && !strcmp(argv[1], "set")) {
        MW_ESC_DRAMCTL s = { 0 };
        s.Set = 1; s.Level = atoi(argv[2]);
        if (!Dram(&s)) { fprintf(stderr, "mwmem: not set\n"); return 1; }
        i = 3;
    }
    if (i < argc) for (; i < argc && e.Count < MW_DRAM_REGS; i++) {
        unsigned p = 0, o = 0;
        if (sscanf_s(argv[i], "%x:%x", &p, &o) == 2) e.Off[e.Count++] = p << 16 | o;
    } else { memcpy(e.Off, def, sizeof(def)); e.Count = sizeof(def) / sizeof(def[0]); }
    if (watch) {
        LARGE_INTEGER f, t0, t;
        static struct { unsigned us, v[4]; } r[20000];
        unsigned n = 0;
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
        do {
            if (!Dram(&e)) return 1;
            QueryPerformanceCounter(&t);
            r[n].us = (unsigned)((t.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart);
            memcpy(r[n].v, e.Regs, sizeof(r[n].v));
        } while (++n < 20000 && r[n - 1].us < watch * 1000u);
        for (unsigned k = 0; k < n; k++) printf("%u %x %x %x %x\n", r[k].us, r[k].v[0], r[k].v[1], r[k].v[2], r[k].v[3]);
        return 0;
    }
    if (!Dram(&e)) { fprintf(stderr, "mwmem: no adapter answers\n"); return 1; }
    for (unsigned k = 0; k < e.Count; k++) printf("%x:%03x=%08x%s", e.Off[k] >> 16, e.Off[k] & 0xFFFF, e.Regs[k], k % 6 == 5 || k + 1 == e.Count ? "\n" : "  ");
    return 0;
}
