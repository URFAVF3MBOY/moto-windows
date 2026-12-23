/*
 * dbgrun: runs a program under a minimal debugger and prints what it writes with OutputDebugString (Mesa's
 * messages go there on Windows) and every exception with the module and offset it happened in.
 *   dbgrun.exe program.exe [args...]
 * SPDX-License-Identifier: MIT
 */
#include <windows.h>
#include <psapi.h>
#include <stdio.h>

#pragma comment(lib, "psapi.lib")

static HANDLE g_proc;

static void where(ULONG_PTR addr)
{
    HMODULE mods[512]; DWORD need;
    if (!EnumProcessModules(g_proc, mods, sizeof(mods), &need)) { printf(" at %p\n", (void *)addr); return; }
    for (DWORD i = 0; i < need / sizeof(HMODULE); i++) {
        MODULEINFO mi; char name[MAX_PATH];
        if (!GetModuleInformation(g_proc, mods[i], &mi, sizeof(mi))) continue;
        if (addr >= (ULONG_PTR)mi.lpBaseOfDll && addr < (ULONG_PTR)mi.lpBaseOfDll + mi.SizeOfImage) {
            GetModuleBaseNameA(g_proc, mods[i], name, sizeof(name));
            printf(" at %s+0x%llx\n", name, (unsigned long long)(addr - (ULONG_PTR)mi.lpBaseOfDll));
            return;
        }
    }
    printf(" at %p\n", (void *)addr);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    char *cmd = GetCommandLineA(), *p = cmd;
    if (*p == '"') { p++; while (*p && *p != '"') p++; if (*p) p++; } else while (*p && *p != ' ') p++;
    while (*p == ' ') p++;
    if (!*p) { printf("usage: dbgrun program [args]\n"); return 2; }
    STARTUPINFOA si = { sizeof(si) }; PROCESS_INFORMATION pi;
    if (!CreateProcessA(NULL, p, NULL, NULL, TRUE, DEBUG_ONLY_THIS_PROCESS, NULL, NULL, &si, &pi)) {
        printf("CreateProcess failed: %lu\n", GetLastError()); return 2;
    }
    g_proc = pi.hProcess;
    DWORD code = 0; int firstbp = 1;
    for (;;) {
        DEBUG_EVENT e; DWORD cont = DBG_CONTINUE;
        if (!WaitForDebugEvent(&e, INFINITE)) break;
        switch (e.dwDebugEventCode) {
        case OUTPUT_DEBUG_STRING_EVENT: {
            char buf[4096]; SIZE_T n = e.u.DebugString.nDebugStringLength, got = 0;
            if (n >= sizeof(buf)) n = sizeof(buf) - 1;
            if (!e.u.DebugString.fUnicode && ReadProcessMemory(g_proc, e.u.DebugString.lpDebugStringData, buf, n, &got)) {
                buf[got] = 0; printf("[dbg] %s%s", buf, got && buf[got - 1] == '\n' ? "" : "\n");
            }
            break;
        }
        case EXCEPTION_DEBUG_EVENT: {
            EXCEPTION_RECORD *r = &e.u.Exception.ExceptionRecord;
            if (r->ExceptionCode == EXCEPTION_BREAKPOINT && firstbp) { firstbp = 0; break; }
            printf("[exception] %08lx%s", r->ExceptionCode, e.u.Exception.dwFirstChance ? " (first chance)" : " (second chance)");
            where((ULONG_PTR)r->ExceptionAddress);
            if (r->ExceptionCode == 0xC0000409 && r->NumberParameters) printf("  fast-fail code %llu\n", (unsigned long long)r->ExceptionInformation[0]);
            if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2)
                printf("  %s %p\n", r->ExceptionInformation[0] ? "writing" : "reading", (void *)r->ExceptionInformation[1]);
            if (!e.u.Exception.dwFirstChance || r->ExceptionCode == 0xC0000409) {
                HANDLE th = OpenThread(THREAD_GET_CONTEXT, FALSE, e.dwThreadId);
                CONTEXT c; c.ContextFlags = CONTEXT_FULL;
                if (th && GetThreadContext(th, &c)) {
#if defined(_M_ARM64)
                    ULONG_PTR fp = c.Fp; printf("  lr"); where(c.Lr);
#else
                    ULONG_PTR fp = c.Rbp;
#endif
                    for (int i = 0; i < 40 && fp; i++) {
                        ULONG_PTR fr[2]; SIZE_T got;
                        if (!ReadProcessMemory(g_proc, (void *)fp, fr, sizeof(fr), &got) || !fr[1]) break;
                        printf("  #%02d", i); where(fr[1]);
                        if (fr[0] <= fp) break;
                        fp = fr[0];
                    }
                }
                if (th) CloseHandle(th);
            }
            cont = DBG_EXCEPTION_NOT_HANDLED;
            break;
        }
        case EXIT_PROCESS_DEBUG_EVENT:
            code = e.u.ExitProcess.dwExitCode;
            printf("[exit] %08lx\n", code);
            ContinueDebugEvent(e.dwProcessId, e.dwThreadId, DBG_CONTINUE);
            return (int)code;
        case CREATE_PROCESS_DEBUG_EVENT: if (e.u.CreateProcessInfo.hFile) CloseHandle(e.u.CreateProcessInfo.hFile); break;
        case LOAD_DLL_DEBUG_EVENT: if (e.u.LoadDll.hFile) CloseHandle(e.u.LoadDll.hFile); break;
        }
        ContinueDebugEvent(e.dwProcessId, e.dwThreadId, cont);
    }
    return (int)code;
}
