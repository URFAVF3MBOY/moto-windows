#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <setupapi.h>
#include <winusb.h>
#include <initguid.h>
#include <stdio.h>
#include <stdlib.h>
#include "mwusb_proto.h"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "winusb.lib")

DEFINE_GUID(MWUSB_GUID, 0x8F3A6C21, 0x5B7E, 0x4D2A, 0x9C, 0x41, 0x7E, 0x2F, 0x1D, 0x0A, 0x68, 0x55);

static WINUSB_INTERFACE_HANDLE g_usb;
static HANDLE g_dev = INVALID_HANDLE_VALUE;
static CRITICAL_SECTION g_wlock, g_clock;
static SOCKET g_ch[MWUSB_CHANS];
static volatile LONG g_gen;

static int usb_frame(int type, int ch, const void *p, int n)
{
    uint8_t buf[4 + MWUSB_MAXFRAME];
    ULONG w = 0;
    buf[0] = (uint8_t)type; buf[1] = (uint8_t)ch; buf[2] = n & 0xff; buf[3] = (uint8_t)(n >> 8);
    if (n) memcpy(buf + 4, p, n);
    EnterCriticalSection(&g_wlock);
    BOOL ok = g_usb && WinUsb_WritePipe(g_usb, 0x01, buf, 4 + n, &w, NULL);
    LeaveCriticalSection(&g_wlock);
    return ok ? 0 : -1;
}

static void ch_close(int ch, int tell)
{
    EnterCriticalSection(&g_clock);
    SOCKET s = g_ch[ch];
    g_ch[ch] = INVALID_SOCKET;
    LeaveCriticalSection(&g_clock);
    if (s != INVALID_SOCKET) {
        shutdown(s, SD_BOTH);
        closesocket(s);
        if (tell) usb_frame(MWUSB_CLOSE, ch, NULL, 0);
        printf("chan %d closed\n", ch);
    }
}

typedef struct { int ch; SOCKET s; LONG gen; } SOCKJOB;

static DWORD WINAPI sock_reader(LPVOID arg)
{
    SOCKJOB j = *(SOCKJOB *)arg;
    free(arg);
    char buf[MWUSB_MAXFRAME];
    for (;;) {
        int r = recv(j.s, buf, sizeof buf, 0);
        if (r <= 0 || g_gen != j.gen) break;
        if (usb_frame(MWUSB_DATA, j.ch, buf, r)) break;
    }
    if (g_ch[j.ch] == j.s) ch_close(j.ch, 1);
    return 0;
}

typedef struct { int local, remote; } MAPPING;

static DWORD WINAPI listener(LPVOID arg)
{
    MAPPING m = *(MAPPING *)arg;
    SOCKET l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET; a.sin_port = htons((u_short)m.local); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(l, (struct sockaddr *)&a, sizeof a) || listen(l, 8)) {
        printf("cannot listen on 127.0.0.1:%d (%d)\n", m.local, WSAGetLastError());
        return 1;
    }
    printf("127.0.0.1:%d -> phone 127.0.0.1:%d\n", m.local, m.remote);
    for (;;) {
        SOCKET s = accept(l, NULL, NULL);
        if (s == INVALID_SOCKET) continue;
        if (!g_usb) { printf("phone not connected\n"); closesocket(s); continue; }
        int one = 1; setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char *)&one, sizeof one);
        int ch = -1;
        EnterCriticalSection(&g_clock);
        for (int i = 0; i < MWUSB_CHANS && ch < 0; i++) if (g_ch[i] == INVALID_SOCKET) { ch = i; g_ch[i] = s; }
        LeaveCriticalSection(&g_clock);
        if (ch < 0) { closesocket(s); continue; }
        uint8_t port[2] = { (uint8_t)(m.remote & 0xff), (uint8_t)(m.remote >> 8) };
        usb_frame(MWUSB_OPEN, ch, port, 2);
        printf("chan %d open (port %d)\n", ch, m.remote);
        SOCKJOB *j = malloc(sizeof *j);
        j->ch = ch; j->s = s; j->gen = g_gen;
        CloseHandle(CreateThread(NULL, 0, sock_reader, j, 0, NULL));
    }
}

static int usb_open(void)
{
    HDEVINFO di = SetupDiGetClassDevsA(&MWUSB_GUID, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (di == INVALID_HANDLE_VALUE) return -1;
    SP_DEVICE_INTERFACE_DATA id = { sizeof id };
    int ok = -1;
    if (SetupDiEnumDeviceInterfaces(di, NULL, &MWUSB_GUID, 0, &id)) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailA(di, &id, NULL, 0, &need, NULL);
        SP_DEVICE_INTERFACE_DETAIL_DATA_A *d = malloc(need);
        d->cbSize = sizeof *d;
        if (SetupDiGetDeviceInterfaceDetailA(di, &id, d, need, NULL, NULL)) {
            g_dev = CreateFileA(d->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
            if (g_dev != INVALID_HANDLE_VALUE && WinUsb_Initialize(g_dev, &g_usb)) ok = 0;
            else { if (g_dev != INVALID_HANDLE_VALUE) CloseHandle(g_dev); g_dev = INVALID_HANDLE_VALUE; g_usb = NULL; }
        }
        free(d);
    }
    SetupDiDestroyDeviceInfoList(di);
    return ok;
}

static void usb_close(void)
{
    EnterCriticalSection(&g_wlock);
    if (g_usb) WinUsb_Free(g_usb);
    g_usb = NULL;
    if (g_dev != INVALID_HANDLE_VALUE) CloseHandle(g_dev);
    g_dev = INVALID_HANDLE_VALUE;
    LeaveCriticalSection(&g_wlock);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
    InitializeCriticalSection(&g_wlock);
    InitializeCriticalSection(&g_clock);
    for (int i = 0; i < MWUSB_CHANS; i++) g_ch[i] = INVALID_SOCKET;
    static MAPPING maps[16];
    int nm = 0;
    for (int i = 1; i < argc && nm < 16; i++)
        if (sscanf(argv[i], "%d:%d", &maps[nm].local, &maps[nm].remote) == 2) nm++;
    if (!nm) {
        maps[0].local = 5901; maps[0].remote = 5910; maps[1].local = 5902; maps[1].remote = 5555;
        maps[2].local = 5904; maps[2].remote = 5900; nm = 3;
    }
    for (int i = 0; i < nm; i++) CloseHandle(CreateThread(NULL, 0, listener, &maps[i], 0, NULL));

    static uint8_t buf[1 << 16], fr[4 + MWUSB_MAXFRAME];
    int frn = 0;
    for (;;) {
        printf("waiting for the phone (USB %04x:%04x)...\n", MWUSB_VID, MWUSB_PID);
        while (usb_open()) Sleep(1000);
        InterlockedIncrement(&g_gen);
        UCHAR to = 0; ULONG tmo = 0;
        WinUsb_SetPipePolicy(g_usb, 0x81, PIPE_TRANSFER_TIMEOUT, sizeof tmo, &tmo);
        (void)to;
        printf("phone connected\n");
        usb_frame(MWUSB_HELLO, 0, NULL, 0);
        frn = 0;
        int synced = 0, seen = 0;
        for (;;) {
            ULONG got = 0;
            if (!WinUsb_ReadPipe(g_usb, 0x81, buf, sizeof buf, &got, NULL)) {
                printf("USB read failed (%lu): phone gone\n", GetLastError());
                break;
            }
            ULONG i = 0;
            while (!synced && i < got) {
                uint8_t want = seen ? 0 : MWUSB_HELLO;
                if (buf[i++] == want) { if (++seen == 4) { synced = 1; printf("link synced\n"); } }
                else seen = buf[i - 1] == MWUSB_HELLO;
            }
            for (; i < got; ) {
                ULONG take = got - i;
                if (frn < 4) { if (take > (ULONG)(4 - frn)) take = 4 - frn; }
                else { ULONG need = 4 + (fr[2] | fr[3] << 8) - frn; if (take > need) take = need; }
                memcpy(fr + frn, buf + i, take); frn += take; i += take;
                if (frn >= 4) {
                    int len = fr[2] | fr[3] << 8, ch = fr[1];
                    if (len > MWUSB_MAXFRAME || ch >= MWUSB_CHANS) { printf("bad frame, resync\n"); frn = 0; continue; }
                    if (frn == 4 + len) {
                        if (fr[0] == MWUSB_DATA) {
                            SOCKET s = g_ch[ch];
                            if (s != INVALID_SOCKET) {
                                int off = 0;
                                while (off < len) { int r = send(s, (char *)fr + 4 + off, len - off, 0); if (r <= 0) break; off += r; }
                                if (off < len) ch_close(ch, 1);
                            }
                        } else if (fr[0] == MWUSB_CLOSE) ch_close(ch, 0);
                        frn = 0;
                    }
                }
            }
        }
        for (int i = 0; i < MWUSB_CHANS; i++) ch_close(i, 0);
        usb_close();
    }
}
