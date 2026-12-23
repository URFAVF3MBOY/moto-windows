#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <timeapi.h>
#include <setupapi.h>
#include <newdev.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "newdev.lib")

static FILE *g_log;
static void lg(const char *fmt, ...)
{
    va_list ap; char buf[1024];
    SYSTEMTIME t; GetLocalTime(&t);
    va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    if (g_log) { fprintf(g_log, "%02d:%02d:%02d.%03d %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, buf); fflush(g_log); }
    printf("%s\n", buf);
}

enum { POWER = 0x01, INTRTX = 0x02, INTRRX = 0x04, INTRTXE = 0x06, INTRRXE = 0x08, INTRUSB = 0x0A, INTRUSBE = 0x0B, INDEX = 0x0E,
       CSR0 = 0x12, COUNT0 = 0x18, TYPE0 = 0x1A, NAKLIMIT0 = 0x1B, RXMAXP = 0x14, RXCSR = 0x16, RXCOUNT = 0x18, RXTYPE = 0x1C, RXINTERVAL = 0x1D,
       RXFIFOSZ = 0x63, RXFIFOADD = 0x66,
       DEVCTL = 0x60, SWRST = 0x74, L1INTM = 0xA4, TARGET = 0x480 };
#define POWER_HSENAB 0x20
#define POWER_HSMODE 0x10
#define POWER_RESET  0x08
#define DEVCTL_LSDEV 0x20
#define DEVCTL_HM    0x04
#define DEVCTL_SESSION 0x01
#define INTR_CONNECT 0x10
#define INTR_DISCONNECT 0x20
#define INTR_VBUSERR 0x80
#define CSR0_RXPKTRDY 0x0001
#define CSR0_TXPKTRDY 0x0002
#define CSR0_RXSTALL 0x0004
#define CSR0_SETUPPKT 0x0008
#define CSR0_ERROR 0x0010
#define CSR0_REQPKT 0x0020
#define CSR0_STATUSPKT 0x0040
#define CSR0_NAKTIMEOUT 0x0080
#define CSR0_FLUSHFIFO 0x0100
#define CSR0_DIS_PING 0x0800
#define RXCSR_RXPKTRDY 0x0001
#define RXCSR_ERROR 0x0004
#define RXCSR_FLUSHFIFO 0x0010
#define RXCSR_REQPKT 0x0020
#define RXCSR_RXSTALL 0x0040
#define RXCSR_CLRDATATOG 0x0080

#ifndef MWHOST_SIM
#define IOCTL_MWUSBIO_MAP CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
static volatile uint8_t *U, *PHY, *PERI;
#define PH(o)   (*(volatile uint32_t *)(PHY + 0x300 + (o)))
#define PE(o)   (*(volatile uint32_t *)(PERI + (o)))
static uint8_t r8(int o) { return *(U + o); }
static uint16_t r16(int o) { return *(volatile uint16_t *)(U + o); }
static void w8(int o, uint8_t v) { *(U + o) = v; }
static void w16(int o, uint16_t v) { *(volatile uint16_t *)(U + o) = v; }
static void fifo_write(int ep, const uint8_t *p, int n)
{
    volatile uint8_t *f = U + 0x20 + 4 * ep;
    int i = 0;
    for (; i + 4 <= n; i += 4) { uint32_t v; memcpy(&v, p + i, 4); *(volatile uint32_t *)f = v; }
    for (; i < n; i++) *f = p[i];
}
static void fifo_read(int ep, uint8_t *p, int n)
{
    volatile uint8_t *f = U + 0x20 + 4 * ep;
    int i = 0;
    for (; i + 4 <= n; i += 4) { uint32_t v = *(volatile uint32_t *)f; memcpy(p + i, &v, 4); }
    for (; i < n; i++) p[i] = *f;
}
static void *map(HANDLE h, uint64_t phys, uint32_t size)
{
    struct { uint64_t phys; uint32_t size, pad; } in = { phys, size, 0 };
    uint64_t out = 0; DWORD n;
    if (!DeviceIoControl(h, IOCTL_MWUSBIO_MAP, &in, sizeof in, &out, sizeof out, &n, NULL)) { lg("map %llx failed: %lu", (unsigned long long)phys, GetLastError()); return NULL; }
    return (void *)(uintptr_t)out;
}
static HANDLE g_io = INVALID_HANDLE_VALUE;
static void hw_close(void)
{
    if (g_io != INVALID_HANDLE_VALUE) CloseHandle(g_io);
    g_io = INVALID_HANDLE_VALUE;
    U = PHY = PERI = NULL;
}
static int hw_open(void)
{
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 50 && h == INVALID_HANDLE_VALUE; i++) {
        h = CreateFileA("\\\\.\\MwUsbIo", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) Sleep(100);
    }
    if (h == INVALID_HANDLE_VALUE) { lg("open MwUsbIo failed: %lu", GetLastError()); return 0; }
    g_io = h;
    U = map(h, 0x11210000, 0x10000); PHY = map(h, 0x11e40000, 0x1000); PERI = map(h, 0x11036000, 0x1000);
    return U && PHY && PERI;
}
static void phy_host(int host)
{
    static const struct { uint16_t off; uint32_t val; } live[] = {
        { 0x00, 0x00460026 }, { 0x04, 0x00947300 }, { 0x08, 0x00180044 }, { 0x10, 0x00004434 }, { 0x14, 0x40804000 }, { 0x18, 0xd0100495 },
        { 0x1c, 0xc0040000 }, { 0x20, 0x0004001a }, { 0x60, 0x00000402 }, { 0x68, 0x02000000 } };
    PE(0x2c) = (1u << 30) | (1u << 31);
    PE(0x34) = 3;
    Sleep(10);
    for (int i = 0; i < (int)(sizeof live / sizeof live[0]); i++) PH(live[i].off) = live[i].val;
    PH(0x6c) = host ? 0x00003f2d : 0x00003f2f;
    Sleep(2);
}
static void session(void)
{
    w8(DEVCTL, (uint8_t)(r8(DEVCTL) & ~DEVCTL_SESSION));
    PH(0x6c) = 0x00003f11;
    Sleep(5);
    w8(DEVCTL, (uint8_t)(r8(DEVCTL) | DEVCTL_SESSION));
    Sleep(1);
    PH(0x6c) = 0x00003f2d;
}
#else
static void session(void) { }
#endif

static double now_ms(void)
{
    static LARGE_INTEGER f; LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return t.QuadPart * 1000.0 / f.QuadPart;
}

enum { SPD_HIGH = 1, SPD_FULL = 2, SPD_LOW = 3 };
static const char *const spd[] = { "?", "high", "full", "low" };
typedef struct {
    int used, addr, speed, max0;
    int parent, port;
    int tthub, ttport;
    int hubports;
    double nextport;
    struct { int ep, hw, proto, max; unsigned got; int num, bad; } pipe[4];
    int pipes, lights;
    int mx, my, mw, sent, now; double mnext;
} udev_t;
#define MAXDEV 16
static udev_t g_dev[MAXDEV];
static int g_hwused;
static volatile LONG g_gone;

static int target_regs(int hw) { return TARGET + 8 * hw; }
static void set_target(int hw, const udev_t *d)
{
    int t = target_regs(hw);
    w8(t + 0, (uint8_t)d->addr); w8(t + 2, (uint8_t)d->tthub); w8(t + 3, (uint8_t)d->ttport);
    w8(t + 4, (uint8_t)d->addr); w8(t + 6, (uint8_t)d->tthub); w8(t + 7, (uint8_t)d->ttport);
}

static int ep0_wait(uint16_t bits, int on, int ms)
{
    double end = now_ms() + ms;
    for (;;) {
        uint16_t c = r16(CSR0);
        int r = c & CSR0_RXSTALL ? -2 : c & CSR0_ERROR ? -3 : c & CSR0_NAKTIMEOUT ? -4 : 0;
        if (!r && !(c & bits) == !on) return 0;
        if (!r && (r8(INTRUSB) & INTR_DISCONNECT)) r = -5;
        if (!r && now_ms() > end) r = -1;
        if (r) {
            w16(CSR0, 0);
            if (r16(CSR0) & (CSR0_TXPKTRDY | CSR0_RXPKTRDY)) w16(CSR0, CSR0_FLUSHFIFO);
            w16(CSR0, 0);
            return r;
        }
    }
}

static int control(const udev_t *d, int type, int req, int value, int index, void *data, int len)
{
    uint8_t s[8] = { (uint8_t)type, (uint8_t)req, (uint8_t)value, (uint8_t)(value >> 8), (uint8_t)index, (uint8_t)(index >> 8), (uint8_t)len, (uint8_t)(len >> 8) };
    int n = 0, r;
    w8(INDEX, 0);
    set_target(0, d);
    w8(TYPE0, (uint8_t)(d->speed << 6));
    w8(NAKLIMIT0, 0);
    if (r16(CSR0) & (CSR0_TXPKTRDY | CSR0_RXPKTRDY)) w16(CSR0, CSR0_FLUSHFIFO);
    fifo_write(0, s, 8);
    w16(CSR0, CSR0_SETUPPKT | CSR0_TXPKTRDY);
    if ((r = ep0_wait(CSR0_TXPKTRDY, 0, 500)) < 0) return r;
    if (len && (type & 0x80)) {
        for (;;) {
            uint8_t pkt[64];
            w16(CSR0, CSR0_REQPKT);
            if ((r = ep0_wait(CSR0_RXPKTRDY, 1, 1000)) < 0) return r;
            int c = r8(COUNT0);
            if (c > 64) c = 64;
            fifo_read(0, pkt, c);
            w16(CSR0, 0);
            memcpy((uint8_t *)data + n, pkt, c < len - n ? c : len - n);
            n += c < len - n ? c : len - n;
            if (c < d->max0 || n >= len) break;
        }
        w16(CSR0, CSR0_DIS_PING | CSR0_STATUSPKT | CSR0_TXPKTRDY);
        if ((r = ep0_wait(CSR0_TXPKTRDY, 0, 1000)) < 0) return r;
        return n;
    }
    for (; n < len; ) {
        int c = len - n < d->max0 ? len - n : d->max0;
        fifo_write(0, (const uint8_t *)data + n, c);
        w16(CSR0, CSR0_TXPKTRDY);
        if ((r = ep0_wait(CSR0_TXPKTRDY, 0, 1000)) < 0) return r;
        n += c;
    }
    w16(CSR0, CSR0_STATUSPKT | CSR0_REQPKT);
    if ((r = ep0_wait(CSR0_RXPKTRDY, 1, 5000)) < 0) return r;
    w16(CSR0, 0);
    return n;
}

#ifndef MWHOST_SIM
#define IOCTL_MWHID_REPORT CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
static HANDLE g_hid = INVALID_HANDLE_VALUE;
static int hid_send(const uint8_t *r, int n)
{
    static double again; uint8_t l = 0; DWORD k;
    if (g_hid == INVALID_HANDLE_VALUE) {
        if (now_ms() < again) return -1;
        again = now_ms() + 3000;
        g_hid = CreateFileA("\\\\.\\MwHid", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (g_hid == INVALID_HANDLE_VALUE) return -1;
        lg("keys and mouse go to Windows");
    }
    if (DeviceIoControl(g_hid, IOCTL_MWHID_REPORT, (void *)r, n, &l, 1, &k, NULL)) return l;
    lg("MwHid: %lu", GetLastError());
    CloseHandle(g_hid); g_hid = INVALID_HANDLE_VALUE;
    return -1;
}
#else
static int hid_send(const uint8_t *r, int n) { (void)r; (void)n; return -1; }
#endif
static void hid_report(int proto, const uint8_t *b, int n)
{
    if (proto == 1 && n >= 8) {
        uint8_t r[9] = { 1 };
        if (b[2] == 1) return;
        memcpy(r + 1, b, 8); r[2] = 0;
        hid_send(r, 9);
    }
}
static void mouse_flush(udev_t *d)
{
    int16_t x = (int16_t)d->mx, y = (int16_t)d->my;
    uint8_t r[7] = { 2, (uint8_t)d->now };
    if (!d->mx && !d->my && !d->mw && d->now == d->sent) return;
    memcpy(r + 2, &x, 2); memcpy(r + 4, &y, 2); r[6] = (uint8_t)d->mw;
    hid_send(r, 7);
    d->sent = d->now; d->mx = d->my = d->mw = 0; d->mnext = now_ms() + 8;
}
static void mouse_report(udev_t *d, const uint8_t *b, int n)
{
    int w = n >= 4 ? (int8_t)b[3] : 0;
    if (n < 3) return;
    if ((b[0] & 0x1f) != d->now) {
        static int said; if (said++ < 100) lg("  mouse buttons %02x -> %02x (%d bytes, %02x %02x %02x)", d->now, b[0], n, b[0], b[1], b[2]);
        mouse_flush(d); d->now = b[0] & 0x1f; d->mnext = 0;
    }
    d->mx += (int8_t)b[1]; d->my += (int8_t)b[2]; d->mw += w;
    if (d->mw > 127) d->mw = 127;
    if (d->mw < -127) d->mw = -127;
    if (now_ms() >= d->mnext || abs(d->mx) > 30000 || abs(d->my) > 30000) mouse_flush(d);
}
static void lights_poll(udev_t *d)
{
    static double next; static int want = -1;
    if (now_ms() >= next) { next = now_ms() + 100; want = hid_send(NULL, 0); }
    if (want < 0 || want == d->lights) return;
    for (int k = 0; k < d->pipes; k++) if (d->pipe[k].proto == 1) { uint8_t v = (uint8_t)want; control(d, 0x21, 9, 0x200, d->pipe[k].num, &v, 1); }
    d->lights = want;
}

static void pipe_open(udev_t *d, int ep, int max, int interval, int proto, int num)
{
    int hw = 1;
    while (hw < 8 && (g_hwused & 1 << hw)) hw++;
    if (hw == 8 || d->pipes == 4) { lg("  no endpoint left for %02x", ep); return; }
    g_hwused |= 1 << hw;
    int k = d->pipes++;
    d->pipe[k].ep = ep; d->pipe[k].hw = hw; d->pipe[k].proto = proto; d->pipe[k].max = max; d->pipe[k].got = 0; d->pipe[k].num = num;
    d->lights = 0;
    w8(INDEX, (uint8_t)hw);
    set_target(hw, d);
    int sz = 0;
    while (sz < 7 && 8 << sz < max) sz++;
    w8(RXFIFOSZ, (uint8_t)sz);
    w16(RXFIFOADD, (uint16_t)((64 + (hw - 1) * 1024) / 8));
    w16(RXMAXP, (uint16_t)max);
    w8(RXTYPE, (uint8_t)(d->speed << 6 | 3 << 4 | (ep & 15)));
    w8(RXINTERVAL, (uint8_t)(interval ? interval : 1));
    w16(RXCSR, RXCSR_FLUSHFIFO | RXCSR_CLRDATATOG);
    w16(RXCSR, RXCSR_CLRDATATOG);
    w16(RXCSR, RXCSR_REQPKT);
    w8(INDEX, 0);
}
static void pipes_poll(udev_t *d)
{
    for (int k = 0; k < d->pipes; k++) {
        w8(INDEX, (uint8_t)d->pipe[k].hw);
        uint16_t c = r16(RXCSR);
        if (c & (RXCSR_RXSTALL | RXCSR_ERROR)) {
            int hw = d->pipe[k].hw;
            if (++d->pipe[k].bad <= 20) {
                if (d->pipe[k].bad == 1) lg("device %d, pipe %02x: RXCSR %04x, again", d->addr, d->pipe[k].ep, c);
                w16(RXCSR, 0);
                if (c & RXCSR_RXSTALL) { control(d, 0x02, 1, 0, d->pipe[k].ep, NULL, 0); w8(INDEX, (uint8_t)hw); w16(RXCSR, RXCSR_CLRDATATOG); }
                w16(RXCSR, RXCSR_REQPKT);
                continue;
            }
            lg("device %d, pipe %02x: RXCSR %04x, closed", d->addr, d->pipe[k].ep, c);
            w16(RXCSR, 0);
            { static const uint8_t up[9] = { 1 }, off[7] = { 2 }; hid_send(up, 9); hid_send(off, 7); }
            g_hwused &= ~(1 << d->pipe[k].hw);
            d->pipe[k] = d->pipe[--d->pipes]; k--;
            continue;
        }
        if (!(c & RXCSR_RXPKTRDY)) continue;
        uint8_t b[1024] = { 0 };
        int n = r16(RXCOUNT);
        if (n > 1024) n = 1024;
        fifo_read(d->pipe[k].hw, b, n);
        w16(RXCSR, 0);
        w16(RXCSR, RXCSR_REQPKT);
        if (!d->pipe[k].got++) lg("device %d %s: the first report, %d bytes", d->addr, d->pipe[k].proto == 1 ? "keyboard" : d->pipe[k].proto == 2 ? "mouse" : "input", n);
        d->pipe[k].bad = 0;
        if (d->pipe[k].proto == 2 && (d->pipe[k].got <= 24 || !(d->pipe[k].got % 1000)))
            lg("  mouse %u: %d bytes, %02x %02x %02x %02x %02x %02x %02x %02x", d->pipe[k].got, n, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
        if (d->pipe[k].proto == 2) mouse_report(d, b, n); else hid_report(d->pipe[k].proto, b, n);
    }
    if (d->pipes && now_ms() >= d->mnext) mouse_flush(d);
    w8(INDEX, 0);
}

static void gone(int i)
{
    udev_t *d = &g_dev[i];
    if (!d->used) return;
    for (int k = 0; k < MAXDEV; k++) if (g_dev[k].used && g_dev[k].parent == i) gone(k);
    for (int k = 0; k < d->pipes; k++) { w8(INDEX, (uint8_t)d->pipe[k].hw); w16(RXCSR, RXCSR_FLUSHFIFO); w16(RXCSR, 0); g_hwused &= ~(1 << d->pipe[k].hw); }
    w8(INDEX, 0);
    if (d->pipes) { static const uint8_t up[9] = { 1 }, off[7] = { 2 }; hid_send(up, 9); hid_send(off, 7); }
    lg("device %d gone", d->addr);
    memset(d, 0, sizeof *d);
}

static void string_of(const udev_t *d, int idx, char *out, int max)
{
    uint8_t b[255]; int n, k = 0;
    out[0] = 0;
    if (!idx || (n = control(d, 0x80, 6, 0x300 | idx, 0x409, b, 255)) < 2) return;
    if (n > b[0]) n = b[0];
    for (int i = 2; i + 1 < n && k < max - 1; i += 2) out[k++] = b[i + 1] || b[i] < 32 || b[i] > 126 ? '?' : (char)b[i];
    out[k] = 0;
}

static int enumerate(int parent, int port, int speed)
{
    int i = 0;
    while (i < MAXDEV && g_dev[i].used) i++;
    if (i == MAXDEV) return -1;
    udev_t *d = &g_dev[i];
    memset(d, 0, sizeof *d);
    d->used = 1; d->parent = parent; d->port = port; d->speed = speed; d->max0 = speed == SPD_LOW ? 8 : 64;
    if (parent >= 0 && speed != SPD_HIGH) {
        const udev_t *p = &g_dev[parent];
        if (p->speed == SPD_HIGH) { d->tthub = p->addr; d->ttport = port; }
        else { d->tthub = p->tthub; d->ttport = p->ttport; }
    }
    uint8_t dd[18] = { 0 }; int r = 0;
    for (int t = 0; t < 3 && (r = control(d, 0x80, 6, 0x100, 0, dd, 8)) < 8; t++) Sleep(50);
    if (r < 8) { lg("no device descriptor (%d), %s speed, port %d", r, spd[speed], port); d->used = 0; return -1; }
    d->max0 = dd[7] ? dd[7] : 8;
    if (d->max0 > 64) d->max0 = 64;
    if ((r = control(d, 0x00, 5, i + 1, 0, NULL, 0)) < 0) { lg("set address: %d", r); d->used = 0; return -1; }
    Sleep(10);
    d->addr = i + 1;
    if ((r = control(d, 0x80, 6, 0x100, 0, dd, 18)) < 18) { lg("device descriptor at address %d: %d", d->addr, r); d->used = 0; return -1; }
    char mf[64], pr[64];
    string_of(d, dd[14], mf, 64); string_of(d, dd[15], pr, 64);
    lg("device %d: %04x:%04x class %02x, %s speed, on %s%d port %d: %s %s", d->addr, dd[8] | dd[9] << 8, dd[10] | dd[11] << 8, dd[4], spd[speed],
       parent < 0 ? "phone " : "hub ", parent < 0 ? 0 : g_dev[parent].addr, port, mf, pr);
    static uint8_t cd[4096];
    if ((r = control(d, 0x80, 6, 0x200, 0, cd, 9)) < 9) { lg("configuration: %d", r); return i; }
    int total = cd[2] | cd[3] << 8;
    if (total > (int)sizeof cd) total = sizeof cd;
    if ((r = control(d, 0x80, 6, 0x200, 0, cd, total)) < total) { lg("configuration: %d of %d", r, total); return i; }
    lg("  configuration %d: %d bytes, %d interfaces, up to %d mA", cd[5], total, cd[4], cd[8] * 2);
    if ((r = control(d, 0x00, 9, cd[5], 0, NULL, 0)) < 0) { lg("  set configuration: %d", r); return i; }
    int cls = 0, sub = 0, proto = 0, num = 0, alt = 0, max, hub = dd[4] == 9;
    for (int o = 0; o + 2 <= total && cd[o] >= 2 && o + cd[o] <= total; o += cd[o]) {
        if (cd[o + 1] == 4 && cd[o] >= 9) {
            num = cd[o + 2]; alt = cd[o + 3]; cls = cd[o + 5]; sub = cd[o + 6]; proto = cd[o + 7];
            lg("  interface %d.%d: class %02x/%02x/%02x%s", num, alt, cls, sub, proto,
               cls == 3 ? proto == 1 ? " keyboard" : proto == 2 ? " mouse" : " input" : cls == 8 ? " storage" : cls == 9 ? " hub" : cls == 1 ? " audio" : cls == 0xff ? " its own" : "");
            if (cls == 3 && !alt && sub == 1) control(d, 0x21, 0x0B, 0, num, NULL, 0);
            if (cls == 3 && !alt) control(d, 0x21, 0x0A, 0, num, NULL, 0);
        } else if (cd[o + 1] == 5 && cd[o] >= 7) {
            max = (cd[o + 4] | cd[o + 5] << 8) & 0x7ff;
            lg("    endpoint %02x type %d, %d bytes, interval %d", cd[o + 2], cd[o + 3] & 3, max, cd[o + 6]);
            if (!hub && !alt && cls == 3 && (cd[o + 3] & 3) == 3 && (cd[o + 2] & 0x80)) pipe_open(d, cd[o + 2], max, cd[o + 6], sub == 1 ? proto : 0, num);
        }
    }
    if (hub) {
        uint8_t hd[16] = { 0 };
        if ((r = control(d, 0xA0, 6, 0x2900, 0, hd, sizeof hd)) < 7) { lg("  hub descriptor: %d", r); return i; }
        d->hubports = hd[2] < 15 ? hd[2] : 15;
        lg("  hub with %d ports", d->hubports);
        for (int p = 1; p <= d->hubports; p++) control(d, 0x23, 3, 8, p, NULL, 0);
        Sleep(hd[5] * 2 + 100);
    }
    return i;
}

static void hub_poll(int i)
{
    udev_t *d = &g_dev[i];
    if (!d->used || !d->hubports || now_ms() < d->nextport) return;
    for (int p = 1; p <= d->hubports; p++) {
        uint8_t s[4]; int r = control(d, 0xA3, 0, 0, p, s, 4);
        if (r < 4) { lg("hub %d port %d: status %d", d->addr, p, r); if (r == -5) return; continue; }
        int st = s[0] | s[1] << 8, ch = s[2] | s[3] << 8, child = -1;
        if (!(ch & 1)) continue;
        control(d, 0x23, 1, 16, p, NULL, 0);
        for (int k = 0; k < MAXDEV; k++) if (g_dev[k].used && g_dev[k].parent == i && g_dev[k].port == p) child = k;
        if (child >= 0) gone(child);
        if (!(st & 1)) continue;
        Sleep(100);
        control(d, 0x23, 3, 4, p, NULL, 0);
        for (int t = 0; t < 50; t++) {
            Sleep(10);
            if (control(d, 0xA3, 0, 0, p, s, 4) == 4 && (s[2] & 0x10)) break;
        }
        control(d, 0x23, 1, 20, p, NULL, 0);
        st = s[0] | s[1] << 8;
        if (!(st & 2)) { lg("hub %d port %d: not on after its reset (%04x)", d->addr, p, st); continue; }
        Sleep(20);
        enumerate(i, p, st & 0x400 ? SPD_HIGH : st & 0x200 ? SPD_LOW : SPD_FULL);
    }
    d->nextport = now_ms() + 250;
}

static void host_loop(double ms)
{
    double end = now_ms() + ms, said = 0, again = now_ms() + 1000;
    int on = 0;
    while (now_ms() < end && !g_gone) {
        uint8_t iu = r8(INTRUSB);
        if (iu) w8(INTRUSB, iu);
        if (iu & INTR_VBUSERR) lg("VBUS error, DEVCTL %02x", r8(DEVCTL));
        if (on && (iu & INTR_DISCONNECT)) { lg("unplugged"); on = 0; again = now_ms() + 1000; gone(0); for (int i = 0; i < MAXDEV; i++) gone(i); }
        if (!on && (iu & INTR_CONNECT)) {
            lg("something is plugged in, DEVCTL %02x", r8(DEVCTL));
            Sleep(150);
            w8(POWER, POWER_HSENAB | POWER_RESET);
            Sleep(60);
            w8(POWER, (uint8_t)(r8(POWER) & ~POWER_RESET));
            Sleep(20);
            int s = r8(POWER) & POWER_HSMODE ? SPD_HIGH : r8(DEVCTL) & DEVCTL_LSDEV ? SPD_LOW : SPD_FULL;
            lg("after the reset: POWER %02x DEVCTL %02x, %s speed", r8(POWER), r8(DEVCTL), spd[s]);
            on = 1; again = 0;
            enumerate(-1, 1, s);
        }
        if (!on && now_ms() > again) { session(); again = now_ms() + 2000; }
        if (!on && now_ms() > said) { said = now_ms() + 10000; lg("waiting: POWER %02x DEVCTL %02x", r8(POWER), r8(DEVCTL)); }
        for (int i = 0; i < MAXDEV; i++) if (g_dev[i].used) { hub_poll(i); pipes_poll(&g_dev[i]); if (g_dev[i].pipes) lights_poll(&g_dev[i]); }
        Sleep(1);
    }
}

#ifndef MWHOST_SIM
#define CHARGE "SYSTEM\\CurrentControlSet\\Services\\MwBattery\\Charge"
static volatile LONG g_stop, g_shutdown;
static void power(DWORD on)
{
    LSTATUS e = RegSetKeyValueA(HKEY_LOCAL_MACHINE, CHARGE, "Host", REG_DWORD, &on, sizeof on);
    if (e) lg("can't set Host: %ld", e);
}
static DWORD WINAPI port_thread(LPVOID p)
{
    char last[300] = "", b[300]; DWORD n, on;
    (void)p;
    while (!g_stop) {
        on = 0; n = sizeof on;
        if (RegGetValueA(HKEY_LOCAL_MACHINE, CHARGE, "Host", RRF_RT_REG_DWORD, NULL, &on, &n) || on != 1) {
            static const char off[] = "0.000 off: waiting";
            InterlockedExchange(&g_gone, 1);
            if (RegSetKeyValueA(HKEY_LOCAL_MACHINE, CHARGE, "Port", REG_SZ, off, sizeof off)) { Sleep(5000); continue; }
            power(1);
        }
        n = sizeof b;
        if (!RegGetValueA(HKEY_LOCAL_MACHINE, CHARGE, "Port", RRF_RT_REG_SZ, NULL, b, &n) && strcmp(b, last)) {
            if (!strstr(b, "running")) lg("port: %.200s", b);
            strcpy(last, b);
            InterlockedExchange(&g_gone, !strstr(b, " 5V on: "));
        }
        Sleep(100);
    }
    InterlockedExchange(&g_gone, 1);
    return 0;
}

static void service(int start)
{
    SC_HANDLE m = OpenSCManagerA(NULL, NULL, SC_MANAGER_CONNECT), s = m ? OpenServiceA(m, "mwusbd", SERVICE_START | SERVICE_STOP | SERVICE_QUERY_STATUS) : NULL;
    SERVICE_STATUS st;
    if (!s) { lg("no mwusbd service (%lu)", GetLastError()); if (m) CloseServiceHandle(m); return; }
    if (start) { if (!StartServiceA(s, 0, NULL)) lg("mwusbd start: %lu", GetLastError()); }
    else {
        ControlService(s, SERVICE_CONTROL_STOP, &st);
        for (int i = 0; i < 50 && QueryServiceStatus(s, &st) && st.dwCurrentState != SERVICE_STOPPED; i++) Sleep(100);
    }
    CloseServiceHandle(s); CloseServiceHandle(m);
}

static int add_hid(const char *inf)
{
    static const GUID hid = { 0x745a17a0, 0x74d3, 0x11d0, { 0xb6, 0xfe, 0x00, 0xa0, 0xc9, 0x0f, 0x57, 0xda } };
    static const char id[] = "ROOT\\MWHD0001\0";
    SP_DEVINFO_DATA d = { sizeof d }; BOOL reboot = FALSE; int have = 0;
    HDEVINFO l = SetupDiGetClassDevsA(NULL, "ROOT", NULL, DIGCF_ALLCLASSES);
    for (DWORD i = 0; l != INVALID_HANDLE_VALUE && !have && SetupDiEnumDeviceInfo(l, i, &d); i++) {
        char b[256] = "";
        if (SetupDiGetDeviceRegistryPropertyA(l, &d, SPDRP_HARDWAREID, NULL, (BYTE *)b, sizeof b - 1, NULL) && !_stricmp(b, id)) have = 1;
    }
    if (l != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(l);
    if (have && !inf) return 0;
    if (!have) {
        d.cbSize = sizeof d;
        l = SetupDiCreateDeviceInfoList(&hid, NULL);
        if (l == INVALID_HANDLE_VALUE || !SetupDiCreateDeviceInfoA(l, "HIDClass", &hid, NULL, NULL, DICD_GENERATE_ID, &d) ||
            !SetupDiSetDeviceRegistryPropertyA(l, &d, SPDRP_HARDWAREID, (const BYTE *)id, sizeof id) ||
            !SetupDiCallClassInstaller(DIF_REGISTERDEVICE, l, &d)) { lg("keyboard device: %08lx", GetLastError()); return 1; }
        if (!inf) {
            BOOL ok = DiInstallDevice(NULL, l, &d, NULL, DIIDFLAG_NOFINISHINSTALLUI, &reboot);
            lg("keyboard device: %s (%08lx)", ok ? "installed" : "no driver", ok ? 0 : GetLastError());
            if (!ok) SetupDiCallClassInstaller(DIF_REMOVE, l, &d);
            SetupDiDestroyDeviceInfoList(l);
            return !ok;
        }
        SetupDiDestroyDeviceInfoList(l);
    }
    if (!UpdateDriverForPlugAndPlayDevicesA(NULL, id, inf, INSTALLFLAG_FORCE | INSTALLFLAG_NONINTERACTIVE, &reboot)) { printf("driver: %08lx\n", GetLastError()); return 1; }
    printf("installed%s\n", reboot ? ", after a restart" : "");
    return 0;
}

static void host_session(void)
{
    service(0);
    if (hw_open()) {
        w8(POWER, 0);
        Sleep(20);
        phy_host(1);
        w16(SWRST, (uint16_t)(r16(SWRST) | 3));
        Sleep(5);
        w16(INTRTXE, 0); w16(INTRRXE, 0); w8(INTRUSBE, 0xf7);
        w16(INTRTX, 0xffff); w16(INTRRX, 0xffff); w8(INTRUSB, 0xff);
        w8(POWER, POWER_HSENAB | 1);
        session();
        Sleep(100);
        lg("host: POWER %02x DEVCTL %02x (%s)", r8(POWER), r8(DEVCTL), r8(DEVCTL) & DEVCTL_HM ? "host" : "not host yet");
        host_loop(1e15);
        for (int i = 0; i < MAXDEV; i++) gone(i);
        w8(DEVCTL, (uint8_t)(r8(DEVCTL) & ~DEVCTL_SESSION));
        w8(INTRUSBE, 0);
        w8(POWER, 0);
        phy_host(0);
        lg("host: done");
    }
    hw_close();
    if (!g_shutdown) service(1);
}

static void work(void)
{
    HANDLE t;
    add_hid(NULL);
    g_gone = 1;
    t = CreateThread(NULL, 0, port_thread, NULL, 0, NULL);
    while (!g_stop) {
        if (g_gone) { Sleep(50); continue; }
        timeBeginPeriod(1);
        host_session();
        timeEndPeriod(1);
        for (int i = 0; i < 10 && !g_stop; i++) Sleep(100);
    }
    if (t) WaitForSingleObject(t, 6000);
    power(0);
}

static SERVICE_STATUS_HANDLE g_ss;
static SERVICE_STATUS g_st = { SERVICE_WIN32_OWN_PROCESS, SERVICE_START_PENDING, 0, 0, 0, 0, 0 };
static DWORD WINAPI ctl(DWORD c, DWORD t, LPVOID d, LPVOID x)
{
    (void)t; (void)d; (void)x;
    if (c == SERVICE_CONTROL_STOP || c == SERVICE_CONTROL_SHUTDOWN) {
        if (c == SERVICE_CONTROL_SHUTDOWN) g_shutdown = 1;
        g_st.dwCurrentState = SERVICE_STOP_PENDING; g_st.dwWaitHint = 15000;
        SetServiceStatus(g_ss, &g_st);
        g_stop = 1; g_gone = 1;
    }
    return NO_ERROR;
}
static void WINAPI svc_main(DWORD argc, LPSTR *argv)
{
    (void)argc; (void)argv;
    g_ss = RegisterServiceCtrlHandlerExA("mwhost", ctl, NULL);
    g_st.dwCurrentState = SERVICE_RUNNING;
    g_st.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    SetServiceStatus(g_ss, &g_st);
    work();
    g_st.dwCurrentState = SERVICE_STOPPED;
    SetServiceStatus(g_ss, &g_st);
}
static int install(void)
{
    char exe[MAX_PATH];
    SC_HANDLE m = OpenSCManagerA(NULL, NULL, SC_MANAGER_CREATE_SERVICE), s;
    GetModuleFileNameA(NULL, exe, MAX_PATH);
    s = m ? CreateServiceA(m, "mwhost", "MediaTek USB Host Service", SERVICE_START, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                           exe, NULL, NULL, "MwUsbIo\0", NULL, NULL) : NULL;
    if (!s && GetLastError() == ERROR_SERVICE_EXISTS) s = OpenServiceA(m, "mwhost", SERVICE_START);
    if (!s || (!StartServiceA(s, 0, NULL) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING)) { printf("service: %lu\n", GetLastError()); return 1; }
    puts("installed and started");
    return 0;
}

int main(int argc, char **argv)
{
    static const char path[] = "C:\\mwgpu\\logs\\mwhost.log";
    WIN32_FILE_ATTRIBUTE_DATA a;
    SERVICE_TABLE_ENTRYA t[] = { { "mwhost", svc_main }, { NULL, NULL } };
    g_log = fopen(path, GetFileAttributesExA(path, GetFileExInfoStandard, &a) && a.nFileSizeLow > 1000000 ? "w" : "a");
    if (argc > 1 && !strcmp(argv[1], "addhid")) return add_hid(argc > 2 ? argv[2] : NULL);
    if (argc > 1 && !strcmp(argv[1], "install")) return install();
    if (argc > 1 && !strcmp(argv[1], "run")) { work(); return 0; }
    lg("mwhost start");
    if (!StartServiceCtrlDispatcherA(t)) puts("mwhost install|run, mwhost addhid [INF]");
    return 0;
}
#endif
