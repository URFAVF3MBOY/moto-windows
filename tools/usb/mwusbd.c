#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winioctl.h>
#include <timeapi.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include "mwusb_proto.h"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "winmm.lib")

#define IOCTL_MWUSBIO_MAP CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)

static FILE *g_log;
static void lg(const char *fmt, ...)
{
    va_list ap;
    SYSTEMTIME t; GetLocalTime(&t);
    char buf[1024];
    va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    if (g_log) { fprintf(g_log, "%02d:%02d:%02d.%03d %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, buf); fflush(g_log); }
    printf("%s\n", buf);
}

static volatile uint8_t *U, *PHY, *PERI, *TOP;
#define R8(o)   (*(volatile uint8_t  *)(U + (o)))
#define R16(o)  (*(volatile uint16_t *)(U + (o)))
#define R32(o)  (*(volatile uint32_t *)(U + (o)))
#define PH(o)   (*(volatile uint32_t *)(PHY + 0x300 + (o)))
#define PE(o)   (*(volatile uint32_t *)(PERI + (o)))

#define FADDR 0x00
#define POWER 0x01
#define INTRTX 0x02
#define INTRRX 0x04
#define INTRTXE 0x06
#define INTRRXE 0x08
#define INTRUSB 0x0A
#define INTRUSBE 0x0B
#define INDEX 0x0E
#define FIFO(ep) (0x20 + 4 * (ep))
#define DEVCTL 0x60
#define SWRST 0x74
#define L1INTS 0xA0
#define L1INTM 0xA4
#define TXMAXP 0x10
#define CSR0 0x12
#define TXCSR 0x12
#define RXMAXP 0x14
#define RXCSR 0x16
#define COUNT0 0x18
#define RXCOUNT 0x18

#define POWER_SOFTCONN 0x40
#define POWER_HSENAB 0x20
#define POWER_HSMODE 0x10
#define POWER_ENSUSPEND 0x01
#define INTR_SUSPEND 0x01
#define INTR_RESUME 0x02
#define INTR_RESET 0x04
#define INTR_DISCONNECT 0x20

#define CSR0_RXPKTRDY 0x0001
#define CSR0_TXPKTRDY 0x0002
#define CSR0_SENTSTALL 0x0004
#define CSR0_DATAEND 0x0008
#define CSR0_SETUPEND 0x0010
#define CSR0_SENDSTALL 0x0020
#define CSR0_SVDRXPKTRDY 0x0040
#define CSR0_SVDSETUPEND 0x0080
#define CSR0_FLUSHFIFO 0x0100

#define TXCSR_TXPKTRDY 0x0001
#define TXCSR_FIFONOTEMPTY 0x0002
#define TXCSR_UNDERRUN 0x0004
#define TXCSR_FLUSHFIFO 0x0008
#define TXCSR_SENTSTALL 0x0020
#define TXCSR_CLRDATATOG 0x0040
#define TXCSR_MODE 0x2000
#define RXCSR_RXPKTRDY 0x0001
#define RXCSR_OVERRUN 0x0004
#define RXCSR_FLUSHFIFO 0x0010
#define RXCSR_SENTSTALL 0x0040
#define RXCSR_CLRDATATOG 0x0080

static void *map(HANDLE h, uint64_t phys, uint32_t size)
{
    struct { uint64_t phys; uint32_t size, pad; } in = { phys, size, 0 };
    uint64_t out = 0;
    DWORD n;
    if (!DeviceIoControl(h, IOCTL_MWUSBIO_MAP, &in, sizeof in, &out, sizeof out, &n, NULL)) {
        lg("map %llx failed: %lu", (unsigned long long)phys, GetLastError());
        return NULL;
    }
    return (void *)(uintptr_t)out;
}

static void dump_state(const char *when)
{
    lg("[%s] PERAO0 sta %08x PERAO1 sta %08x CLK_CFG_6 %08x", when, PE(0x10), PE(0x14),
       *(volatile uint32_t *)(TOP + 0x70));
    lg("[%s] PHY ACR0 %08x ACR6 %08x ACR4 %08x DCR0 %08x DTM0 %08x DTM1 %08x", when, PH(0x00), PH(0x18), PH(0x20),
       PH(0x60), PH(0x68), PH(0x6c));
    lg("[%s] MUSB POWER %02x DEVCTL %02x FADDR %02x INTRUSBE %02x INTRTXE %04x INTRRXE %04x L1INTM %08x SWRST %04x HWVERS %04x",
       when, R8(POWER), R8(DEVCTL), R8(FADDR), R8(INTRUSBE), R16(INTRTXE), R16(INTRRXE), R32(L1INTM), R16(SWRST), R16(0x6c));
}

static void phy_device_mode(void)
{
    uint32_t t;
    t = PH(0x68); t &= ~((1u << 26) | (1u << 18)); t = (t & ~(3u << 4 | 0xfu << 10)) | (1u << 4); PH(0x68) = t;
    PH(0x6c) &= ~(1u << 16);
    PH(0x00) |= 1u << 5;
    PH(0x14) &= ~(1u << 11);
    PH(0x20) &= ~(3u << 8);
    t = PH(0x18); t &= ~(1u << 23); t = (t & ~0xfu) | 2; PH(0x18) = t;
    PH(0x68) |= 1u << 18; PH(0x68) &= ~(1u << 3); PH(0x68) |= 1u << 3;
    Sleep(1);
    PH(0x68) &= ~(1u << 18); PH(0x68) &= ~(1u << 3); PH(0x68) &= ~(1u << 26);
    PH(0x6c) &= ~(1u << 16);
    PH(0x20) &= ~(3u << 8);
    PH(0x68) &= ~((3u << 4) | (0xfu << 10) | (1u << 2) | (1u << 6) | (1u << 7));
    PH(0x18) &= ~(1u << 23);
    PH(0x18) |= 1u << 20;
    t = PH(0x6c); t |= (1u << 5) | (1u << 2); t &= ~(1u << 4); PH(0x6c) = t;
    t = PH(0x18); t = (t & ~(3u << 30)) | (1u << 30); PH(0x18) = t;
    Sleep(1);
    t = PH(0x6c);
    t |= (1u << 9) | (1u << 1);
    t |= (1u << 13) | (1u << 12) | (1u << 11) | (1u << 10) | (1u << 8);
    t |= (1u << 5) | (1u << 3) | (1u << 2);
    t &= ~(1u << 4);
    PH(0x6c) = t;
    static const struct { uint16_t off; uint32_t val; } live[] = {
        { 0x00, 0x00460026 }, { 0x04, 0x00947300 }, { 0x08, 0x00180044 }, { 0x10, 0x00004434 },
        { 0x14, 0x40804000 }, { 0x18, 0xd0100495 }, { 0x1c, 0xc0040000 }, { 0x20, 0x0004001a },
        { 0x60, 0x00000402 }, { 0x68, 0x02000000 }, { 0x6c, 0x00003f2f } };
    for (int i = 0; i < (int)(sizeof live / sizeof live[0]); i++) PH(live[i].off) = live[i].val;
    Sleep(1);
}

static const uint8_t dev_desc[18] = {
    18, 1, 0x10, 0x02, 0x00, 0x00, 0x00, 64,
    MWUSB_VID & 0xff, MWUSB_VID >> 8, MWUSB_PID & 0xff, MWUSB_PID >> 8,
    0x00, 0x01, 1, 2, 3, 1 };
static const uint8_t qual_desc[10] = { 10, 6, 0x00, 0x02, 0x00, 0x00, 0x00, 64, 1, 0 };
static uint8_t cfg_desc[32] = {
    9, 2, 32, 0, 1, 1, 0, 0x80, 250,
    9, 4, 0, 0, 2, 0xff, 0x00, 0x00, 0,
    7, 5, 0x81, 2, 0x00, 0x02, 0,
    7, 5, 0x01, 2, 0x00, 0x02, 0 };
#define MS_VENDOR 0x20
static uint8_t msos[10 + 20 + 132];
static uint8_t bos[5 + 28];
static int msos_len;

static void build_msos(void)
{
    const char *name = "DeviceInterfaceGUIDs";
    const char *guid = MWUSB_GUID_STR;
    int nl = (int)(strlen(name) + 1) * 2, dl = (int)(strlen(guid) + 2) * 2;
    uint8_t *p = msos;
    int prop = 10 + nl + dl;
    msos_len = 10 + 20 + prop;
    p[0] = 10; p[1] = 0; p[2] = 0; p[3] = 0; p[4] = 0x00; p[5] = 0x00; p[6] = 0x03; p[7] = 0x06;
    p[8] = msos_len & 0xff; p[9] = msos_len >> 8; p += 10;
    memset(p, 0, 20); p[0] = 20; p[2] = 3; memcpy(p + 4, "WINUSB", 6); p += 20;
    p[0] = prop & 0xff; p[1] = prop >> 8; p[2] = 4; p[3] = 0; p[4] = 7; p[5] = 0; p[6] = nl & 0xff; p[7] = nl >> 8; p += 8;
    for (const char *s = name; ; s++) { *p++ = *s; *p++ = 0; if (!*s) break; }
    p[0] = dl & 0xff; p[1] = dl >> 8; p += 2;
    for (const char *s = guid; ; s++) { *p++ = *s; *p++ = 0; if (!*s) break; }
    *p++ = 0; *p++ = 0;
    static const uint8_t uuid[16] = { 0xDF, 0x60, 0xDD, 0xD8, 0x89, 0x45, 0xC7, 0x4C, 0x9C, 0xD2, 0x65, 0x9D, 0x9E, 0x64, 0x8A, 0x9F };
    uint8_t *b = bos;
    b[0] = 5; b[1] = 0x0f; b[2] = sizeof bos; b[3] = 0; b[4] = 1; b += 5;
    b[0] = 28; b[1] = 0x10; b[2] = 5; b[3] = 0; memcpy(b + 4, uuid, 16);
    b[20] = 0x00; b[21] = 0x00; b[22] = 0x03; b[23] = 0x06;
    b[24] = msos_len & 0xff; b[25] = msos_len >> 8; b[26] = MS_VENDOR; b[27] = 0;
}

static int string_desc(int idx, uint8_t *out)
{
    static const char *s[] = { NULL, "moto-windows", "cancunn USB link", "MWUSB0001" };
    if (idx == 0) { out[0] = 4; out[1] = 3; out[2] = 0x09; out[3] = 0x04; return 4; }
    if (idx > 3) return -1;
    int n = 2;
    for (const char *c = s[idx]; *c; c++) { out[n++] = *c; out[n++] = 0; }
    out[0] = (uint8_t)n; out[1] = 3;
    return n;
}

static uint8_t ep0buf[512];
static int ep0len, ep0pos, ep0active, pending_addr = -1, configured, hs;
static uint16_t ep1max = 512;

static void fifo_write(int ep, const uint8_t *p, int n)
{
    volatile uint32_t *f32 = (volatile uint32_t *)(U + FIFO(ep));
    volatile uint8_t *f8 = (volatile uint8_t *)(U + FIFO(ep));
    int i = 0;
    for (; i + 4 <= n; i += 4) { uint32_t v; memcpy(&v, p + i, 4); *f32 = v; }
    for (; i < n; i++) *f8 = p[i];
}

static void fifo_read(int ep, uint8_t *p, int n)
{
    volatile uint32_t *f32 = (volatile uint32_t *)(U + FIFO(ep));
    volatile uint8_t *f8 = (volatile uint8_t *)(U + FIFO(ep));
    int i = 0;
    for (; i + 4 <= n; i += 4) { uint32_t v = *f32; memcpy(p + i, &v, 4); }
    for (; i < n; i++) p[i] = *f8;
}

static void ep0_send_next(void)
{
    int n = ep0len - ep0pos;
    if (n > 64) n = 64;
    fifo_write(0, ep0buf + ep0pos, n);
    ep0pos += n;
    uint16_t c = CSR0_TXPKTRDY;
    if (ep0pos >= ep0len) { c |= CSR0_DATAEND; ep0active = 0; }
    R16(CSR0) = c;
}

static void ep1_configure(void)
{
    R8(INDEX) = 1;
    R16(TXMAXP) = ep1max;
    R16(TXCSR) = TXCSR_MODE | TXCSR_CLRDATATOG | TXCSR_FLUSHFIFO;
    R16(TXCSR) = TXCSR_MODE | TXCSR_CLRDATATOG | TXCSR_FLUSHFIFO;
    R16(RXMAXP) = ep1max;
    R16(RXCSR) = RXCSR_CLRDATATOG | RXCSR_FLUSHFIFO;
    R16(RXCSR) = RXCSR_CLRDATATOG | RXCSR_FLUSHFIFO;
    R16(INTRTXE) = 0x3;
    R16(INTRRXE) = 0x2;
    R8(INDEX) = 0;
}

static void link_reset(void);

static void ep0_setup(const uint8_t *s)
{
    int type = s[0], req = s[1];
    int value = s[2] | s[3] << 8, index = s[4] | s[5] << 8, length = s[6] | s[7] << 8;
    int n = -1;
    lg("setup %02x %02x %04x %04x %04x", type, req, value, index, length);
    if ((type & 0x60) == 0) {
        switch (req) {
        case 6: {
            int dt = value >> 8, di = value & 0xff;
            if (dt == 1) { memcpy(ep0buf, dev_desc, 18); n = 18; }
            else if (dt == 2) {
                cfg_desc[22] = cfg_desc[29] = ep1max & 0xff; cfg_desc[23] = cfg_desc[30] = ep1max >> 8;
                memcpy(ep0buf, cfg_desc, 32); n = 32;
            }
            else if (dt == 3) n = string_desc(di, ep0buf);
            else if (dt == 6) { memcpy(ep0buf, qual_desc, 10); n = 10; }
            else if (dt == 15) { memcpy(ep0buf, bos, sizeof bos); n = sizeof bos; }
            break;
        }
        case 5: pending_addr = value & 0x7f; n = -2; break;
        case 9: configured = value; if (value) ep1_configure(); link_reset(); n = -2; break;
        case 8: ep0buf[0] = (uint8_t)configured; n = 1; break;
        case 0: ep0buf[0] = ep0buf[1] = 0; n = 2; break;
        case 1: case 3: case 11: n = -2; break;
        case 10: ep0buf[0] = 0; n = 1; break;
        }
    } else if ((type & 0x60) == 0x40 && req == MS_VENDOR && index == 7) {
        memcpy(ep0buf, msos, msos_len); n = msos_len;
    }
    if (n == -1) {
        lg("  stall");
        R16(CSR0) = CSR0_SVDRXPKTRDY | CSR0_SENDSTALL;
        return;
    }
    if (n == -2) {
        R16(CSR0) = CSR0_SVDRXPKTRDY | CSR0_DATAEND;
        return;
    }
    if (n > length) n = length;
    R16(CSR0) = CSR0_SVDRXPKTRDY;
    ep0len = n; ep0pos = 0; ep0active = 1;
    ep0_send_next();
}

static void ep0_irq(void)
{
    R8(INDEX) = 0;
    uint16_t c = R16(CSR0);
    if (pending_addr >= 0) { R8(FADDR) = (uint8_t)pending_addr; lg("address %d", pending_addr); pending_addr = -1; }
    if (c & CSR0_SENTSTALL) { R16(CSR0) = c & ~CSR0_SENTSTALL; c &= ~CSR0_SENTSTALL; }
    if (c & CSR0_SETUPEND) { R16(CSR0) = CSR0_SVDSETUPEND; ep0active = 0; }
    if (c & CSR0_RXPKTRDY) {
        uint8_t s[8];
        int cnt = R8(COUNT0);
        if (cnt == 8) { fifo_read(0, s, 8); ep0_setup(s); }
        else { lg("ep0 count %d", cnt); R16(CSR0) = CSR0_SVDRXPKTRDY | CSR0_SENDSTALL; }
        return;
    }
    if (ep0active && !(c & CSR0_TXPKTRDY)) ep0_send_next();
}

static SOCKET chs[MWUSB_CHANS];
static uint8_t outq[1 << 20];
static int outh, outt;
static uint8_t inb[MWUSB_MAXFRAME + 4];
static int inn;
static int zlp_due;

static int outq_room(void) { return (int)sizeof outq - outt; }
static void outq_frame(int type, int ch, const void *p, int n)
{
    if (outh == outt) outh = outt = 0;
    if (outq_room() < n + 4 && outh) { memmove(outq, outq + outh, outt - outh); outt -= outh; outh = 0; }
    if (outq_room() < n + 4) return;
    outq[outt++] = (uint8_t)type; outq[outt++] = (uint8_t)ch; outq[outt++] = n & 0xff; outq[outt++] = n >> 8;
    if (n) memcpy(outq + outt, p, n);
    outt += n;
}

static void ch_close(int ch, int tell)
{
    if (chs[ch] != INVALID_SOCKET) { closesocket(chs[ch]); chs[ch] = INVALID_SOCKET; lg("chan %d closed", ch); }
    if (tell) outq_frame(MWUSB_CLOSE, ch, NULL, 0);
}

static void link_reset(void)
{
    for (int i = 0; i < MWUSB_CHANS; i++) ch_close(i, 0);
    outh = outt = 0; inn = 0; zlp_due = 0;
}

static void frame_in(int type, int ch, const uint8_t *p, int n)
{
    if (ch >= MWUSB_CHANS) return;
    if (type == MWUSB_HELLO) {
        lg("hello from the PC");
        link_reset();
        R8(INDEX) = 1;
        R16(TXCSR) = TXCSR_MODE | TXCSR_FLUSHFIFO;
        R16(TXCSR) = TXCSR_MODE | TXCSR_FLUSHFIFO;
        outq_frame(MWUSB_HELLO, 0, NULL, 0);
        return;
    }
    if (type == MWUSB_OPEN && n >= 2) {
        int port = p[0] | p[1] << 8;
        ch_close(ch, 0);
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        struct sockaddr_in a = { 0 };
        a.sin_family = AF_INET; a.sin_port = htons((u_short)port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (s == INVALID_SOCKET || connect(s, (struct sockaddr *)&a, sizeof a)) {
            lg("chan %d: connect 127.0.0.1:%d failed (%d)", ch, port, WSAGetLastError());
            if (s != INVALID_SOCKET) closesocket(s);
            outq_frame(MWUSB_CLOSE, ch, NULL, 0);
            return;
        }
        u_long nb = 1; ioctlsocket(s, FIONBIO, &nb);
        int one = 1; setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char *)&one, sizeof one);
        chs[ch] = s;
        lg("chan %d -> 127.0.0.1:%d", ch, port);
    } else if (type == MWUSB_DATA && chs[ch] != INVALID_SOCKET) {
        int off = 0;
        while (off < n) {
            int w = send(chs[ch], (const char *)p + off, n - off, 0);
            if (w > 0) off += w;
            else if (WSAGetLastError() == WSAEWOULDBLOCK) Sleep(0);
            else { ch_close(ch, 1); break; }
        }
    } else if (type == MWUSB_CLOSE) ch_close(ch, 0);
}

static void ep1_rx(void)
{
    R8(INDEX) = 1;
    uint16_t c = R16(RXCSR);
    if (c & RXCSR_SENTSTALL) R16(RXCSR) = c & ~RXCSR_SENTSTALL;
    if (!(c & RXCSR_RXPKTRDY)) return;
    int cnt = R16(RXCOUNT);
    uint8_t pkt[512];
    if (cnt > 512) cnt = 512;
    fifo_read(1, pkt, cnt);
    R16(RXCSR) = (uint16_t)(R16(RXCSR) & ~RXCSR_RXPKTRDY);
    for (int i = 0; i < cnt; ) {
        int take = cnt - i;
        if (inn < 4) { if (take > 4 - inn) take = 4 - inn; }
        else {
            int need = 4 + (inb[2] | inb[3] << 8) - inn;
            if (take > need) take = need;
        }
        memcpy(inb + inn, pkt + i, take); inn += take; i += take;
        if (inn >= 4) {
            int len = inb[2] | inb[3] << 8;
            if (len > MWUSB_MAXFRAME) { lg("bad frame length %d, resync", len); inn = 0; continue; }
            if (inn == 4 + len) { frame_in(inb[0], inb[1], inb + 4, len); inn = 0; }
        }
    }
}

static void ep1_tx(void)
{
    R8(INDEX) = 1;
    uint16_t c = R16(TXCSR);
    if (c & (TXCSR_UNDERRUN | TXCSR_SENTSTALL)) R16(TXCSR) = c & ~(TXCSR_UNDERRUN | TXCSR_SENTSTALL);
    if (c & TXCSR_TXPKTRDY) return;
    int n = outt - outh;
    if (!n) {
        if (zlp_due) { R16(TXCSR) = (uint16_t)(c | TXCSR_TXPKTRDY); zlp_due = 0; }
        return;
    }
    if (n > ep1max) n = ep1max;
    fifo_write(1, outq + outh, n);
    outh += n;
    R16(TXCSR) = (uint16_t)((R16(TXCSR) & ~TXCSR_UNDERRUN) | TXCSR_TXPKTRDY);
    zlp_due = (n == ep1max);
}

static void poll_sockets(void)
{
    static uint8_t buf[MWUSB_MAXFRAME];
    for (int ch = 0; ch < MWUSB_CHANS; ch++) {
        if (chs[ch] == INVALID_SOCKET) continue;
        if (outq_room() + outh < MWUSB_MAXFRAME + 8) return;
        int r = recv(chs[ch], (char *)buf, sizeof buf, 0);
        if (r > 0) outq_frame(MWUSB_DATA, ch, buf, r);
        else if (r == 0 || WSAGetLastError() != WSAEWOULDBLOCK) ch_close(ch, 1);
    }
}

static volatile LONG g_stop;

static void usb_start(void)
{
    PE(0x2c) = (1u << 30) | (1u << 31);
    PE(0x34) = 3;
    Sleep(10);
    dump_state("before");
    phy_device_mode();
    R8(POWER) = 0;
    Sleep(20);
    R16(SWRST) = (uint16_t)(R16(SWRST) | 0x3);
    Sleep(5);
    R16(INTRTXE) = 0; R16(INTRRXE) = 0; R8(INTRUSBE) = 0;
    R8(0x0E) = 1;
    R8(0x62) = 0x16; R8(0x63) = 0x16; R16(0x64) = 0xc0; R16(0x66) = 0x40;
    R8(0x0E) = 0;
    R16(INTRRX) = 0xffff; R16(INTRTX) = 0xffff; R8(INTRUSB) = 0xef;
    R16(INTRTXE) = 1; R16(INTRRXE) = 0;
    R8(INTRUSBE) = INTR_RESET | INTR_SUSPEND | INTR_RESUME | INTR_DISCONNECT;
    R32(L1INTM) = R32(L1INTM) | 0x7;
    R8(POWER) = POWER_ENSUSPEND | POWER_HSENAB | POWER_SOFTCONN;
    Sleep(5);
    dump_state("after");
}

static void run(void)
{
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
    for (int i = 0; i < MWUSB_CHANS; i++) chs[i] = INVALID_SOCKET;
    build_msos();
    HANDLE h = CreateFileA("\\\\.\\MwUsbIo", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) { lg("open MwUsbIo failed: %lu", GetLastError()); return; }
    U = map(h, 0x11210000, 0x10000);
    PHY = map(h, 0x11e40000, 0x1000);
    PERI = map(h, 0x11036000, 0x1000);
    TOP = map(h, 0x10000000, 0x1000);
    if (!U || !PHY || !PERI || !TOP) return;
    usb_start();
    timeBeginPeriod(1);
    DWORD last_dump = GetTickCount(), idle = 0;
    while (!g_stop) {
        int busy = 0;
        uint8_t iu = R8(INTRUSB);
        uint16_t itx = R16(INTRTX), irx = R16(INTRRX);
        if (iu) R8(INTRUSB) = iu;
        if (itx) R16(INTRTX) = itx;
        if (irx) R16(INTRRX) = irx;
        if (iu & INTR_RESET) {
            hs = (R8(POWER) & POWER_HSMODE) != 0;
            ep1max = hs ? 512 : 64;
            R8(FADDR) = 0; pending_addr = -1; ep0active = 0; configured = 0;
            link_reset();
            lg("bus reset (%s speed), DEVCTL %02x", hs ? "high" : "full", R8(DEVCTL));
        }
        if (iu & INTR_SUSPEND) lg("suspend");
        if (iu & INTR_RESUME) lg("resume");
        if (iu & INTR_DISCONNECT) { lg("disconnect"); configured = 0; link_reset(); }
        if (itx & 1) { ep0_irq(); busy = 1; }
        if (configured) {
            ep1_rx();
            poll_sockets();
            int before = outt - outh;
            ep1_tx();
            if (irx || itx > 1 || before) busy = 1;
        }
        if (busy) idle = 0;
        else if (++idle > 200) Sleep(1);
        if (GetTickCount() - last_dump > 60000 && !configured) { dump_state("waiting"); last_dump = GetTickCount(); }
    }
    R8(POWER) = 0;
    lg("stopped");
}

static SERVICE_STATUS_HANDLE g_ss;
static SERVICE_STATUS g_st = { SERVICE_WIN32_OWN_PROCESS, SERVICE_START_PENDING, 0, 0, 0, 0, 0 };

static DWORD WINAPI ctl(DWORD c, DWORD t, LPVOID d, LPVOID x)
{
    (void)t; (void)d; (void)x;
    if (c == SERVICE_CONTROL_STOP || c == SERVICE_CONTROL_SHUTDOWN) {
        InterlockedExchange(&g_stop, 1);
        g_st.dwCurrentState = SERVICE_STOP_PENDING;
        SetServiceStatus(g_ss, &g_st);
    }
    return NO_ERROR;
}

static void WINAPI svc_main(DWORD argc, LPSTR *argv)
{
    (void)argc; (void)argv;
    g_ss = RegisterServiceCtrlHandlerExA("mwusbd", ctl, NULL);
    g_st.dwCurrentState = SERVICE_RUNNING;
    g_st.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    SetServiceStatus(g_ss, &g_st);
    run();
    g_st.dwCurrentState = SERVICE_STOPPED;
    SetServiceStatus(g_ss, &g_st);
}

int main(int argc, char **argv)
{
    CreateDirectoryA("C:\\mwgpu", NULL);
    CreateDirectoryA("C:\\mwgpu\\logs", NULL);
    g_log = fopen("C:\\mwgpu\\logs\\mwusbd.log", "a");
    lg("mwusbd start");
    if (argc > 1 && !strcmp(argv[1], "-c")) { run(); return 0; }
    SERVICE_TABLE_ENTRYA t[] = { { "mwusbd", svc_main }, { NULL, NULL } };
    if (!StartServiceCtrlDispatcherA(t)) { lg("not started as a service (%lu): running in the console", GetLastError()); run(); }
    return 0;
}
