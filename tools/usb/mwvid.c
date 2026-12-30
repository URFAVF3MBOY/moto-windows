/* SPDX-License-Identifier: MIT */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
typedef LONG NTSTATUS;
#include "../../drivers/gpu/MwUapi.h"

typedef struct { UINT hAdapter; } CLOSE_ADAPTER;
typedef struct { UINT hAdapter; LUID AdapterLuid; ULONG NumOfSources; BOOL bPrecisePresentRegionsPreferred; } ADAPTER_INFO;
typedef struct { ULONG NumAdapters; ADAPTER_INFO Adapters[16]; } ENUM_ADAPTERS;
typedef struct { UINT hAdapter, hDevice, Type, Flags; void *pPrivateDriverData; UINT PrivateDriverDataSize; UINT hContext; } ESCAPE;
static NTSTATUS (APIENTRY *EscapeFn)(const ESCAPE *);
static UINT Adapter;

static int esc(MW_ESC_VIDEO *e)
{
    ESCAPE x = { Adapter, 0, 0, 0, e, sizeof(*e), 0 };
    e->Hdr.Magic = MW_ESCAPE_MAGIC; e->Hdr.Op = MW_ESC_VIDEO_OP; e->Hdr.Status = -1;
    const NTSTATUS s = EscapeFn(&x);
    return s ? s : e->Hdr.Status;
}

int main(int c, char **v)
{
    static unsigned char b[0x200000];
    HMODULE g = LoadLibraryA("gdi32.dll");
    NTSTATUS (APIENTRY *all)(ENUM_ADAPTERS *) = (void *)GetProcAddress(g, "D3DKMTEnumAdapters");
    ENUM_ADAPTERS a = { 16 };
    MW_ESC_VIDEO e = { 0 };
    unsigned head = 0, n, pic = 0, bad = 0, us = 0, cp = 0, worst = 0;
    int s = -1, keep = c > 5 ? atoi(v[5]) : 8;
    setvbuf(stdout, NULL, _IONBF, 0);
    EscapeFn = (void *)GetProcAddress(g, "D3DKMTEscape");
    if (c < 4 || !all || !EscapeFn || all(&a)) { printf("clip width height [out]\n"); return 1; }
    e.Cmd = MW_VIDEO_OPEN; e.Width = atoi(v[2]); e.Height = atoi(v[3]);
    for (n = 0; n < a.NumAdapters && s; n++) { Adapter = a.Adapters[n].hAdapter; s = esc(&e); printf("adapter %u: open %08x session %u\n", n, s, e.Session); }
    if (s) return 1;
    FILE *f = fopen(v[1], "rb"), *o = c > 4 ? fopen(v[4], "wb") : NULL;
    if (!f) return 1;
    const unsigned size = e.Width * (e.Height + (e.Height + 1) / 2);
    unsigned char *out = VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    LARGE_INTEGER t0, t1, q; QueryPerformanceFrequency(&q); QueryPerformanceCounter(&t0);
    while (fread(b + head, 1, 4, f) == 4) {
        n = b[head] << 24 | b[head + 1] << 16 | b[head + 2] << 8 | b[head + 3];
        if (n > sizeof(b) - head - 4 || fread(b + head, 1, n, f) != n) break;
        if (!pic && !head) { head = n; continue; }
        e.Cmd = MW_VIDEO_DECODE; e.BitsVa = (ULONG_PTR)b; e.BitsSize = head + n; e.HeaderSize = head;
        e.OutVa = (ULONG_PTR)out; e.OutSize = size; e.Pitch = e.Width;
        s = esc(&e); pic++; us += e.DecodeUs; cp += e.CopyUs; if (e.DecodeUs > worst && pic > 1) worst = e.DecodeUs;
        if (s || e.Error) { if (bad++ < 5) printf("picture %u: %08x error %x\n", pic, s, e.Error); if (s) break; }
        if (o && (int)pic <= keep) fwrite(out, 1, size, o);
        head = 0;
    }
    QueryPerformanceCounter(&t1);
    if (pic) printf("%u pictures, %u bad, %.1f ms in all; decoding %u us, longest %u, copying %u us a picture\n", pic, bad,
                    (t1.QuadPart - t0.QuadPart) * 1e3 / q.QuadPart, us / pic, worst, cp / pic);
    if (o) fclose(o);
    e.Cmd = MW_VIDEO_CLOSE; printf("close %08x\n", esc(&e));
    return bad != 0;
}
