// mwlog: MwGpuKmd's log while Windows runs (MW_ESC_READ_LOG), without the reboot to Android gpulog.sh needs.
//   mwlog            the whole ring, oldest first, to stdout
//   mwlog -f FILE    follows it: what is new every 100 ms is appended to FILE, each line with the local time it
//                    was seen (to line it up with process exits and other events). Runs until killed.
// SPDX-License-Identifier: MIT
#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <stdio.h>
#include <stdlib.h>
#include "../../drivers/MwGpuKmd/MwUapi.h"
#pragma comment(lib, "gdi32.lib")

#define RING 0x40000
static D3DKMT_HANDLE g_ad;
static unsigned char g_buf[RING];

static int read_log(MW_ESC_LOG *e)
{
    D3DKMT_ESCAPE esc = { 0 };
    memset(e, 0, sizeof(*e));
    e->Hdr.Magic = MW_ESCAPE_MAGIC; e->Hdr.Op = MW_ESC_READ_LOG; e->Hdr.Status = -1;
    e->Va = (ULONG_PTR)g_buf; e->Size = sizeof(g_buf);
    esc.hAdapter = g_ad;
    esc.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    esc.pPrivateDriverData = e;
    esc.PrivateDriverDataSize = sizeof(*e);
    return D3DKMTEscape(&esc) >= 0 && e->Hdr.Status == 0 && e->Len;
}

static int open_adapter(void)
{
    D3DKMT_ENUMADAPTERS2 ea = { 0 };
    if (D3DKMTEnumAdapters2(&ea) < 0 || !ea.NumAdapters) return 0;
    D3DKMT_ADAPTERINFO *ai = (D3DKMT_ADAPTERINFO *)calloc(ea.NumAdapters, sizeof(*ai));
    ea.pAdapters = ai;
    if (D3DKMTEnumAdapters2(&ea) >= 0)
        for (ULONG i = 0; i < ea.NumAdapters && !g_ad; i++) {
            MW_ESC_LOG e;
            g_ad = ai[i].hAdapter;
            if (!read_log(&e)) g_ad = 0;
        }
    free(ai);
    return g_ad != 0;
}

static size_t new_text(const MW_ESC_LOG *e, unsigned long long from, unsigned char *out)
{
    unsigned long long n = e->Total - from;
    size_t k = 0;
    if (e->Total <= from) return 0;
    if (n > e->Len) n = e->Len;
    for (unsigned long long i = 0; i < n; i++) {
        long long p = (long long)e->Pos - (long long)n + (long long)i;
        if (p < 0) p += e->Len;
        out[k++] = g_buf[p];
    }
    return k;
}

int main(int argc, char **argv)
{
    static unsigned char text[RING];
    MW_ESC_LOG e;
    if (!open_adapter()) { fprintf(stderr, "mwlog: no adapter answers MW_ESC_READ_LOG\n"); return 1; }
    if (argc < 3 || strcmp(argv[1], "-f")) {
        if (!read_log(&e)) return 1;
        if (e.Wrapped) fwrite(g_buf + e.Pos, 1, e.Len - e.Pos, stdout);
        fwrite(g_buf, 1, e.Pos, stdout);
        return 0;
    }
    unsigned long long seen = 0;
    int bol = 1;
    if (read_log(&e)) seen = e.Total;
    for (;;) {
        Sleep(100);
        if (!read_log(&e)) continue;
        size_t n = new_text(&e, seen, text);
        if (e.Total - seen > e.Len) fprintf(stderr, "mwlog: %llu bytes lost\n", e.Total - seen - e.Len);
        seen = e.Total;
        if (!n) continue;
        FILE *f = fopen(argv[2], "ab");
        if (!f) continue;
        SYSTEMTIME t;
        GetLocalTime(&t);
        for (size_t i = 0; i < n; i++) {
            if (bol) fprintf(f, "[%02u:%02u:%02u.%03u] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
            fputc(text[i], f);
            bol = text[i] == '\n';
        }
        fclose(f);
    }
}
