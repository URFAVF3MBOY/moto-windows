#include "srv.h"
#define MOST 0x40C8
#define PIECE 3456
#define HANDLES 128
enum { E_ANY = -1, E_ARG = -2, E_CLUSTER = -4, E_FULL = -5, E_END = -6, E_NONE = -9, E_HANDLE = -10, E_NOT = -12, E_DENIED = -16, E_DEV = -18, E_DRIVE = -19, E_LONG = -49 };
enum { RDONLY = 0x100, CREATE = 0x10000, FRESH = 0x20000, SYNCS = 0x01030000 };
typedef struct { HANDLE h; ULONG flags; U8 find, need, avoid; USHORT like[256]; } OPENED;
static OPENED Tab[HANDLES + 1];
static struct { ULONG op, have; U8 in[MOST + PIECE]; } Slot[5];
static HANDLE Root; static DATA A[6]; static ULONG An, Good, Bad, LastBad; static long LastWhy; static OUT O; static U8 Obuf[MOST + 16], Pkt[PIECE + 20]; static USHORT P1[300], P2[300];

static long why(NTSTATUS s)
{
    static const struct { ULONG s; long e; } m[] = { { 0xC0000034, E_NONE }, { 0xC000003A, E_NONE }, { 0xC0000022, E_DENIED }, { 0xC000000F, E_END }, { 0x80000006, E_END }, { 0xC0000011, 0 } }; int i;
    if (s >= 0) return 0; for (i = 0; i < 6; i++) if (m[i].s == (ULONG)s) return m[i].e; return E_DEV;
}
static long open(const USHORT *p, ULONG access, ULONG how, ULONG opt, HANDLE *h)
{
    US n = { 0, 0, p }; OA o = { sizeof(o), 0, &n, 0x240, 0, 0 }; IOS io; NTSTATUS s; o.Root = Root; while (p[n.Length / 2]) n.Length += 2; n.MaximumLength = n.Length + 2;
    *h = 0; s = ZwCreateFile(h, access | 0x100080, &o, &io, 0, 0x80, 7, how, opt | 0x20, 0, 0); if (s < 0) *h = 0; return why(s);
}
static ULONG num(ULONG i) { ULONG v = 0; if (i < An) memcpy(&v, A[i].p, A[i].n < 4 ? A[i].n : 4); return v; }
static OPENED *opened(ULONG i, int find) { ULONG v = num(i); return v && v <= HANDLES && Tab[v].h && Tab[v].find == find ? &Tab[v] : 0; }
static OPENED *empty(void) { ULONG i; for (i = 1; i <= HANDLES; i++) if (!Tab[i].h) { memset(&Tab[i], 0, sizeof(Tab[i])); return &Tab[i]; } return 0; }
static long path(ULONG i, USHORT *to)
{
    static const char have[] = "OQSUVXYZ", none[] = "RTW"; const U8 *s = A[i].p; ULONG n = i < An ? A[i].n / 2 : 0, k, o = 4; const char *d;
    if (n < 2 || s[2] != ':') return E_DRIVE; for (d = none; *d; d++) if (*d == (char)s[0]) return E_NONE; for (d = have; *d && *d != (char)s[0]; d++); if (!*d) return E_DRIVE;
    to[0] = 'M'; to[1] = 'D'; to[2] = '-'; to[3] = s[0];
    for (k = 2; k < n && s[2 * k]; k++) {
        USHORT c = s[2 * k]; if (c == '/') c = '\\'; if (c < 32 || c == ':' || c == '<' || c == '>' || c == '|' || c == '"') return E_DEV; if (k == 2 && c != '\\') return E_NONE;
        if (c == '.' && to[o - 1] == '.') return E_DENIED; if (c == '\\' && to[o - 1] == c) continue; if (o > 258) return E_LONG; to[o++] = c;
    }
    while (o > 4 && to[o - 1] == '\\') o--; to[o] = 0; return 0;
}
static long begin(ULONG i, ULONG f)
{
    long e = path(i, P1); OPENED *t = empty(); int make = (f & (CREATE | FRESH)) != 0, put = make || !(f & RDONLY); if (e) return e; if (!t) return E_FULL;
    e = open(P1, put ? 3 : 1, f & FRESH ? 5 : make ? 3 : 1, put ? 0x40 : 0, &t->h); t->flags = f; return e ? e : (long)(t - Tab);
}
static void end(OPENED *t) { IOS io; if (!t->find && t->flags & SYNCS) ZwFlushBuffersFile(t->h, &io); ZwClose(t->h); t->h = 0; }
static long info(HANDLE h, NOI *i) { IOS io; memset(i, 0, sizeof(*i)); return why(ZwQueryInformationFile(h, &io, i, sizeof(*i), 34)); }
static long look(const USHORT *p, NOI *i) { HANDLE h; long e = open(p, 0, 1, 0, &h); if (e) return e; e = info(h, i); ZwClose(h); return e; }
static long seek(OPENED *t, long by, ULONG from)
{
    long long at = 0; IOS io; NOI i; long e = 0; if (from > 2) return E_ARG; if (from == 1) e = why(ZwQueryInformationFile(t->h, &io, &at, 8, 14)); if (from == 2 && !(e = info(t->h, &i))) at = i.End;
    if (e) return e; at += by; if (at < 0) return E_DEV; e = why(ZwSetInformationFile(t->h, &io, &at, 8, 14)); return e ? e : (long)at;
}
static long load(OPENED *t, void *to, ULONG n, ULONG *got) { IOS io = { 0 }; long e = n ? why(ZwReadFile(t->h, 0, 0, 0, &io, to, n, 0, 0)) : 0; *got = e ? 0 : (ULONG)io.Info; return e; }
static long store(OPENED *t, const DATA *d, ULONG n, ULONG *put) { IOS io = { 0 }; long e; *put = 0; if (n > d->n) return E_ARG; if (!n) return E_DEV; e = why(ZwWriteFile(t->h, 0, 0, 0, &io, (PVOID)d->p, n, 0, 0)); if (!e) *put = (ULONG)io.Info; return e ? e : *put == n ? 0 : E_DEV; }
static ULONG room(ULONG want, ULONG after) { ULONG left = (MOST - O.n - 4 - after) & ~3u; return want < left ? want : left; }
static int like(const USHORT *p, const USHORT *s)
{
    for (; *p; p++, s++) { if (*p == '*') { do if (like(p + 1, s)) return 1; while (*s++); return 0; } if (!*s || (*p != '?' && *p != *s)) return 0; } return !*s;
}
typedef struct { ULONG Next, Index; long long Created, Accessed, Written, Changed, End, Alloc; ULONG Attr, NameBytes; USHORT Name[256]; } ENTRY;
static long step(HANDLE h, ENTRY *e) { IOS io; long r = why(ZwQueryDirectoryFile(h, 0, 0, 0, &io, e, sizeof(*e) - 2, 1, 1, 0, 0)); if (!r) e->Name[e->NameBytes / 2] = 0; return r; }
static int dots(const ENTRY *e) { return e->Name[0] == '.' && (e->NameBytes == 2 || (e->NameBytes == 4 && e->Name[1] == '.')); }
static ULONG kind(ULONG a) { return (a & 0x10) | (a & 1); }
static ULONG when(long long t)
{
    short f[8]; RtlTimeToTimeFields(&t, f); if (f[0] < 1980) return 0; return (ULONG)(f[5] >> 1 | f[4] << 5 | f[3] << 11) | (ULONG)(f[2] | f[1] << 5 | (f[0] - 1980) << 9) << 16;
}
static long find(int first)
{
    static ENTRY e; U8 about[52] = { 0 }; OPENED *t = 0; long r; ULONG max, n = 0;
    if (first) {
        r = path(0, P1); if (!r && !(t = empty())) r = E_FULL; max = num(3);
        if (!r) { ULONG k = 0, cut; while (P1[k]) k++; while (k > 4 && P1[k - 1] != '\\') k--; cut = k; if (cut <= 4) r = E_NONE; else { memcpy(t->like, P1 + cut, sizeof(t->like)); t->like[255] = 0; P1[cut - 1] = 0; t->need = A[1].p[0]; t->avoid = A[2].p[0]; t->find = 1; r = open(P1, 1, 1, 1, &t->h); } }
    } else { t = opened(0, 1); max = num(1); r = t ? 0 : E_HANDLE; }
    while (!r && !(r = step(t->h, &e))) { ULONG a = kind(e.Attr); if ((a & t->need) == t->need && !(a & t->avoid) && !(first && dots(&e)) && like(t->like, e.Name)) break; }
    if (!r) { ULONG a = when(e.Accessed), w = when(e.Written); about[11] = (U8)kind(e.Attr); n = e.NameBytes / 2; about[12] = n < max; if (n >= max) n = max ? max - 1 : 0; e.Name[n] = 0; memcpy(about + 14, &a, 4); memcpy(about + 22, &w, 4); memcpy(about + 28, &e.End, 4); }
    else if (first && t && t->h) end(t);
    word(&O, r ? (ULONG)r : first ? (ULONG)(t - Tab) : 0); add(&O, about, 52); add(&O, e.Name, n ? 2 * n + 2 : 0); return r;
}
static long below(int what, ULONG which, int deep, ULONG *sum)
{
    HANDLE h; ENTRY e; ULONG n = 0; IOS io; long r = open(P1, 1, 1, 1, &h); if (r) return r; while (P1[n]) n++;
    while (!r && !(r = step(h, &e))) {
        int dir = (e.Attr & 0x10) != 0, take = which & (dir ? 8 : 4); if (dots(&e)) continue; if (n + e.NameBytes / 2 > 257) { r = E_LONG; break; }
        P1[n] = '\\'; memcpy(P1 + n + 1, e.Name, e.NameBytes + 2); if (dir && which & 16) r = deep ? below(what, which, deep - 1, sum) : E_DEV;
        if (!r && what == 2 && take) { HANDLE x; ULONG f = 0x13; r = open(P1, 0x10000, 1, dir ? 1 : 0x40, &x); if (!r) { r = why(ZwSetInformationFile(x, &io, &f, 4, 64)); ZwClose(x); } }
        if (!r && take) *sum += what == 1 ? (dir || !e.End ? 0 : (ULONG)(e.End / 4096) + 1) : 1; P1[n] = 0;
    }
    ZwClose(h); return r == E_END ? 0 : r;
}
static long gone(const USHORT *p, int dir) { HANDLE h; IOS io; ULONG f = 0x13; long r = open(p, 0x10000, 1, dir ? 1 : 0x40, &h); if (r) return r; r = why(ZwSetInformationFile(h, &io, &f, 4, 64)); ZwClose(h); return r; }
static long rename(void)
{
    static struct { ULONG f, pad; HANDLE root; ULONG n; USHORT name[300]; } q; HANDLE h, d; IOS io; ULONG n = 0, k; long r = path(0, P1); if (!r) r = path(1, P2); if (r) return r;
    while (P2[n]) n++; for (k = n; P2[k] != '\\' && k; k--); if (!k) return E_DEV; q.n = 2 * (n - k - 1); memcpy(q.name, P2 + k + 1, q.n); P2[k] = 0; q.f = 0x43;
    if ((r = open(P1, 0x10000, 1, 0, &h)) != 0) return r; r = open(P2, 0x20, 1, 1, &d); if (!r) { q.root = d; r = why(ZwSetInformationFile(h, &io, &q, 24 + q.n, 65)); ZwClose(d); } ZwClose(h); return r;
}
static long many(ULONG op)
{
    static U8 none[44]; static U8 tmp[MOST]; const U8 *q = A[1].p; ULONG w[11], did = 0, got = 0, size = 0; int put = op == 0x1024, ex = op == 0x1026; long r = 0, hn; OPENED *t = 0; NOI i; ULONG head[2];
    (void)none; memset(w, 0, sizeof(w)); memcpy(w, q, A[1].n < 44 ? A[1].n : 44); hn = put ? (long)w[8] : ex ? (long)w[10] : -1;
    if (w[0] & 1 && !(put && hn >= 0)) { hn = begin(0, w[3]); if (hn < 0) r = hn; else did = 1; } else if (hn < 0) r = put ? E_ARG : ex ? E_HANDLE : E_DEV;
    if (!r) { t = hn > 0 && hn <= HANDLES && Tab[hn].h && !Tab[hn].find ? &Tab[hn] : 0; if (!t) r = E_HANDLE; }
    if (!r && !put && w[0] & 2 && !(r = info(t->h, &i))) { size = (ULONG)i.End; did |= 2; }
    if (!r && w[0] & 4) { long at = put ? seek(t, (long)w[4], w[5]) : seek(t, (long)w[5], w[6]); if (at < 0) r = at; else did |= 4; }
    if (!r && !put && w[0] & 8 && !(r = load(t, tmp, room(w[8], 48), &got))) did |= 8;
    if (!r && put && w[0] & 32 && !(r = store(t, &A[2], w[7], &got))) did |= 32;
    if (t && (r || w[0] & 16 || (!put && !ex))) { end(t); if (!r && w[0] & 16) did |= 16; }
    head[0] = did; head[1] = (ULONG)r; add(&O, head, 8); if (put) { word(&O, (ULONG)hn); word(&O, got); } else { if (r) got = 0; word(&O, size); word(&O, got); add(&O, tmp, got); if (ex) word(&O, r ? ~0u : (ULONG)hn); } return r;
}
static long run(ULONG op)
{
    static const U8 least[38] = { 2, 3, 2, 3, 1, 0, 1, 1, 1, 2, 2, 3, 2, 0, 1, 1, 3, 4, 2, 1, 0, 0, 0, 2, 0, 3, 1, 0, 0, 3, 0, 0, 1, 2, 0, 3, 1, 2 }; long r = 0; OPENED *t; NOI i; ULONG n = 0; IOS io; static U8 tmp[MOST];
    if (op < 0x1001 || op > 0x1026 || An < least[op - 0x1001]) goto bad;
    switch (op) {
    case 0x1001: r = begin(0, num(1)); break;
    case 0x1011: r = begin(0, num(1)); word(&O, (ULONG)r); add(&O, A[2].p, A[2].n < 8 ? A[2].n : 8); return r;
    case 0x1002: t = opened(0, 0); r = t ? seek(t, (long)num(1), num(2)) : E_HANDLE; break;
    case 0x1003: t = opened(0, 0); r = t ? load(t, tmp, room(num(1), 24), &n) : E_HANDLE; word(&O, (ULONG)r); word(&O, n); add(&O, tmp, n); return r;
    case 0x1004: t = opened(0, 0); r = t ? store(t, &A[1], num(2), &n) : E_HANDLE; word(&O, (ULONG)r); word(&O, n); return r;
    case 0x1005: case 0x1014: t = opened(0, 0); if (!t) t = opened(0, 1); if (t) end(t); else r = E_HANDLE; break;
    case 0x1006: case 0x1017: for (n = 1; n <= HANDLES; n++) if (Tab[n].h) end(&Tab[n]); if (op == 0x1017) return 0; break;
    case 0x1007: if (!(r = path(0, P1))) { HANDLE h; r = open(P1, 1, 2, 1, &h); if (h) ZwClose(h); } break;
    case 0x1008: case 0x100F: if (!(r = path(0, P1))) r = gone(P1, op == 0x1008); break;
    case 0x1009: t = opened(0, 0); r = t ? info(t->h, &i) : E_HANDLE; word(&O, (ULONG)r); word(&O, r ? 0 : (ULONG)i.End); return r;
    case 0x100A: case 0x100D: case 0x1018: {
        ULONG f = num(1); int what = op == 0x100A ? 1 : op == 0x1018 ? 2 : 0; if ((r = path(0, P1)) != 0) break; if (what == 2 && (!(f & 0x1C) || f & ~0x1Cu)) goto bad; if (look(P1, &i) || !(i.Attr & 0x10)) goto bad;
        r = below(what, what == 1 ? 20 : f, 24, &n); if (!r && what == 2 && (f & 24) == 24 && !(r = gone(P1, 1))) n++; if (!r) r = (long)(what == 1 && f != 2 ? n * 4096 : n); break; }
    case 0x100B: r = rename(); break;
    case 0x100C: S("MOVE is not there "); r = E_DEV; break;
    case 0x100E: { ULONG d[21] = { 0 }; d[12] = 512; d[13] = 8; d[14] = 16384; d[16] = 512; word(&O, 0); add(&O, d, 84); return 0; }
    case 0x1010: r = path(0, P1); if (!r) r = look(P1, &i); if (!r) r = (long)kind(i.Attr); break;
    case 0x1012: return find(1);
    case 0x1013: return find(0);
    case 0x1015: case 0x1019: case 0x101C: break;
    case 0x1016: r = 1; break;
    case 0x101A: r = num(0) == 4 && num(1) >= 1 && num(1) <= 2 && (num(2) <= 2 || !(num(2) & 3)) ? 'Z' : E_ARG; break;
    case 0x101B: n = A[0].p[0]; r = n < 'O' || n > 'Z' || n == 'P' ? E_CLUSTER : n == 'R' || n == 'T' ? E_DEV : 4096; break;
    case 0x101D: case 0x1020: r = E_NOT; break;
    case 0x101E: n = room(num(2), 8); memset(tmp, 0, n); word(&O, (ULONG)E_NOT); add(&O, tmp, n); return E_NOT;
    case 0x101F: word(&O, (ULONG)E_NOT); word(&O, 0); return E_NOT;
    case 0x1021: r = path(0, P1); if (!r) r = E_DEV; break;
    case 0x1022: case 0x1024: case 0x1026: if (A[1].n < (op == 0x1022 ? 40u : op == 0x1024 ? 36u : 44u)) goto bad; return many(op);
    case 0x1025: { long long d[3] = { 0 }; r = path(0, P1); if (!r) r = look(P1, &i); if (!r) { d[0] = i.Written / 10000000 - 11644473600ll; d[1] = i.Accessed / 10000000 - 11644473600ll; d[2] = i.Changed / 10000000 - 11644473600ll; } word(&O, (ULONG)r); add(&O, d, 24); return r; }
    default: goto bad;
    }
    word(&O, (ULONG)r); (void)io; return r;
bad: word(&O, (ULONG)E_ARG); return E_ARG;
}
static void say(ULONG op, long r)
{
    ULONG i, k; S("file "); X(op); for (i = 0; i < An && i < 4; i++) { const U8 *p = A[i].p; if (A[i].n == 4) { S(" "); X(num(i)); } else if (A[i].n > 5 && !p[1] && p[2] == ':') { S(" "); for (k = 0; k < A[i].n / 2 && k < 70 && p[2 * k]; k++) { char c[2] = { p[2 * k] > 31 && p[2 * k] < 127 ? (char)p[2 * k] : '?', 0 }; S(c); } } } S(" = "); X((ULONG)r); S("\r\n");
}
void fspacket(const U8 *p, ULONG n)
{
    ULONG s, at, k; const U8 *b; long r; memcpy(&s, p + 12, 4); if (n < 20 || s > 4 || n - 20 > PIECE) { S("BAD FILE PACKET\r\n"); Bad++; return; }
    if (!Slot[s].have) memcpy(&Slot[s].op, p + 16, 4); if (Slot[s].have + n - 20 > MOST) { S("FILE REQUEST TOO LONG\r\n"); Slot[s].have = 0; Bad++; return; }
    memcpy(Slot[s].in + Slot[s].have, p + 20, n - 20); Slot[s].have += n - 20; if (p[3] & 0x80) return;
    b = Slot[s].in; k = Slot[s].have; Slot[s].have = 0; O.p = Obuf; O.n = 4; O.most = MOST; O.count = 0; An = 0; if (k >= 4) memcpy(&An, b, 4); r = k < 4 || An > 6 ? E_ARG : 0; if (r) An = 0;
    for (at = 4, s = 0; s < An; s++) { ULONG z = 0; if (at + 4 <= k) memcpy(&z, b + at, 4); if (!z || z > k - at - 4) { r = E_ARG; An = 0; break; } A[s].p = b + at + 4; A[s].n = z; at += 4 + ((z + 3) & ~3u); if (at > k) at = k; }
    memcpy(&s, p + 12, 4); if (r) word(&O, (ULONG)r); else r = run(Slot[s].op); memcpy(Obuf, &O.count, 4); Good++; say(Slot[s].op, r); if (r < 0 && r != E_NONE && r != E_END) { Bad++; LastBad = Slot[s].op; LastWhy = r; }
    for (at = 0; at < O.n; at += k) {
        ULONG h[5]; k = O.n - at > PIECE ? PIECE : O.n - at; memcpy(h, p, 4); h[0] &= 0x3FFFFFFF; if (at + k < O.n) h[0] |= 0x80000000; h[1] = k + 20; h[2] = 15; h[3] = s; h[4] = Slot[s].op | 0xFFFF0000; memcpy(Pkt, h, 20); memcpy(Pkt + 20, Obuf + at, k);
        if (!post(4, Pkt, k + 20)) { S("FILE REPLY DID NOT FIT\r\n"); Bad++; break; }
    }
}
int fsopen(const USHORT *root)
{
    USHORT d[5] = { 'M', 'D', '-', 0, 0 }; const char *l; HANDLE h; Root = 0; if (open(root, 1, 1, 1, &h)) { S("no folder with the modem's files\r\n"); return 0; } Root = h;
    for (l = "OQSUVXYZ"; *l; l++) { d[3] = *l; if (open(d, 1, 3, 1, &h)) { S("a drive folder is missing\r\n"); ZwClose(Root); Root = 0; return 0; } ZwClose(h); } return 1;
}
void fsclose(void) { ULONG i; for (i = 1; i <= HANDLES; i++) if (Tab[i].h) end(&Tab[i]); if (Root) ZwClose(Root); Root = 0; S("files: requests "); X(Good); S(" failed "); X(Bad); S(" last "); X(LastBad); S(" "); X((ULONG)LastWhy); S("\r\n"); }
