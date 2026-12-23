#include <stdio.h>
#include <windows.h>
void andl_set_tpidr(void *);
void *andl_get_tpidr(void);
static volatile LONG bad;
static DWORD WINAPI worker(void *arg)
{
    uintptr_t v = 0x1000 * ((uintptr_t)arg + 1) + 0xabcd0000;
    andl_set_tpidr((void *)v);
    for (int i = 0; i < 2000; i++) {
        if (i & 1) Sleep(0); else SwitchToThread();
        if ((uintptr_t)andl_get_tpidr() != v) { InterlockedIncrement(&bad); printf("thread %d: lost (%p)\n", (int)(uintptr_t)arg, andl_get_tpidr()); return 1; }
    }
    return 0;
}
int tpidr_test(void)
{
    printf("tpidr at start: %p\n", andl_get_tpidr());
    HANDLE h[4];
    for (int i = 0; i < 4; i++) h[i] = CreateThread(NULL, 0, worker, (void *)(uintptr_t)i, 0, NULL);
    WaitForMultipleObjects(4, h, TRUE, INFINITE);
    printf("tpidr test: %s\n", bad ? "LOST - Windows does not keep TPIDR_EL0" : "kept per thread");
    return bad != 0;
}
