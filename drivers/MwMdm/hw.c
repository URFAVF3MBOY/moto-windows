typedef long NTSTATUS; typedef unsigned long ULONG; typedef unsigned short USHORT; typedef unsigned long long U64; typedef void *PVOID; typedef void *HANDLE; typedef unsigned char U8;
typedef struct { USHORT Length, MaximumLength; unsigned short *Buffer; } US;
typedef struct { ULONG Length; HANDLE Root; US *Name; ULONG Attributes; PVOID Sd, Qos; } OA;
typedef struct { ULONG TitleIndex, Type, DataLength; U8 Data[16]; } KVP;
__declspec(dllimport) PVOID MmMapIoSpaceEx(U64 pa, U64 n, ULONG prot);
__declspec(dllimport) void MmUnmapIoSpace(PVOID va, U64 n);
__declspec(dllimport) NTSTATUS ZwOpenKey(HANDLE *k, ULONG a, OA *o);
__declspec(dllimport) NTSTATUS ZwQueryValueKey(HANDLE k, US *n, ULONG c, PVOID b, ULONG l, ULONG *r);
__declspec(dllimport) NTSTATUS ZwSetValueKey(HANDLE k, US *n, ULONG t, ULONG ty, PVOID d, ULONG l);
__declspec(dllimport) NTSTATUS ZwFlushKey(HANDLE k);
__declspec(dllimport) NTSTATUS ZwClose(HANDLE k);
__declspec(dllimport) NTSTATUS KeDelayExecutionThread(int mode, int alert, long long *t);
__declspec(dllimport) void KeStallExecutionProcessor(ULONG us);
#include "rt.h"
#include "hw.h"
__declspec(dllimport) void KeQuerySystemTimePrecise(long long *t);
void __dsb(unsigned int); void __isb(unsigned int); __int64 _ReadStatusReg(int);
#pragma intrinsic(__dsb, __isb, _ReadStatusReg)
void Smc4(U64 *x);
static volatile U8 *Spm, *Ifr, *Top, *Ap, *Md, *Sta, *Shm; static char t[200000]; static ULONG tn; static HANDLE K;
static ULONG R(volatile U8 *b, ULONG o) { ULONG v = *(volatile ULONG *)(b + o); __dsb(15); return v; }
static void W(volatile U8 *b, ULONG o, ULONG v) { *(volatile ULONG *)(b + o) = v; __dsb(15); }
void S(const char *s) { while (*s && tn < sizeof(t) - 1) t[tn++] = *s++; }
void X(ULONG v) { int d = 8; while (d--) { char c[2] = { "0123456789abcdef"[(v >> (4 * d)) & 15], 0 }; S(c); } }
static void V(const char *n, ULONG v) { S(n); S(" "); X(v); S("\r\n"); }
static U64 us(void) { return _ReadStatusReg(0x5F02) * 1000000 / _ReadStatusReg(0x5F00); }
static void ms(int n) { long long d = -10000ll * n; KeDelayExecutionThread(0, 0, &d); }
static ULONG tw; static void file(void);
static void save(void) { if (tn > 60000) { file(); return; } { static unsigned short n[] = L"Out"; US b = { 6, 8, n }; ZwSetValueKey(K, &b, 0, 3, t, tn); } file(); }
static void stage(ULONG v, const char *n) { static unsigned short w[] = L"Stage"; US b = { 10, 12, w }; S("-- "); S(n); S("\r\n"); save(); ZwSetValueKey(K, &b, 0, 4, &v, 4); ZwFlushKey(K); }
static U64 smc(const char *n, U64 a, U64 b)
{
    U64 x[8] = { 0xC2000505, a, b, 0, 0, 0, 0, 0 }; Smc4(x); S(n); S(": "); X((ULONG)x[0]); S(" "); X((ULONG)x[1]); S(" "); X((ULONG)x[2]); S(" "); X((ULONG)x[3]); S("\r\n"); return x[0];
}
static int until(volatile U8 *b, ULONG o, ULONG m, ULONG want, const char *n)
{
    U64 e = us() + 100000; while ((R(b, o) & m) != want) { if (us() > e) { V(n, R(b, o)); S("   did not settle\r\n"); return 0; } KeStallExecutionProcessor(10); } return 1;
}
static int off(void)
{
    ULONG c; W(Ifr, 0xC54, 1u << 9); if (!until(Ifr, 0xC5C, 1u << 9, 1u << 9, "prot 1")) { W(Ifr, 0xC58, 1u << 9); return 0; }
    W(Ifr, 0xC64, 3u << 16); if (!until(Ifr, 0xC6C, 3u << 16, 3u << 16, "prot 2")) { W(Ifr, 0xC68, 3u << 16); W(Ifr, 0xC58, 1u << 9); return 0; }
    c = R(Spm, 0xE00) & ~4u; W(Spm, 0xE00, c); if (!until(Spm, 0xF34, 1, 0, "status")) return 0;
    W(Spm, 0xF2C, R(Spm, 0xF2C) | 3); W(Spm, 0xE00, c & ~1u); smc("radio off", 7, 1); W(Top, 0, R(Top, 0) | 0x300); return 1;
}
static HWCB Cb;
#include "dp.h"
#define VMODEM 0x252
#define V0825  0x84
#define V0575  0x5C
static volatile U8 *Pm;
static int pmwait(ULONG st) { int i; for (i = 0; i < 1000; i++) { if ((R(Pm, 0x8E8) >> 1 & 7) == st) return 1; KeStallExecutionProcessor(1); } return 0; }
static int pmread1(ULONG r) { int v; if (!pmwait(0)) return -1; W(Pm, 0x8C0, 0xC4000000 | r); if (!pmwait(6)) return -1; v = R(Pm, 0x8D4) & 0xFF; W(Pm, 0x8E4, 1); return v; }
static int pmread(ULONG r) { int i; for (i = 0; i < 4; i++) { int a = pmread1(r), b = pmread1(r); if (a >= 0 && a == b) return a; } return -1; }
static int volt(void)
{
    int v = pmread(VMODEM), s = pmread(0x25A), n; V("modem voltage", (ULONG)v); V("memory voltage", (ULONG)s);
    if (s != 0x44) { S("memory voltage not as expected, not started\r\n"); return 0; }
    if (v == V0825) return 1;
    if (v < V0575 || v > V0825 || (R(Spm, 0xE00) & 0xF) != 8) { S("modem voltage out of range or modem on, not started\r\n"); return 0; }
    if (!pmwait(0)) return 0; W(Pm, 0x8C4, V0825); W(Pm, 0x8C0, 0xE4000000 | VMODEM); if (!pmwait(0)) return 0; ms(2);
    n = pmread(VMODEM); V("modem voltage set, reads", (ULONG)n); return n == V0825;
}
static int on(void)
{
    ULONG c; W(Top, 0, R(Top, 0) & ~0x300u); W(Spm, 0, 0x0B160001); W(Spm, 8, R(Spm, 8) | 0x4000); smc("radio on", 7, 0);
    W(Spm, 0xF2C, R(Spm, 0xF2C) & ~3u); c = R(Spm, 0xE00) | 1; W(Spm, 0xE00, c); c |= 4; W(Spm, 0xE00, c);
    if (!until(Spm, 0xF34, 1, 1, "status")) return 0;
    W(Ifr, 0xC68, 3u << 16); W(Ifr, 0xC58, 1u << 9); return 1;
}
#define SH(o) (*(volatile ULONG *)(Shm + (o) - 0x10000))
static const ULONG RxLen[16] = { 0x14000, 0x14000, 0xA000, 0x14000, 0x5000, 0x5000, 0x10000, 0, 0x2000 }, TxLen[16] = { 0x20000, 0xA000, 0x2000, 0xA000, 0x5000, 0x5000, 0x10000, 0, 0x2000 },
                   ExLen[16] = { 0x3000, 0x8000, 0x2000, 0, 0, 0, 0x2000 };
static ULONG Ring[16];
static ULONG ring(ULONG at, ULONG rx, ULONG tx)
{
    ULONG n = rx + tx + 0x28; SH(at) = 0xEE0000EE; SH(at + 4) = 0xEE0000EE; SH(at + 0x10) = rx; SH(at + 0x1C) = tx; SH(at + n - 8) = 0xFF0000FF; SH(at + n - 4) = 0xFF0000FF; return at + n;
}
static void rings(void)
{
    ULONG i, at; stage(9, "queues"); for (i = 0x10000; i < 0x120000; i += 4) SH(i) = 0;
    for (at = 0x39000, i = 0; i < 16; i++) { Ring[i] = at; at = ring(at, RxLen[i], TxLen[i]); } V("queues end", at);
    for (at = 0xED400, i = 0; i < 16; i++) at = ring(at, ExLen[i], ExLen[i]); V("spare queues end", at); __dsb(15);
}
#define AT(k) SH(d + (rd + (k)) % len)
int srvopen(const unsigned short *root, const unsigned short *dr); void srvclose(void); void fspacket(const U8 *p, ULONG n); void srvrpc(const U8 *p, ULONG n);
static volatile U8 *Tags, *Cache; static ULONG Bells, Up; static USHORT Seq[256]; static U64 UpAt; static U8 Pk[0x4000]; static HANDLE LogF; static ULONG Verbose;
#define TX(q) (Ring[q] + 8 + 0xC)
int post(ULONG q, U8 *p, ULONG n)
{
    ULONG c = Ring[q] + 8, d = c + 0x18 + RxLen[q], len = TxLen[q], rd = SH(c + 0xC), wr = SH(c + 0x10), z = (n + 0x17) & ~7u, i, ch = *(USHORT *)(p + 8);
    if (rd >= len || wr >= len) { S("  send queue broken\r\n"); return 0; } if ((rd + len - wr - 1) % len < z) return 0;
    *(ULONG *)(p + 8) = ch | (ULONG)(Seq[ch & 255]++ & 0x7FFF) << 16 | ((ch == 15 || ch == 33) && Up ? 0 : 0x80000000u);
#define PT(k, v) SH(d + (wr + (k)) % len) = (v)
    PT(0, 0xAABBAABB); PT(4, n); for (i = 0; i < z - 16; i += 4) PT(8 + i, i < n ? *(ULONG *)(p + i) & (n - i >= 4 ? ~0u : (1u << 8 * (n - i)) - 1) : 0); PT(z - 8, 0xCCDDEEFF); PT(z - 4, 0xCCDDEEFF);
    __dsb(15); wr += z; if (wr >= len) wr -= len; SH(c + 0x10) = wr; __dsb(15); Bells |= 1u << q; return 1;
}
static void ring_bells(void) { ULONG q; for (q = 0; q < 16; q++) if (Bells >> q & 1 && !(R(Ap, 4) & 1u << q)) { Bells &= ~(1u << q); W(Ap, 4, 1u << q); W(Ap, 0xC, q); } }
static ULONG T4(ULONG o) { return *(volatile ULONG *)(Tags + o); }
ULONG product(U8 *to)
{
    ULONG at = 0, i, k; static const ULONG n[4] = { 0x646F7270, 0x5F746375, 0x61746164, 0 };
    for (i = 0; i < 100 && at < 0xFF00; i++) { if (T4(at) == n[0] && T4(at + 4) == n[1] && T4(at + 8) == n[2] && !(T4(at + 12) & 0xFF)) { ULONG o = T4(at + 64), l = T4(at + 68); if (l > 256 || o > 0xFE00) return 0; for (k = 0; k < l; k += 4) *(ULONG *)(to + k) = T4(o + k); return l; } k = T4(at + 72); if (k <= at) break; at = k; }
    S(" no product data"); return 0;
}
ULONG rnd(void) { U64 v = us() * 6364136223846793005ull + 1442695040888963407ull; return (ULONG)(v >> 32) ^ (ULONG)_ReadStatusReg(0x5F02); }
void drdi(ULONG at, const U8 *p, ULONG n) { ULONG i; for (i = 0; i < n; i += 4) SH(0x110000 + at + i) = *(ULONG *)(p + i); }
static void blocks(void)
{
    static const ULONG b[20][4] = { { 0x400, 0x400, 0x8000, 0x8000 }, { 0x5000, 0x80, 0x1E000, 0x80 }, { 0x200, 0x400, 0x9000, 0x8000 }, { 0x200, 0x80, 0x8000, 0x80 }, { 0x200, 0x80, 0x8000, 0x80 }, { 0x200, 0x80, 0x20000, 0x80 },
        { 0 }, { 0 }, { 0 }, { 0 }, { 0 }, { 0 }, { 0 }, { 0 }, { 0 }, { 0 }, { 0 }, { 0x80, 0x80, 0x280, 0x80 }, { 0x200, 0x400, 0x4000, 0x4000 }, { 0x10400, 0x10400, 0x82000, 0x82000 } }; ULONG i;
    for (i = 0; i < 20; i++) { ULONG o = 0x28000 + 64 * i, e = !b[i][0]; SH(o + 20) = e ? 0x80 : b[i][0]; SH(o + 24) = e ? 0x80 : b[i][2]; SH(o + 28) = 0xEEFF0011; SH(o + 52) = e ? 0x80 : b[i][1]; SH(o + 56) = e ? 0x80 : b[i][3]; SH(o + 60) = 0xEEFF0011; }
    for (i = 0; i < 0x981000; i += 8) *(volatile U64 *)(Cache + i) = 0; __dsb(15);
}
static ULONG word(ULONG o) { return *(ULONG *)(Pk + o); }
static void tell(ULONG m, ULONG v) { ULONG p[4]; p[0] = ~0u; p[1] = m; p[2] = 3; p[3] = v; post(0, (U8 *)p, 16); }
int memcmp(const void *a, const void *b, unsigned long long n);
static void take(ULONG q, ULONG n, U64 a)
{
    ULONG ch = word(8) & 0xFFFF, i;
    if (ch == 14) { fspacket(Pk, n); return; } if (ch == 32) { srvrpc(Pk, n); return; }
    if (ch == 10) { if (Verbose) { S("modem: "); for (i = 16; i < n; i++) { char c[2] = { (char)Pk[i], 0 }; S(c); } S("\r\n"); } Cb.At(Cb.Ctx, Pk + 16, n - 16); return; }
    S("q"); X(q); S(" ch "); X(ch); S(" len "); X(n); S(":"); for (i = 0; i < n && i < 0x60; i += 4) { S(" "); X(word(i)); } S("\r\n");
    if (ch == 0) { if (word(4) == 0) { S("*** SECOND HANDSHAKE FROM THE MODEM ***\r\n"); Up = 1; UpAt = us(); } else S("*** CONTROL MESSAGE ***\r\n"); }
    if (ch == 2 && Up) { ULONG m = word(4); if (m == 0x105) tell(m, 4000); else if (m == 0x114 || m == 0x116) tell(m + 1, word(12)); else if (m == 0x110) tell(0x10E, 1); }
}
static int fetch(ULONG q, U64 a)
{
    ULONG c = Ring[q] + 8, d = c + 0x18, len = RxLen[q], n = 0, i, rd, wr;
    while (len && (rd = SH(c), wr = SH(c + 4), rd != wr) && n < 40) {
        ULONG h, b, z; __dsb(15); if (rd >= len || wr >= len || (rd & 7)) { S("  queue broken\r\n"); return -1; }
        h = AT(0); b = AT(4); z = (b + 0x17) & ~7u; if (h != 0xAABBAABB || b < 16 || b > len - 24 || b > sizeof(Pk)) { S("  bad packet "); X(h); V("", b); return -1; }
        for (i = 0; i < b; i += 4) *(ULONG *)(Pk + i) = AT(8 + i);
        rd += z; if (rd >= len) rd -= len; SH(c) = rd; __dsb(15); n++; take(q, b, a);
    }
    return (int)n;
}
static void text(ULONG from, ULONG to)
{
    ULONG o, k = 0; char b[128]; for (o = from; o < to && tn < 190000; o++) { U8 c = (U8)(SH(o & ~3u) >> 8 * (o & 3)); if (c >= 32 && c < 127 && k < 126) { b[k++] = (char)c; continue; } if (k > 4) { b[k] = 0; S("   \""); S(b); S("\"\r\n"); } k = 0; }
}
static U64 Since, Saved; static int Dead;
int HwUp(void) { return (int)Up; }
int HwPoll(void)
{
    ULONG r, i; int n = 0, k; U64 now; if (Dead) return -1; now = us();
    r = R(Ap, 0x10); if (r & 0xFFFF) W(Ap, 0x14, r & 0xFFFF);
    for (i = 0; i < 16; i++) { k = fetch(i, Since); if (k < 0) { Dead = 1; break; } n += k; } k = dppoll(); if (k > 0) n += k; ring_bells();
    if (Strange) { S("the data block writes to a place that is not ours\r\n"); Dead = 1; }
    if (r & 0xFFFF0000) { S("modem reports trouble "); X(r); V(" at", (ULONG)(now - Since)); W(Ap, 0x14, r); ms(300); for (i = 0; i < 16; i++) fetch(i, Since); text(0x10000, 0x16800); Dead = 1; }
    if (now - Saved > 2000000 || Dead) { Saved = now; file(); }
    return Dead ? -1 : n;
}
int HwAt(const U8 *p, ULONG n)
{
    static ULONG b[260]; U8 *d = (U8 *)(b + 4); ULONG i; if (!n || n > 1000 || Dead) return 0; for (i = 0; i < n; i++) d[i] = p[i]; b[0] = 0; b[1] = n + 16; b[2] = 12; b[3] = 0;
    if (Verbose) { S("we say: "); for (i = 0; i < n; i++) { char c[2] = { (char)p[i], 0 }; S(c); } S("\r\n"); } i = post(5, (U8 *)b, n + 16); ring_bells(); return (int)i;
}
static int answer(void)
{
    static const ULONG Hs2[] = { 0x4001E800, 0x800, 0x4001F000, 0x800, 0x40000000, 0x120000, 0x48000000, 0x3560000 };
    ULONG i; U64 a = us(); long long tm;
    for (i = 0; i < sizeof(Hs1) / 4; i++) if (R(Ap, 0x100 + 4 * i) != Hs1[i]) { S("first message differs from the known one at "); X(4 * i); V("", R(Ap, 0x100 + 4 * i)); return 0; }
    W(Ap, 0x14, 0x8000); KeQuerySystemTimePrecise(&tm);
    for (i = 0; i < sizeof(Rt) / 4; i++) SH(0x1E800 + 4 * i) = i == 0x80 / 4 ? (ULONG)a * 2654435761u : i == 0xE0 / 4 ? (ULONG)(tm / 10000000 - 11644473600ll) : Rt[i];
    __dsb(15);
    W(Ap, 0x1F0, 0); W(Ap, 0x1F4, 0xAC); W(Ap, 0x1F8, 1); W(Ap, 0x1FC, 0x5555FFFF); for (i = 0; i < 0x9C; i += 4) W(Ap, 0x200 + i, 0);
    W(Ap, 0x200, 0x43434349); W(Ap, 0x204, 0x1000); W(Ap, 0x244, 2); for (i = 0; i < 8; i++) W(Ap, 0x248 + 4 * i, Hs2[i]); W(Ap, 0x298, 0x43434349);
    stage(17, "answer sent"); if (R(Ap, 4) & 0x8000) { S("line 15 busy\r\n"); return 0; }
    W(Ap, 4, 0x8000); W(Ap, 0xC, 15); return 1;
}
static int On;
void HwStop(void) { if (!On) return; stage(20, "data block off"); dpstop(); stage(15, "off again"); off(); On = 0; stage(16, "done"); }
int HwStart(volatile long *run)
{
    ULONG i, r = 0; U64 a; int wasOn = (R(Spm, 0xE00) & 0xF) == 0xD; tn = tw = 0; Up = Bells = 0; Dead = 0; Strange = 0; for (i = 0; i < 256; i++) Seq[i] = 0;
    if ((!wasOn && ((R(Spm, 0xE00) & 0xF) != 8 || (R(Spm, 0xF2C) & 3) != 3)) || R(Ifr, 0x90) | R(Ifr, 0x94) | R(Ifr, 0xAC) | R(Ifr, 0xC8) | R(Ifr, 0xD8) | R(Ifr, 0xE8)) { S("not as after a normal start, nothing done\r\n"); save(); return 0; }
    stage(10, "mailbox reset"); W(Ifr, 0xF50, 1u << 26); W(Ifr, 0xF54, 1u << 26); W(Ap, 0x14, R(Ap, 0x10));
    for (i = 0; i < 0x200; i += 4) { W(Md, 0x100 + i, 0); W(Ap, 0x100 + i, 0); }
    for (i = 0; i < 0x10000; i += 4) *(volatile ULONG *)(Shm + i) = 0; __dsb(15);
    W(Ap, 0x2F4, 0x7274626E); W(Ap, 0x2F8, 0x40010800); W(Ap, 0x2FC, 0x6000); rings(); blocks();
    if (wasOn) { stage(11, "boot check"); for (i = 0; i < 100 && smc("check", 6, 3); i++) ms(20); smc("flags", 6, 2); smc("boot status", 6, 4); }
    stage(12, "power off"); if (!off()) { save(); return 0; } stage(18, "voltage"); if (!volt()) { save(); return 0; } stage(13, "power on"); On = 1; if (!on()) { HwStop(); return 0; }
    stage(19, "data block"); if (!dpstart()) { HwStop(); return 0; } stage(14, "let go"); smc("let go", 6, 0); a = Since = Saved = us();
    while (us() - a < 3000000 && *run) { r = R(Ap, 0x10); if (r & 0x8000) break; ms(1); }
    smc("boot status", 6, 4); if (!(r & 0x8000)) { S("no first message\r\n"); HwStop(); return 0; } S("FIRST MESSAGE\r\n"); if (!answer()) { HwStop(); return 0; } Since = us(); save(); return 1;
}
typedef struct { U64 a, b; } IOS;
__declspec(dllimport) NTSTATUS ZwCreateFile(HANDLE *h, ULONG acc, OA *o, IOS *io, long long *sz, ULONG attr, ULONG share, ULONG disp, ULONG opt, PVOID ea, ULONG eal);
__declspec(dllimport) NTSTATUS ZwWriteFile(HANDLE f, HANDLE e, PVOID a, PVOID c, IOS *io, PVOID b, ULONG n, long long *at, ULONG *k);
__declspec(dllimport) NTSTATUS ZwFlushBuffersFile(HANDLE f, IOS *io);
static void file(void)
{
    IOS io; long long at = tw; ULONG n = tn; if (LogF && n > tw && ZwWriteFile(LogF, 0, 0, 0, &io, t + tw, n - tw, &at, 0) >= 0) { tw = n; ZwFlushBuffersFile(LogF, &io); }
}
static const struct { volatile U8 **p; U64 at; ULONG n, how; } Maps[] = { { &Spm, 0x1C001000, 0x1000, 0x204 }, { &Ifr, 0x10001000, 0x1000, 0x204 }, { &Top, 0x10000000, 0x1000, 0x204 }, { &Ap, 0x10209000, 0x1000, 0x204 }, { &Md, 0x1020A000, 0x1000, 0x204 },
    { &Sta, 0x1020E000, 0x1000, 0x204 }, { &Pm, 0x1C804000, 0x1000, 0x204 }, { &Dp[0], 0x1022D000, 0x1000, 0x204 }, { &Dp[1], 0x10014000, 0x1000, 0x204 }, { &Rst, 0x10270000, 0x1000, 0x204 }, { &Shm, 0x8E010000, 0x110000, 0x204 }, { &Tags, 0xBF8F0000, 0x10000, 0x204 }, { &Cache, 0x8AD80000, 0x981000, 0x404 } };
#define ROOT L"\\??\\C:\\mwgpu\\md"
void HwClose(void)
{
    ULONG i; HwStop(); srvclose(); if (LogF) { file(); ZwClose(LogF); LogF = 0; } for (i = 0; i < sizeof(Maps) / sizeof(Maps[0]); i++) { if (*Maps[i].p) MmUnmapIoSpace((PVOID)*Maps[i].p, Maps[i].n); *Maps[i].p = 0; }
    if (K) ZwClose(K); K = 0;
}
int HwOpen(const HWCB *cb)
{
    static unsigned short kn[] = L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\MwMdm", vn[] = L"Verbose", lf[] = ROOT L"\\mwmdm.txt"; US k = { sizeof(kn) - 2, sizeof(kn), kn }, vb = { sizeof(vn) - 2, sizeof(vn), vn }, ln = { sizeof(lf) - 2, sizeof(lf), lf };
    OA o = { sizeof(o), 0, &k, 0x240, 0, 0 }, lo = { sizeof(lo), 0, &ln, 0x240, 0, 0 }; IOS io; KVP v; ULONG i, n = 0; Cb = *cb; if (ZwOpenKey(&K, 0x20006 | 0x20019, &o) < 0) { K = 0; return 0; }
    Verbose = ZwQueryValueKey(K, &vb, 2, &v, sizeof(v), &n) >= 0 && v.Type == 4 && *(ULONG *)v.Data;
    for (i = 0; i < sizeof(Maps) / sizeof(Maps[0]); i++) if (!(*Maps[i].p = MmMapIoSpaceEx(Maps[i].at, Maps[i].n, Maps[i].how))) { HwClose(); return 0; }
    if (!srvopen(ROOT, ROOT L"\\drdi.bin")) { HwClose(); return 0; } if (ZwCreateFile(&LogF, 0x100002, &lo, &io, 0, 0x80, 7, 5, 0x60, 0, 0) < 0) LogF = 0; return 1;
}
