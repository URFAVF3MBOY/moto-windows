#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "advapi32.lib")

#define MAXFRAME 16384
#define MAXCONN 32
static const int g_ports[] = { 5910, 5555, 5900, 9222 };
static uint8_t g_key[32];
static volatile LONG g_conns;

typedef struct { BCRYPT_ALG_HANDLE a; BCRYPT_KEY_HANDLE k; uint64_t n; } dir_t;
typedef struct { SOCKET net, loc; dir_t tx, rx; } link_t;

static int recvn(SOCKET s, void *p, int n)
{
    for (int got = 0; got < n; ) { int r = recv(s, (char *)p + got, n - got, 0); if (r <= 0) return 0; got += r; }
    return 1;
}
static int sendn(SOCKET s, const void *p, int n)
{
    for (int off = 0; off < n; ) { int r = send(s, (const char *)p + off, n - off, 0); if (r <= 0) return 0; off += r; }
    return 1;
}
static void timeouts(SOCKET s, DWORD ms) { setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char *)&ms, sizeof ms); }

static int dir_init(dir_t *d, char who, const uint8_t rnd[64])
{
    BCRYPT_ALG_HANDLE h = NULL; uint8_t in[65], key[32];
    in[0] = (uint8_t)who; memcpy(in + 1, rnd, 64);
    memset(d, 0, sizeof *d);
    int ok = !BCryptOpenAlgorithmProvider(&h, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG) &&
             !BCryptHash(h, g_key, 32, in, sizeof in, key, 32) &&
             !BCryptOpenAlgorithmProvider(&d->a, BCRYPT_AES_ALGORITHM, NULL, 0) &&
             !BCryptSetProperty(d->a, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_GCM, sizeof(BCRYPT_CHAIN_MODE_GCM), 0) &&
             !BCryptGenerateSymmetricKey(d->a, &d->k, NULL, 0, key, 32, 0);
    if (h) BCryptCloseAlgorithmProvider(h, 0);
    SecureZeroMemory(key, sizeof key);
    return ok;
}
static void dir_free(dir_t *d) { if (d->k) BCryptDestroyKey(d->k); if (d->a) BCryptCloseAlgorithmProvider(d->a, 0); }

static int crypt(dir_t *d, int enc, uint32_t len, uint8_t *data, uint8_t tag[16])
{
    uint8_t nonce[12] = { 0 }; ULONG got = 0;
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO ai;
    memcpy(nonce, &d->n, 8); d->n++;
    BCRYPT_INIT_AUTH_MODE_INFO(ai);
    ai.pbNonce = nonce; ai.cbNonce = 12; ai.pbAuthData = (PUCHAR)&len; ai.cbAuthData = 4; ai.pbTag = tag; ai.cbTag = 16;
    return !(enc ? BCryptEncrypt(d->k, data, len, &ai, NULL, 0, data, len, &got, 0) : BCryptDecrypt(d->k, data, len, &ai, NULL, 0, data, len, &got, 0)) && got == len;
}
static int put_frame(link_t *l, uint8_t *buf, uint32_t len)
{
    memcpy(buf, &len, 4);
    return crypt(&l->tx, 1, len, buf + 4, buf + 4 + len) && sendn(l->net, buf, (int)len + 20);
}
static int get_frame(link_t *l, uint8_t *buf)
{
    uint32_t len;
    if (!recvn(l->net, &len, 4) || !len || len > MAXFRAME || !recvn(l->net, buf, (int)len + 16)) return 0;
    return crypt(&l->rx, 0, len, buf, buf + len) ? (int)len : 0;
}

static int shake(link_t *l, int phone)
{
    uint8_t rnd[64];
    if (BCryptGenRandom(NULL, rnd + (phone ? 32 : 0), 32, BCRYPT_USE_SYSTEM_PREFERRED_RNG)) return 0;
    if (!phone && !sendn(l->net, rnd, 32)) return 0;
    if (!recvn(l->net, rnd + (phone ? 0 : 32), 32)) return 0;
    if (phone && !sendn(l->net, rnd + 32, 32)) return 0;
    return dir_init(&l->tx, phone ? 'P' : 'C', rnd) && dir_init(&l->rx, phone ? 'C' : 'P', rnd);
}

static DWORD WINAPI to_net(LPVOID p)
{
    link_t *l = (link_t *)p; uint8_t *b = (uint8_t *)malloc(MAXFRAME + 20); int r;
    while (b && (r = recv(l->loc, (char *)b + 4, MAXFRAME, 0)) > 0 && put_frame(l, b, (uint32_t)r)) {}
    free(b);
    shutdown(l->net, SD_BOTH); shutdown(l->loc, SD_BOTH);
    return 0;
}
static void relay(link_t *l)
{
    uint8_t *b = (uint8_t *)malloc(MAXFRAME + 16); int n, one = 1;
    timeouts(l->net, 0);
    setsockopt(l->loc, IPPROTO_TCP, TCP_NODELAY, (char *)&one, sizeof one);
    HANDLE t = CreateThread(NULL, 0, to_net, l, 0, NULL);
    while (b && (n = get_frame(l, b)) > 0 && sendn(l->loc, b, n)) {}
    shutdown(l->net, SD_BOTH); shutdown(l->loc, SD_BOTH);
    if (t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
    free(b);
}
static SOCKET dial(struct sockaddr_in *a)
{
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); int one = 1;
    if (connect(s, (struct sockaddr *)a, sizeof *a)) { closesocket(s); return INVALID_SOCKET; }
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char *)&one, sizeof one);
    setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, (char *)&one, sizeof one);
    return s;
}
static void end(link_t *l)
{
    if (l->net != INVALID_SOCKET) closesocket(l->net);
    if (l->loc != INVALID_SOCKET) closesocket(l->loc);
    dir_free(&l->tx); dir_free(&l->rx); free(l);
}

static DWORD WINAPI phone_conn(LPVOID p)
{
    link_t *l = (link_t *)p; uint8_t b[MAXFRAME + 20]; int port = 0;
    timeouts(l->net, 5000);
    if (shake(l, 1) && get_frame(l, b) == 2) {
        port = b[0] | b[1] << 8;
        int ok = 0;
        for (int i = 0; i < (int)(sizeof g_ports / sizeof g_ports[0]); i++) ok |= g_ports[i] == port;
        struct sockaddr_in a = { 0 };
        a.sin_family = AF_INET; a.sin_port = htons((u_short)port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (ok && (l->loc = dial(&a)) != INVALID_SOCKET) { b[4] = 1; if (put_frame(l, b, 1)) relay(l); }
    }
    end(l);
    InterlockedDecrement(&g_conns);
    return 0;
}
static void phone_side(int port)
{
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); int one = 1;
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET; a.sin_port = htons((u_short)port);
    setsockopt(ls, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (char *)&one, sizeof one);
    if (bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 8)) { printf("port %d: %d\n", port, WSAGetLastError()); return; }
    for (;;) {
        SOCKET s = accept(ls, NULL, NULL);
        if (s == INVALID_SOCKET) { Sleep(100); continue; }
        link_t *l = InterlockedIncrement(&g_conns) <= MAXCONN ? (link_t *)calloc(1, sizeof *l) : NULL;
        if (!l) { closesocket(s); InterlockedDecrement(&g_conns); continue; }
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char *)&one, sizeof one);
        setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, (char *)&one, sizeof one);
        l->net = s; l->loc = INVALID_SOCKET;
        HANDLE t = CreateThread(NULL, 0, phone_conn, l, 0, NULL);
        if (t) CloseHandle(t); else { end(l); InterlockedDecrement(&g_conns); }
    }
}

static struct sockaddr_in g_phone;
typedef struct { int local, remote; } map_t;
typedef struct { SOCKET s; int remote; } job_t;
static DWORD WINAPI pc_conn(LPVOID p)
{
    job_t j = *(job_t *)p; free(p);
    link_t *l = (link_t *)calloc(1, sizeof *l); uint8_t b[MAXFRAME + 20];
    l->loc = j.s; l->net = dial(&g_phone);
    if (l->net == INVALID_SOCKET) printf("the phone doesn't answer (%d)\n", WSAGetLastError());
    else {
        timeouts(l->net, 8000);
        b[4] = (uint8_t)j.remote; b[5] = (uint8_t)(j.remote >> 8);
        if (shake(l, 0) && put_frame(l, b, 2) && get_frame(l, b) == 1) relay(l);
        else printf("port %d: refused (other key, or nothing there)\n", j.remote);
    }
    end(l);
    return 0;
}
static DWORD WINAPI pc_listen(LPVOID p)
{
    map_t m = *(map_t *)p;
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET; a.sin_port = htons((u_short)m.local); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 8)) { printf("127.0.0.1:%d is taken (%d)\n", m.local, WSAGetLastError()); return 1; }
    printf("127.0.0.1:%d -> the phone's %d\n", m.local, m.remote);
    for (;;) {
        SOCKET s = accept(ls, NULL, NULL);
        if (s == INVALID_SOCKET) { Sleep(100); continue; }
        job_t *j = (job_t *)malloc(sizeof *j); j->s = s; j->remote = m.remote;
        HANDLE t = CreateThread(NULL, 0, pc_conn, j, 0, NULL);
        if (t) CloseHandle(t); else { closesocket(s); free(j); }
    }
}

static int load_key(const char *f)
{
    FILE *h = fopen(f, "rb"); uint8_t x[33];
    int ok = h && fread(x, 1, 33, h) == 32;
    if (h) fclose(h);
    if (ok) memcpy(g_key, x, 32); else printf("%s isn't a key\n", f);
    return ok;
}

static SERVICE_STATUS_HANDLE g_ss;
static SERVICE_STATUS g_st = { SERVICE_WIN32_OWN_PROCESS, SERVICE_RUNNING, SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN, 0, 0, 0, 0 };
static int g_port = 5920;
static DWORD WINAPI ctl(DWORD c, DWORD t, LPVOID d, LPVOID x)
{
    (void)t; (void)d; (void)x;
    if (c == SERVICE_CONTROL_STOP || c == SERVICE_CONTROL_SHUTDOWN) { g_st.dwCurrentState = SERVICE_STOPPED; SetServiceStatus(g_ss, &g_st); }
    return NO_ERROR;
}
static void WINAPI svc_main(DWORD argc, LPSTR *argv)
{
    (void)argc; (void)argv;
    g_ss = RegisterServiceCtrlHandlerExA("mwnet", ctl, NULL);
    SetServiceStatus(g_ss, &g_st);
    phone_side(g_port);
    g_st.dwCurrentState = SERVICE_STOPPED;
    SetServiceStatus(g_ss, &g_st);
}

int main(int argc, char **argv)
{
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc == 3 && !strcmp(argv[1], "-key")) {
        FILE *h = fopen(argv[2], "rb");
        if (h) { fclose(h); printf("%s is there already\n", argv[2]); return 1; }
        if (BCryptGenRandom(NULL, g_key, 32, BCRYPT_USE_SYSTEM_PREFERRED_RNG) || !(h = fopen(argv[2], "wb"))) return 1;
        fwrite(g_key, 1, 32, h); fclose(h);
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "-phone")) {
        if (!load_key(argv[2])) return 1;
        if (argc > 3) g_port = atoi(argv[3]);
        SERVICE_TABLE_ENTRYA t[] = { { "mwnet", svc_main }, { NULL, NULL } };
        if (!StartServiceCtrlDispatcherA(t)) phone_side(g_port);
        return 0;
    }
    if (argc >= 5 && !strcmp(argv[1], "-pc")) {
        char ip[64]; int port = 5920; static map_t m[16]; int n = 0;
        if (!load_key(argv[2])) return 1;
        snprintf(ip, sizeof ip, "%s", argv[3]);
        char *c = strchr(ip, ':'); if (c) { *c = 0; port = atoi(c + 1); }
        g_phone.sin_family = AF_INET; g_phone.sin_port = htons((u_short)port);
        if (inet_pton(AF_INET, ip, &g_phone.sin_addr) != 1) { printf("%s isn't an address\n", ip); return 1; }
        for (int i = 4; i < argc && n < 16; i++) if (sscanf(argv[i], "%d:%d", &m[n].local, &m[n].remote) == 2) n++;
        for (int i = 0; i < n; i++) CloseHandle(CreateThread(NULL, 0, pc_listen, &m[i], 0, NULL));
        Sleep(INFINITE);
    }
    puts("mwnet -key FILE | -phone FILE [port] | -pc FILE IP[:port] local:remote ...");
    return 1;
}
