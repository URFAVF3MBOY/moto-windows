#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <windows.h>
#include "elfload.h"

void andl_set_tpidr(void *);
void *andl_get_tpidr(void);
void *bionic_resolve(const char *name);

void *os_reserve(size_t size) { return VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); }

void os_protect_exec(void *p, size_t size)
{
    DWORD old;
    VirtualProtect(p, size, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), p, size);
}

void andl_unimpl(void);
void *andl_tlsdesc_resolve(void);
uint64_t andl_unimpl_c(const char *name)
{
    static char seen[64][64];
    static int nseen;
    for (int i = 0; i < nseen; i++) if (!strcmp(seen[i], name)) return 0;
    if (nseen < 64) snprintf(seen[nseen++], 64, "%s", name);
    fprintf(stderr, "andload: unimplemented %s called (returns 0)\n", name);
    return 0;
}
void *os_missing_stub(const char *name)
{
    static unsigned char *arena;
    static size_t used;
    if (!arena || used + 32 > 0x10000) { arena = VirtualAlloc(NULL, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE); used = 0; }
    uint32_t *c = (uint32_t *)(arena + used);
    c[0] = 0x58000091;
    c[1] = 0x580000b0;
    c[2] = 0xd61f0200;
    c[3] = 0xd503201f;
    char *n = _strdup(name);
    memcpy(c + 4, &n, 8);
    void *f = (void *)andl_unimpl;
    memcpy(c + 6, &f, 8);
    FlushInstructionCache(GetCurrentProcess(), c, 32);
    used += 32;
    return c;
}

static int64_t g_tls_next = 0x1000;
int64_t os_tls_alloc(size_t size, size_t align)
{
    if (align < 16) align = 16;
    int64_t off = (g_tls_next + (int64_t)align - 1) & ~((int64_t)align - 1);
    g_tls_next = off + (int64_t)size;
    if (g_tls_next > 8192) { fprintf(stderr, "andload: out of static TLS\n"); abort(); }
    return off;
}
void *os_tlsdesc_resolver(void) { return (void *)andl_tlsdesc_resolve; }

static void where(const char *what, uintptr_t a)
{
    uintptr_t off = 0;
    const char *m = elf_where(a, &off);
    if (m) fprintf(stderr, "  %s %p = %s+0x%llx\n", what, (void *)a, m, (unsigned long long)off);
    else fprintf(stderr, "  %s %p\n", what, (void *)a);
}
static uint64_t *thread_block(void)
{
    uint64_t *blk = (uint64_t *)VirtualAlloc(NULL, 8192, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    blk[5] = 0x5eed5eed5eed5eedull;
    andl_set_tpidr(blk);
    return blk;
}
static LONG CALLBACK crash(EXCEPTION_POINTERS *e)
{
    DWORD c = e->ExceptionRecord->ExceptionCode;
    if (c < 0x80000000u || c == 0x406d1388) return EXCEPTION_CONTINUE_SEARCH;
    uintptr_t off0;
    if (!elf_where((uintptr_t)e->ContextRecord->Pc, &off0)) {
        static volatile LONG inst;
        if (c != EXCEPTION_ACCESS_VIOLATION || InterlockedExchange(&inst, 1)) return EXCEPTION_CONTINUE_SEARCH;
        fprintf(stderr, "andload: access violation outside the vendor code\n");
        where("pc", (uintptr_t)e->ContextRecord->Pc);
        where("lr", (uintptr_t)e->ContextRecord->Lr);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (c == EXCEPTION_ILLEGAL_INSTRUCTION) {
        uint32_t insn = *(uint32_t *)e->ContextRecord->Pc;
        if ((insn & 0xffffffe0u) == 0xd53b0020u) {
            unsigned rt = insn & 31;
            if (rt < 31) e->ContextRecord->X[rt] = 0x8444c004ull;
            e->ContextRecord->Pc += 4;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if ((insn & 0xfff8f000u) == 0xd5087000u) {
            static LONG once;
            if (!InterlockedExchange(&once, 1)) fprintf(stderr, "andload: skipping user-mode cache maintenance (%08x)\n", insn);
            e->ContextRecord->Pc += 4;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (c == EXCEPTION_ACCESS_VIOLATION && !andl_get_tpidr() && e->ExceptionRecord->NumberParameters >= 2 &&
        e->ExceptionRecord->ExceptionInformation[1] < 8192) {
        uint32_t insn = *(uint32_t *)e->ContextRecord->Pc;
        unsigned rn = (insn >> 5) & 31;
        if ((insn & 0x0a000000u) == 0x08000000u && rn < 31 && e->ContextRecord->X[rn] == 0) {
            e->ContextRecord->X[rn] = (DWORD64)(uintptr_t)thread_block();
            static LONG once;
            if (!InterlockedExchange(&once, 1)) fprintf(stderr, "andload: bionic thread block for a thread started before the DLL\n");
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    fprintf(stderr, "andload: exception %08lx\n", c);
    where("pc", (uintptr_t)e->ContextRecord->Pc);
    where("lr", (uintptr_t)e->ContextRecord->Lr);
    if (e->ExceptionRecord->NumberParameters >= 2)
        fprintf(stderr, "  %s address %p\n", e->ExceptionRecord->ExceptionInformation[0] ? "write" : "read",
                (void *)e->ExceptionRecord->ExceptionInformation[1]);
    fprintf(stderr, "  x0 %llx x1 %llx x2 %llx x19 %llx sp %llx\n", e->ContextRecord->X0, e->ContextRecord->X1,
            e->ContextRecord->X2, e->ContextRecord->X19, e->ContextRecord->Sp);
    fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_CONTINUE_SEARCH;
}

void os_thread_init(void)
{
    static int handler;
    if (!handler) { handler = 1; AddVectoredExceptionHandler(1, crash); setvbuf(stderr, NULL, _IONBF, 0); }
    if (andl_get_tpidr()) return;
    thread_block();
}

void *host_resolve(const char *name) { return bionic_resolve(name); }
