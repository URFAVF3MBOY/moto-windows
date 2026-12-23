#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <windows.h>
#include "elfload.h"

void andl_set_tpidr(void *);
void *andl_get_tpidr(void);
void *bionic_resolve(const char *name);

static void *code_alloc(size_t size)
{
#ifdef _M_ARM64EC
    typedef PVOID (WINAPI *va2_t)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER *, ULONG);
    va2_t va2 = (va2_t)GetProcAddress(GetModuleHandleA("kernelbase.dll"), "VirtualAlloc2");
    MEM_EXTENDED_PARAMETER p = { 0 };
    p.Type = MemExtendedParameterAttributeFlags;
    p.ULong64 = MEM_EXTENDED_PARAMETER_EC_CODE;
    return va2 ? va2(GetCurrentProcess(), NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE, &p, 1) : NULL;
#else
    return VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
#endif
}

void *os_reserve(size_t size)
{
    DWORD old;
    void *p = code_alloc(size);
    if (p) VirtualProtect(p, size, PAGE_READWRITE, &old);
    return p;
}

#ifdef _M_ARM64EC
typedef ARM64EC_NT_CONTEXT actx;
static DWORD64 *xreg(actx *c, unsigned r)
{
    switch (r) {
    case 0: return &c->X0; case 1: return &c->X1; case 2: return &c->X2; case 3: return &c->X3; case 4: return &c->X4;
    case 5: return &c->X5; case 6: return &c->X6; case 7: return &c->X7; case 8: return &c->X8; case 9: return &c->X9;
    case 10: return &c->X10; case 11: return &c->X11; case 12: return &c->X12; case 15: return &c->X15;
    case 19: return &c->X19; case 20: return &c->X20; case 21: return &c->X21; case 22: return &c->X22;
    case 25: return &c->X25; case 26: return &c->X26; case 27: return &c->X27; case 29: return &c->Fp; case 30: return &c->Lr;
    }
    return NULL;
}
#else
typedef CONTEXT actx;
static DWORD64 *xreg(actx *c, unsigned r) { return r < 31 ? &c->X[r] : NULL; }
#endif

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
    if (!arena || used + 32 > 0x10000) { arena = code_alloc(0x10000); used = 0; }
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
#define STACK_READY 0x80000
static void stack_ready(void)
{
    ULONG_PTR lo, hi;
    GetCurrentThreadStackLimits(&lo, &hi);
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    ULONG_PTR cur = (ULONG_PTR)tib->StackLimit, want = hi - STACK_READY;
    MEMORY_BASIC_INFORMATION g;
    if (cur <= lo || cur > hi || !VirtualQuery((void *)(cur - 0x1000), &g, sizeof(g)) || g.State != MEM_COMMIT ||
        !(g.Protect & PAGE_GUARD)) return;
    ULONG_PTR guard = 0x1000;
    while (cur - guard > lo && VirtualQuery((void *)(cur - guard - 0x1000), &g, sizeof(g)) && g.State == MEM_COMMIT &&
           (g.Protect & PAGE_GUARD)) guard += 0x1000;
    if (hi - lo < STACK_READY || want < lo + guard + 0x2000) want = lo + guard + 0x2000;
    if (want >= cur - guard) return;
    DWORD old;
    if (!VirtualAlloc((void *)(want - guard), cur - want, MEM_COMMIT, PAGE_READWRITE)) return;
    if (!VirtualProtect((void *)(want - guard), guard, PAGE_READWRITE | PAGE_GUARD, &old)) return;
    if (!VirtualProtect((void *)(cur - guard), guard, PAGE_READWRITE, &old)) return;
    tib->StackLimit = (void *)want;
}
static uint64_t *thread_block(void)
{
    stack_ready();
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
    actx *x = (actx *)e->ContextRecord;
    if (!elf_where((uintptr_t)x->Pc, &off0)) {
        static volatile LONG inst;
        if (c != EXCEPTION_ACCESS_VIOLATION || InterlockedExchange(&inst, 1)) return EXCEPTION_CONTINUE_SEARCH;
        fprintf(stderr, "andload: access violation outside the vendor code\n");
        where("pc", (uintptr_t)x->Pc);
        where("lr", (uintptr_t)x->Lr);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (c == EXCEPTION_ILLEGAL_INSTRUCTION) {
        uint32_t insn = *(uint32_t *)x->Pc;
        if ((insn & 0xffffffe0u) == 0xd53b0020u) {
            unsigned rt = insn & 31;
            if (xreg(x, rt)) *xreg(x, rt) = 0x8444c004ull;
            x->Pc += 4;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if ((insn & 0xfff8f000u) == 0xd5087000u) {
            static LONG once;
            if (!InterlockedExchange(&once, 1)) fprintf(stderr, "andload: skipping user-mode cache maintenance (%08x)\n", insn);
            x->Pc += 4;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (c == EXCEPTION_ACCESS_VIOLATION && !andl_get_tpidr() && e->ExceptionRecord->NumberParameters >= 2 &&
        e->ExceptionRecord->ExceptionInformation[1] < 8192) {
        uint32_t insn = *(uint32_t *)x->Pc;
        unsigned rn = (insn >> 5) & 31;
        if ((insn & 0x0a000000u) == 0x08000000u && xreg(x, rn) && *xreg(x, rn) == 0) {
            *xreg(x, rn) = (DWORD64)(uintptr_t)thread_block();
            static LONG once;
            if (!InterlockedExchange(&once, 1)) fprintf(stderr, "andload: bionic thread block for a thread started before the DLL\n");
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    fprintf(stderr, "andload: exception %08lx\n", c);
    where("pc", (uintptr_t)x->Pc);
    where("lr", (uintptr_t)x->Lr);
    if (e->ExceptionRecord->NumberParameters >= 2)
        fprintf(stderr, "  %s address %p\n", e->ExceptionRecord->ExceptionInformation[0] ? "write" : "read",
                (void *)e->ExceptionRecord->ExceptionInformation[1]);
    fprintf(stderr, "  x0 %llx x1 %llx x2 %llx x19 %llx sp %llx\n", x->X0, x->X1,
            x->X2, x->X19, x->Sp);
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
