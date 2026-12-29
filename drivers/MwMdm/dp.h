__declspec(dllimport) PVOID MmAllocateContiguousMemorySpecifyCache(U64 n, U64 lo, U64 hi, U64 edge, ULONG cache);
__declspec(dllimport) void MmFreeContiguousMemorySpecifyCache(PVOID p, U64 n, ULONG cache);
__declspec(dllimport) U64 MmGetPhysicalAddress(PVOID p);
#define PITS 0x4000
#define BATS 0x2000
#define DRBS 0x800
#define SP   8
#define CH   16
typedef struct { USHORT a; U8 k, w; ULONG v, keep; } DPR;
#include "dptab.h"
static volatile U8 *Dp[2], *Rst; static volatile ULONG *Pit, *Bat, *Frg, *Drb; static U64 PitP, BatP, FrgP, DrbP; static volatile U8 *Rb[2 * CH]; static U64 Rp[2 * CH]; static volatile U8 *Sb[SP]; static U64 SbP[SP];
static ULONG Strange, PitAt, DrbAt, DpOn, DpIn, DpOut, DpLost; static U64 Late; static U64 Bare; static ULONG NextB, DpBare, DpTwice, DpSkip; static USHORT BatB[BATS], FrgB[BATS]; static ULONG BatW, FrgW, BatR, FrgR, LastF;
static volatile void *dpmem(ULONG n, U64 *pa) { volatile ULONG *p = MmAllocateContiguousMemorySpecifyCache(n, 0, 0xFFFFFFFFFull, 0, 0); ULONG i; if (!p) return 0; for (i = 0; i < n / 4; i++) p[i] = 0; *pa = MmGetPhysicalAddress((PVOID)p); return p; }
static void dpfree(void)
{
    int i; if (Pit) MmFreeContiguousMemorySpecifyCache((PVOID)Pit, PITS * 16, 0); if (Bat) MmFreeContiguousMemorySpecifyCache((PVOID)Bat, BATS * 8, 0); if (Frg) MmFreeContiguousMemorySpecifyCache((PVOID)Frg, BATS * 8, 0);
    if (Drb) MmFreeContiguousMemorySpecifyCache((PVOID)Drb, DRBS * 8 * 4, 0); for (i = 0; i < SP; i++) if (Sb[i]) MmFreeContiguousMemorySpecifyCache((PVOID)Sb[i], 0x10000, 0); for (i = 0; i < 2 * CH; i++) if (Rb[i]) MmFreeContiguousMemorySpecifyCache((PVOID)Rb[i], 0x10000, 0);
    Pit = Bat = Frg = Drb = 0; for (i = 0; i < SP; i++) Sb[i] = 0; for (i = 0; i < 2 * CH; i++) Rb[i] = 0;
}
static int dpwait(int w, ULONG a, ULONG m, ULONG want) { int i; for (i = 0; i < 20000; i++) { if ((R(Dp[w], a) & m) == want) return 1; KeStallExecutionProcessor(5); } S("data block "); X(a); V(" stays", R(Dp[w], a)); return 0; }
#ifndef PCTEST
__declspec(dllimport)
#endif
NTSTATUS ZwCreateKey(HANDLE *k, ULONG a, OA *o, ULONG t, US *c, ULONG opt, ULONG *d);
#define DPKN (2 * (4 + 2 * CH + SP))
typedef struct { ULONG t, ty, n; ULONG pad; U64 v[DPKN + 1]; } DPK;
static int dpkeep(DPK *b, int put)
{
    static unsigned short kn[] = L"Mem2", vn[] = L"At"; US k = { 8, 10, kn }, v = { 4, 6, vn }; OA o = { sizeof(o), K, &k, 0x240, 0, 0 }; HANDLE h; ULONG n = 0; NTSTATUS s;
    if (ZwCreateKey(&h, 0xF003F, &o, 0, 0, 1, 0) < 0) return 0; if (put) s = ZwSetValueKey(h, &v, 0, 3, b->v, sizeof(b->v)); else { s = ZwQueryValueKey(h, &v, 2, &b->t, sizeof(DPK), &n); if (s >= 0 && b->n != sizeof(b->v)) s = -1; if (s >= 0) { int i; U8 *f = (U8 *)&b->n + 4, *t = (U8 *)b->v; for (i = sizeof(b->v) - 1; i >= 0; i--) t[i] = f[i]; } }
    ZwClose(h); return s >= 0;
}
#define NOB 0xFFFF
static volatile U8 *where(ULONG f, ULONG b, U64 *p) { ULONG k = f ? CH + b / 16 : b / 32, o = f ? b % 16 * 4096 : b % 32 * 2048; *p = Rp[k] + o; return Rb[k] + o; }
static void lay(ULONG f, ULONG b) { ULONG *w = f ? &FrgW : &BatW; volatile ULONG *t = (f ? Frg : Bat) + 2 * *w; U64 p; volatile U64 *h = (volatile U64 *)where(f, b, &p); if (!f) *h = 0; t[0] = (ULONG)p; t[1] = (ULONG)(p >> 32); (f ? FrgB : BatB)[*w] = (USHORT)b; *w = *w + 1 == BATS ? 0 : *w + 1; if (f) FrgR++; else BatR++; }
static void back(ULONG f, ULONG id) { USHORT *m = f ? FrgB : BatB; ULONG b = m[id]; m[id] = NOB; lay(f, b); }
static int dpalloc(void)
{
    static DPK b; int i, old = dpkeep(&b, 0) && b.v[DPKN] == 0x4D574450;
    if (old) {
        U64 *v = b.v; ULONG k; Pit = (PVOID)v[0]; PitP = v[1]; Bat = (PVOID)v[2]; BatP = v[3]; Frg = (PVOID)v[4]; FrgP = v[5]; Drb = (PVOID)v[6]; DrbP = v[7]; for (i = 0; i < 2 * CH; i++) { Rb[i] = (PVOID)v[8 + 2 * i]; Rp[i] = v[9 + 2 * i]; } for (i = 0; i < SP; i++) { Sb[i] = (PVOID)v[8 + 4 * CH + 2 * i]; SbP[i] = v[9 + 4 * CH + 2 * i]; }
        for (k = 0; k < PITS * 4; k++) Pit[k] = 0; for (k = 0; k < DRBS * 8; k++) Drb[k] = 0; S("memory of the last start used again\r\n");
    } else {
        Pit = dpmem(PITS * 16, &PitP); Bat = dpmem(BATS * 8, &BatP); Frg = dpmem(BATS * 8, &FrgP); Drb = dpmem(DRBS * 8 * 4, &DrbP); for (i = 0; i < SP; i++) if (!(Sb[i] = dpmem(0x10000, &SbP[i]))) return 0; for (i = 0; i < 2 * CH; i++) if (!(Rb[i] = dpmem(0x10000, &Rp[i]))) return 0;
        if (!Pit || !Bat || !Frg || !Drb) return 0;
        { U64 *v = b.v; v[0] = (U64)Pit; v[1] = PitP; v[2] = (U64)Bat; v[3] = BatP; v[4] = (U64)Frg; v[5] = FrgP; v[6] = (U64)Drb; v[7] = DrbP; for (i = 0; i < 2 * CH; i++) { v[8 + 2 * i] = (U64)Rb[i]; v[9 + 2 * i] = Rp[i]; } for (i = 0; i < SP; i++) { v[8 + 4 * CH + 2 * i] = (U64)Sb[i]; v[9 + 4 * CH + 2 * i] = SbP[i]; } v[DPKN] = 0x4D574450; }
        if (!dpkeep(&b, 1)) return 0;
    }
    for (i = 0; i < BATS; i++) BatB[i] = FrgB[i] = NOB; BatW = FrgW = 0; for (i = 0; i < CH * 32; i++) lay(0, (ULONG)i); for (i = 0; i < CH * 16; i++) lay(1, (ULONG)i); BatR = FrgR = 0; LastF = NOB;
    __dsb(15); return 1;
}
static void dpreset(void) { W(Ifr, 0x208, R(Ifr, 0x208) & ~0x8000u); ms(1); W(Rst, 0xF50, 0x400000); ms(1); W(Ifr, 0x130, 1); ms(1); W(Ifr, 0x134, 1); ms(1); W(Rst, 0xF54, 0x400000); ms(1); W(Ifr, 0x208, R(Ifr, 0x208) | 0x8000); ms(1); }
static void owed(void)
{
    static const ULONG nowhere[7] = { 0x1C000045, 0, 0x00001101, 0, 0x010200C0, 0x09000900, 0x00000800 }; ULONG v = R(Dp[0], 0xD70), n = v >> 1 & 0x7FFF, i; DrbAt = (v >> 17) % DRBS; V("send place", v); if (n >= DRBS) n = 0;
    for (n = (n + 1) / 2; n; n--) {
        ULONG s = DrbAt / 2 % (32 * SP); volatile ULONG *d = Drb + 2 * DrbAt, *to = (volatile ULONG *)(Sb[s / 32] + s % 32 * 2048); U64 at = SbP[s / 32] + s % 32 * 2048; for (i = 0; i < 7; i++) to[i] = nowhere[i];
        d[0] = 28 << 16 | 5; d[1] = 0; d[2] = 28 << 16 | (ULONG)(at >> 32) << 8; d[3] = (ULONG)at; DrbAt = (DrbAt + 2) % DRBS;
    }
    __dsb(15);
}
static int dpstart(void)
{
    ULONG i, hi = 0; if ((R(Top, 0xB0) & 0x8000) || !(R(Ifr, 0x208) & 0x8000) || R(Ifr, 0x90) | R(Ifr, 0x94) | R(Ifr, 0xAC) | R(Ifr, 0xC8) | R(Ifr, 0xD8) | R(Ifr, 0xE8)) { S("data block clocks are off, left alone\r\n"); return 0; }
    if (!dpalloc()) { S("no memory for the data block\r\n"); dpfree(); return 0; }
    owed();
    for (i = 0; i < sizeof(Tab) / sizeof(Tab[0]); i++) {
        const DPR *r = Tab + i; volatile U8 *b = Dp[r->w]; ULONG v = r->v; U64 p = 0;
        if (r->k == 2) { if (!dpwait(r->w, r->a, r->v, 0)) { V("stopped at step", i); return 0; } continue; }
        if (!r->w) switch (r->a) {
        case 0x128: p = PitP; break; case 0x108: p = v == 0x30000000 ? BatP : FrgP; break; case 0xD10: p = DrbP; break; case 0xD20: p = DrbP + DRBS * 8; break; case 0xD30: p = DrbP + DRBS * 16; break; case 0xD40: p = DrbP + DRBS * 24; break;
        case 0x104: v = v & 0x10000 ? 0x80010000 | (CH * 16 - 1) : 0x80000000 | (CH * 32 - 1); break; }
        if (p) { hi = (ULONG)(p >> 32) & 0xFF; v = (ULONG)p; }
        else if (!r->w && (r->a == 0x12C || (r->a & 0xF8F) == 0xD04 || r->a == 0x10C) && v & 0x1000000) v = (v & ~0xFF000000u) | hi << 24;
        W(b, r->a, r->k ? (R(b, r->a) & r->keep) | v : v);
    }
    DpIn = DpOut = DpLost = 0; PitAt = 0; Late = 0; Bare = 0; DpBare = DpTwice = DpSkip = NextB = 0; DpOn = 1; V("data block started, steps", i); V("  events", R(Dp[0], 0x400)); return 1;
}
static void dpstop(void)
{
    int ok = 1; if (!Pit) return; if (!DpOn) { Pit = 0; return; } DpOn = 0; W(Dp[1], 0x1C, R(Dp[1], 0x1C) & ~0xF00u); ok &= dpwait(0, 0x88, 1u << 11, 1u << 11);
    W(Dp[0], 0x10C, R(Dp[0], 0x10C) & ~0x10000u); W(Dp[0], 0x100, 0x80000000); dpwait(0, 0x100, 0x80000000, 0); ok &= dpwait(0, 0x1B4, 1u << 23, 1u << 23);
    dpreset();
    V("data block stopped, idle", (ULONG)ok); V("  packets in", DpIn); V("  without contents", DpBare); V("  told twice", DpTwice); V("  skipped", DpSkip); V("  packets out", DpOut); V("  lost", DpLost); Pit = 0;
}
static ULONG used(void) { return (DrbAt + DRBS - (R(Dp[0], 0xD70) >> 17) % DRBS) % DRBS; }
int HwRoom(void) { return DpOn && used() < 2 * (32 * SP - 1); }
int HwSend(ULONG chan, const U8 *p, ULONG n)
{
    ULONG s = DrbAt / 2 % (32 * SP), i; volatile ULONG *d = Drb + 2 * DrbAt; volatile U64 *to = (volatile U64 *)(Sb[s / 32] + s % 32 * 2048); U64 at = SbP[s / 32] + s % 32 * 2048;
    if (!DpOn || !n || n > 2040) return -1; if (used() >= 2 * (32 * SP - 1)) return 0; for (i = 0; R(Dp[0], 0xB0) & 0x80000000; i++) { if (i == 50) return 0; KeStallExecutionProcessor(1); }
    for (i = 0; i < n; i += 8) { U64 w = 0; ULONG k; if (n - i >= 8) w = *(const __unaligned U64 *)(p + i); else for (k = 0; k < n - i; k++) w |= (U64)p[i + k] << 8 * k; to[i / 8] = w; }
    d[0] = n << 16 | 5; d[1] = chan << 16; d[2] = n << 16 | (ULONG)(at >> 32) << 8; d[3] = (ULONG)at; __dsb(15); DrbAt = (DrbAt + 2) % DRBS; W(Dp[0], 0xB0, 0x80000004); DpOut++; return 1;
}
static void give(ULONG *n, ULONG f) { if (*n && dpwait(0, 0x104, 0x80000000, 0)) { W(Dp[0], 0x104, 0x80000000 | f << 16 | *n); *n = 0; } }
static ULONG bare(U64 *b)
{
    ULONG k = BatB[NextB], n, w, i; U64 p; volatile U64 *q; const U8 *h = (const U8 *)b; if (k == NOB) return 0; q = (volatile U64 *)where(0, k, &p); b[0] = q[0];
    n = h[0] >> 4 == 4 ? (ULONG)h[2] << 8 | h[3] : h[0] >> 4 == 6 ? ((ULONG)h[4] << 8 | h[5]) + 40 : 0; if (n < 20 || n > 2040) return 0;
    __dsb(15); w = (n + 7) / 8; for (i = 0; i < w; i++) b[i] = q[i]; return n;
}
static int dppoll(void)
{
    static ULONG chan; static U64 b[514]; ULONG n = 0, wr; if (!DpOn) return 0;
    wr = R(Dp[0], 0xC60) & 0x3FFFF; if (wr >= PITS) return 0;
    while (PitAt != wr && n < 256) {
        volatile ULONG *e = Pit + 4 * PitAt; ULONG a = e[0], l = a >> 16, id = (a >> 3 & 0x1FFF) | (e[3] << 5 & 0xE000), i; __dsb(15);
        if (!a || (!(a & 1) && !e[1])) { U64 now = us(); ULONG l0 = 0; if (!Late) Late = now; if (!a && !e[1] && e[3] < 0x100 && (now - Bare < 100000 || now - Late > 2000)) l0 = bare(b);
            if (l0) { if (!DpBare) V("  first entry without contents", PitAt); Bare = now; Late = 0; DpIn++; DpBare++; Cb.Packet(Cb.Ctx, chan, (const U8 *)b, l0); back(0, NextB); NextB = NextB + 1 == BATS ? 0 : NextB + 1; e[0] = e[1] = e[2] = e[3] = 0; PitAt = PitAt + 1 == PITS ? 0 : PitAt + 1; n++; continue; }
            if (now - Late < 20000) break; DpSkip++; Late = 0; e[0] = e[1] = e[2] = e[3] = 0; PitAt = PitAt + 1 == PITS ? 0 : PitAt + 1; n++; continue; } Late = 0;
        if (a & 1) chan = a >> 16 & 0xFF;
        else {
            ULONG f = a >> 2 & 1, k = id < BATS ? (f ? FrgB : BatB)[id] : NOB;
            if (!f && id < BATS && (k == NOB || (id + BATS - NextB) % BATS > CH * 32)) { DpTwice++; e[0] = e[1] = e[2] = e[3] = 0; PitAt = PitAt + 1 == PITS ? 0 : PitAt + 1; n++; continue; }
            if (!f) while (NextB != id) { ULONG l0 = bare(b); if (l0) { DpIn++; DpBare++; Cb.Packet(Cb.Ctx, chan, (const U8 *)b, l0); } if (BatB[NextB] != NOB) back(0, NextB); NextB = NextB + 1 == BATS ? 0 : NextB + 1; }
            if (k == NOB) { V("  strange buffer", id); Strange++; break; }
            { U64 p; volatile U8 *d = where(f, k, &p); ULONG off = e[1] - (ULONG)p, z = f ? 4096 : 2048; if (off >= z || l > z - off) { V("  strange place", off); Strange++; break; }
              if (l < 20) DpLost++; else {
                const U8 *h = (const U8 *)b + (off & 7); volatile U64 *q = (volatile U64 *)(d + (off & ~7u)); ULONG w = ((off & 7) + l + 7) / 8, want; for (i = 0; i < w; i++) b[i] = q[i];
                want = h[0] >> 4 == 4 ? (ULONG)h[2] << 8 | h[3] : h[0] >> 4 == 6 && l >= 40 ? ((ULONG)h[4] << 8 | h[5]) + 40 : 0; if (want < 20 || want > l) DpLost++; else { DpIn++; Cb.Packet(Cb.Ctx, chan, h, want); } } }
            if (!f) { back(0, id); NextB = id + 1 == BATS ? 0 : id + 1; } else if (LastF != id) { if (LastF != NOB) back(1, LastF); LastF = id; }
        }
        e[0] = e[1] = e[2] = e[3] = 0; PitAt = PitAt + 1 == PITS ? 0 : PitAt + 1; n++;
    }
    __dsb(15); give(&BatR, 0); give(&FrgR, 1); if (n) { W(Dp[0], 0x460, 0xFFFFFFFF); if (dpwait(0, 0x124, 0x80000000, 0)) W(Dp[0], 0x124, 0x80000000 | n); }
    return n || Late ? (int)n + 1 : 0;
}
