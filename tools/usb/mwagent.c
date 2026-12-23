#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <wtsapi32.h>
#include <userenv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "wtsapi32.lib")
#pragma comment(lib, "userenv.lib")

#define PORT 5555

static int send_all(SOCKET s, const void *p, int n)
{
    const char *c = p;
    while (n > 0) { int w = send(s, c, n, 0); if (w <= 0) return -1; c += w; n -= w; }
    return 0;
}

static int read_line(SOCKET s, char *buf, int max)
{
    int n = 0;
    while (n < max - 1) {
        char c;
        if (recv(s, &c, 1, 0) != 1) return -1;
        if (c == '\n') break;
        if (c != '\r') buf[n++] = c;
    }
    buf[n] = 0;
    return n;
}

static void do_exec(SOCKET s, const char *cmd)
{
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE rd, wr;
    CreatePipe(&rd, &wr, &sa, 0);
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOA si = { sizeof si };
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi;
    size_t len = strlen(cmd) + 16;
    char *line = malloc(len);
    snprintf(line, len, "cmd /c %s", cmd);
    BOOL ok = CreateProcessA(NULL, line, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, "C:\\", &si, &pi);
    free(line);
    CloseHandle(wr);
    if (!ok) {
        char m[64]; snprintf(m, sizeof m, "\n[start failed %lu]\n", GetLastError());
        send_all(s, m, (int)strlen(m)); CloseHandle(rd); return;
    }
    char buf[8192]; DWORD n;
    while (ReadFile(rd, buf, sizeof buf, &n, NULL) && n) if (send_all(s, buf, n)) break;
    WaitForSingleObject(pi.hProcess, 5000);
    DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code);
    char m[64]; snprintf(m, sizeof m, "\n[exit %ld]\n", (long)code);
    send_all(s, m, (int)strlen(m));
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread); CloseHandle(rd);
}

static void do_uexec(SOCKET s, const char *cmd)
{
    char m[128];
    HANDLE tok = NULL, dup = NULL;
    DWORD sess = WTSGetActiveConsoleSessionId();
    if (!WTSQueryUserToken(sess, &tok)) {
        snprintf(m, sizeof m, "ERR no user token for session %lu (%lu): nobody logged on?\n", sess, GetLastError());
        send_all(s, m, (int)strlen(m)); return;
    }
    DuplicateTokenEx(tok, MAXIMUM_ALLOWED, NULL, SecurityIdentification, TokenPrimary, &dup);
    void *env = NULL;
    CreateEnvironmentBlock(&env, dup, FALSE);
    STARTUPINFOA si = { sizeof si };
    si.lpDesktop = "winsta0\\default";
    PROCESS_INFORMATION pi;
    char *line = _strdup(cmd);
    BOOL ok = CreateProcessAsUserA(dup, NULL, line, NULL, NULL, FALSE, CREATE_UNICODE_ENVIRONMENT | CREATE_NEW_CONSOLE,
                                   env, NULL, &si, &pi);
    free(line);
    if (ok) { snprintf(m, sizeof m, "pid %lu\n", pi.dwProcessId); CloseHandle(pi.hProcess); CloseHandle(pi.hThread); }
    else snprintf(m, sizeof m, "ERR start %lu\n", GetLastError());
    send_all(s, m, (int)strlen(m));
    if (env) DestroyEnvironmentBlock(env);
    CloseHandle(dup); CloseHandle(tok);
}

static void do_get(SOCKET s, const char *path)
{
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    LARGE_INTEGER sz;
    if (f == INVALID_HANDLE_VALUE || !GetFileSizeEx(f, &sz)) {
        unsigned long long bad = ~0ull; send_all(s, &bad, 8);
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
        return;
    }
    send_all(s, &sz.QuadPart, 8);
    char buf[65536]; DWORD n;
    while (ReadFile(f, buf, sizeof buf, &n, NULL) && n) if (send_all(s, buf, n)) break;
    CloseHandle(f);
}

static void do_put(SOCKET s, char *args)
{
    char *sp = strrchr(args, ' ');
    char m[64];
    if (!sp) { send_all(s, "ERR args\n", 9); return; }
    *sp = 0;
    long long size = _atoi64(sp + 1);
    char old[MAX_PATH + 16];
    snprintf(old, sizeof old, "%s.old%lu", args, GetTickCount());
    if (GetFileAttributesA(args) != INVALID_FILE_ATTRIBUTES && !DeleteFileA(args)) MoveFileExA(args, old, MOVEFILE_REPLACE_EXISTING);
    HANDLE f = CreateFileA(args, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) { snprintf(m, sizeof m, "ERR %lu\n", GetLastError()); send_all(s, m, (int)strlen(m)); return; }
    char buf[65536];
    long long left = size;
    while (left > 0) {
        int r = recv(s, buf, (int)(left < (long long)sizeof buf ? left : sizeof buf), 0);
        if (r <= 0) break;
        DWORD w; WriteFile(f, buf, r, &w, NULL);
        left -= r;
    }
    CloseHandle(f);
    if (left) snprintf(m, sizeof m, "ERR short %lld\n", left); else snprintf(m, sizeof m, "OK\n");
    send_all(s, m, (int)strlen(m));
}

static DWORD WINAPI client(LPVOID arg)
{
    SOCKET s = (SOCKET)arg;
    char line[4096];
    if (read_line(s, line, sizeof line) > 0) {
        if (!strncmp(line, "EXEC ", 5)) do_exec(s, line + 5);
        else if (!strncmp(line, "UEXEC ", 6)) do_uexec(s, line + 6);
        else if (!strncmp(line, "GET ", 4)) do_get(s, line + 4);
        else if (!strncmp(line, "PUT ", 4)) do_put(s, line + 4);
        else send_all(s, "ERR unknown\n", 12);
    }
    shutdown(s, SD_SEND);
    closesocket(s);
    return 0;
}

static volatile LONG g_stop;
static SOCKET g_listen = INVALID_SOCKET;

static void run(void)
{
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
    g_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET; a.sin_port = htons(PORT); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(g_listen, (struct sockaddr *)&a, sizeof a) || listen(g_listen, 8)) return;
    while (!g_stop) {
        SOCKET c = accept(g_listen, NULL, NULL);
        if (c == INVALID_SOCKET) continue;
        CloseHandle(CreateThread(NULL, 0, client, (LPVOID)c, 0, NULL));
    }
}

static SERVICE_STATUS_HANDLE g_ss;
static SERVICE_STATUS g_st = { SERVICE_WIN32_OWN_PROCESS, SERVICE_START_PENDING, 0, 0, 0, 0, 0 };

static DWORD WINAPI ctl(DWORD c, DWORD t, LPVOID d, LPVOID x)
{
    (void)t; (void)d; (void)x;
    if (c == SERVICE_CONTROL_STOP || c == SERVICE_CONTROL_SHUTDOWN) {
        InterlockedExchange(&g_stop, 1);
        closesocket(g_listen);
        g_st.dwCurrentState = SERVICE_STOPPED;
        SetServiceStatus(g_ss, &g_st);
    }
    return NO_ERROR;
}

static void WINAPI svc_main(DWORD argc, LPSTR *argv)
{
    (void)argc; (void)argv;
    g_ss = RegisterServiceCtrlHandlerExA("mwagent", ctl, NULL);
    g_st.dwCurrentState = SERVICE_RUNNING;
    g_st.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    SetServiceStatus(g_ss, &g_st);
    run();
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "-c")) { run(); return 0; }
    SERVICE_TABLE_ENTRYA t[] = { { "mwagent", svc_main }, { NULL, NULL } };
    if (!StartServiceCtrlDispatcherA(t)) run();
    return 0;
}
