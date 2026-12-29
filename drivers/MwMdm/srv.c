#include "srv.h"
static HANDLE Drdi; static U8 Chunk[65536];
static ULONG g32(const U8 *p) { ULONG v; memcpy(&v, p, 4); return v; }
static long rd(HANDLE h, U64 o, void *b, ULONG n, ULONG *done) { long long a = (long long)o; IOS io = { 0 }; NTSTATUS s = ZwReadFile(h, 0, 0, 0, &io, b, n, &a, 0); *done = s >= 0 ? (ULONG)io.Info : 0; return s < 0; }
int srvopen(const USHORT *root, const USHORT *dr)
{
    US n = { 0, 0, dr }; OA o = { sizeof(o), 0, &n, 0x240, 0, 0 }; IOS io; while (dr[n.Length / 2]) n.Length += 2; if (!fsopen(root)) return 0;
    if (ZwCreateFile(&Drdi, 0x100081, &o, &io, 0, 0x80, 7, 1, 0x60, 0, 0) < 0) { Drdi = 0; S("no radio table file\r\n"); } return 1;
}
void srvclose(void) { fsclose(); if (Drdi) ZwClose(Drdi); Drdi = 0; }
static void p32(U8 *p, ULONG v) { memcpy(p, &v, 4); }
static ULONG pairs, copied; static U64 dsize(void) { NOI i = { 0 }; IOS io; if (Drdi) ZwQueryInformationFile(Drdi, &io, &i, sizeof(i), 34); return (U64)i.End; }
static long rfset(const U8 *in, ULONG n, U8 r[8])
{
    ULONG i, k ; U64 have = dsize(); memset(r, 0, 8); if (n != 0xBC) return -1; r[1] = in[1];
    if (in[0] == 1) { r[4] = 3; copied = 0; if (!have || in[4] != 3 || in[5] > 15) { r[0] = r[6] = 0xFF; return -1; } pairs = in[5]; for (i = 0; i < pairs; i++) if ((U64)g32(in + 8 + 8 * i) + g32(in + 12 + 8 * i) > have) { r[0] = 0xFE; r[6] = 0xFF; return -1; } return 0; }
    if (in[0] != 2) { r[0] = 0xFF; return -1; } if (copied) return 0;
    for (i = 0; i < pairs; i++) {
        ULONG from = g32(in + 8 + 12 * i), to = g32(in + 12 + 12 * i), b = g32(in + 16 + 12 * i); if (!b) continue;
        if (b > 0x10000 || to > 0x10000 - b || (U64)from + b > have) { r[0] = 0xFF; return -1; }
        k = 0; if (rd(Drdi, from, Chunk, b, &k) || k != b) { r[0] = 0xFF; return -1; } drdi(to, Chunk, b);
    }
    r[4] = in[4] == 1 ? 0 : 0xFF; copied = in[4] == 1; return 0;
}
static int is(const DATA *a, const char *n) { ULONG l = (ULONG)strlen(n); return a->n >= l && !memcmp(a->p, n, l) && (a->n == l || !a->p[l]); }
static long pin(const U8 *p, ULONG n)
{
    static const struct { const char *n; int v; } g[] = { { "GPIO_SIM1_HOT_PLUG", 51 }, { "GPIO_SIM2_HOT_PLUG", 52 }, { "GPIO_SIM1_SCLK", 88 }, { "GPIO_SIM1_SRST", 89 }, { "GPIO_SIM1_SIO", 90 }, { "GPIO_SIM2_SCLK", 91 }, { "GPIO_SIM2_SRST", 92 }, { "GPIO_SIM2_SIO", 93 } };
    DATA a; int i; a.p = p; a.n = n; for (i = 0; i < 8; i++) if (is(&a, g[i].n)) return g[i].v; return -1;
}
void srvrpc(const U8 *q, ULONG n)
{
    static U8 out[4096]; OUT r = { out, 24, sizeof(out), 0 }; DATA a[6]; ULONG op, c, i, o = 24, w = 2; long v[2] = { 0, 0 };
    if (n < 24) return; op = g32(q + 16); c = g32(q + 20); S("rpc "); X(op); if (c > 6) { S(" too many\r\n"); return; }
    for (i = 0; i < c; i++) { if (o + 4 > n) return; a[i].n = g32(q + o); a[i].p = q + o + 4; if (a[i].n > n - o - 4) { S(" bad length\r\n"); return; } o += 4 + ((a[i].n + 3) & ~3u); if (o > n) o = n; }
    for (i = 0; i < c; i++) { ULONG k; int text = a[i].n > 4; for (k = 0; k < a[i].n && a[i].p[k]; k++) if (a[i].p[k] < 32 || a[i].p[k] > 126) text = 0; S(" ["); X(a[i].n); S("]");
        if (text) { for (k = 0; k < a[i].n && k < 40 && a[i].p[k]; k++) { char t[2] = { (char)a[i].p[k], 0 }; S(t); } } else for (k = 0; k + 4 <= a[i].n && k < 48; k += 4) { S(" "); X(g32(a[i].p + k)); } }
    switch (op) {
    case 0x4001: v[0] = v[1] = -5; break;
    case 0x4002: v[0] = v[1] = c ? pin(a[0].p, a[0].n) : -2; if (v[0] == -1) v[0] = v[1] = -5; break;
    case 0x4003: v[0] = v[1] = 0; break;
    case 0x4004: v[0] = v[1] = -5; word(&r, (ULONG)-5); break;
    case 0x4005: {
        static const int t[2][7] = { { 0, 10, 0, 0, 0, 0, 1 }, { 1, 10, 0, 0, 0, 0, 2 } }; int s = c ? is(&a[0], "MD1_SIM1_HOT_PLUG_EINT") || is(&a[0], "MD1-SIM1-HOT-PLUG-EINT") ? 0 : is(&a[0], "MD1_SIM2_HOT_PLUG_EINT") || is(&a[0], "MD1-SIM2-HOT-PLUG-EINT") ? 1 : -1 : -1;
        ULONG k = c > 2 && a[2].n >= 4 ? g32(a[2].p) : 99; if (c < 3) v[0] = v[1] = -2; else if (k > 6) v[0] = v[1] = -12; else if (s < 0) v[0] = v[1] = -11; else v[1] = t[s][k]; break; }
    case 0x4006: v[0] = v[1] = 0; break;
    case 0x4007: v[0] = v[1] = -1; break;
    case 0x4009: v[0] = v[1] = -2; S(" UNKNOWN PIN QUESTION"); break;
    case 0x400D: case 0x4010: case 0x4016: case 0x4017: break;
    case 0x400E: { U8 m[68]; memset(m, 0x0F, sizeof(m)); word(&r, 0); add(&r, m, sizeof(m)); w = 0; break; }
    case 0x400F: word(&r, 0); add(&r, "", 1); w = 0; break;
    case 0x4012: v[1] = (long)rnd(); break;
    case 0x4013: if (n <= sizeof(out)) { memcpy(out, q, n); r.n = n; r.count = c; } w = 0; break;
    case 0x4014: { U8 m[8]; long s = c ? rfset(a[0].p, a[0].n, m) : -1; word(&r, (ULONG)s); add(&r, m, 8); w = 0; S(s ? " REFUSED" : " ok"); break; }
    case 0x4015: v[0] = v[1] = -1; break;
    case 0x5000: { U8 m[256]; ULONG k = product(m); if (!k) { v[0] = -1; break; } word(&r, 0); add(&r, m, k); w = 0; break; }
    case 0x5010: v[0] = -1; break;
    default: v[0] = -1; w = 1; S(" UNKNOWN");
    }
    for (i = 0; i < w; i++) word(&r, (ULONG)v[i]); if (w) { S(" = "); X((ULONG)v[0]); if (w > 1) { S(" "); X((ULONG)v[1]); } } S("\r\n");
    memcpy(out, q, 16); p32(out + 4, r.n); p32(out + 8, 33); p32(out + 16, op | 0xFFFF0000u); p32(out + 20, r.count); if (!post(1, out, r.n)) S("  answer did not fit\r\n");
}
