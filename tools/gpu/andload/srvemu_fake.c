#include <stdio.h>
#include <stdlib.h>
#include "srvemu.h"
#ifdef _WIN32
#include <windows.h>
static void *pages(uint64_t n) { return VirtualAlloc(NULL, (SIZE_T)n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); }
static CRITICAL_SECTION cs; static int csinit;
static void lk(void) { if (!csinit) { InitializeCriticalSection(&cs); csinit = 1; } EnterCriticalSection(&cs); }
static void ul(void) { LeaveCriticalSection(&cs); }
#else
#include <pthread.h>
#include <sys/mman.h>
static void *pages(uint64_t n) { void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); return p == MAP_FAILED ? NULL : p; }
static pthread_mutex_t mu = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
static void lk(void) { pthread_mutex_lock(&mu); }
static void ul(void) { pthread_mutex_unlock(&mu); }
#endif
static void *f_alloc(uint64_t size, void **bh) { void *p = pages(size); *bh = p; return p; }
static int f_kick(void *ctx, int type, const void *cmd, uint32_t size)
{
    (void)ctx; (void)cmd;
    fprintf(stderr, "srvemu(fake): kick type %d, %u bytes (not run)\n", type, size);
    return 0;
}
static void *f_ctx(int type, const void *st, uint32_t sz) { (void)st; (void)sz; return (void *)(uintptr_t)type; }
const srvemu_backend srvemu_fake = { f_alloc, NULL, NULL, NULL, NULL, NULL, f_ctx, NULL, f_kick, NULL, NULL, NULL, NULL, lk, ul };
