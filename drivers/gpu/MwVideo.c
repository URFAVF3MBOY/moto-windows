/* SPDX-License-Identifier: MIT */
#include <ntddk.h>
#include "MwLog.h"
#include "MwGpuHw.h"
#include "MwUapi.h"
#include "MwVideo.h"

#define TAG 'dVwM'
#define Log MwLog
void MwSmc4(ULONG64 *x);

enum { P_SPM, P_INFRA, P_IOMMU, P_CFG, P_CORE, P_MB, P_MB3 = P_MB + 3, P_MB4, P_LARB, P_GCON, P_COUNT };
static const ULONG g_Pa[P_COUNT] = { 0x1C001000, 0x10001000, 0x1E802000, 0x1EC24000, 0x1EC30000, 0x1ECFB000, 0x1ECFC000,
                                     0x1ECFD000, 0x1ECFE000, 0x1ECFF000, 0x1602E000, 0x1602F000 };
static PUCHAR g_Reg[P_COUNT];
#define R(p, o) (*(volatile ULONG *)(g_Reg[p] + (o)))
static VOID W(ULONG p, ULONG o, ULONG v) { R(p, o) = v; __dsb(_ARM64_BARRIER_SY); }

static BOOLEAN Till(ULONG p, ULONG o, ULONG mask, ULONG want)
{
    ULONG i;
    for (i = 0; i < 2000; i++) {
        if ((R(p, o) & mask) == want) return TRUE;
        KeStallExecutionProcessor(10);
    }
    Log("video: register %08x is %08x, wanted %08x of %08x\n", g_Pa[p] + o, R(p, o), want, mask);
    return FALSE;
}

static VOID Nap(ULONG us)
{
    LARGE_INTEGER t;
    t.QuadPart = -10LL * us;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
}

static ULONG64 Smc(ULONG64 id, ULONG64 a, ULONG64 b, ULONG64 c)
{
    ULONG64 x[8] = { id, a, b, c, 0, 0, 0, 0 };
    MwSmc4(x);
    return x[0];
}

#define TABLES     512u
#define TAB_BYTES  (0x10000u + TABLES * 1024u + 0x1000u)
typedef struct { ULONG Used, Type; ULONG64 Iova; ULONG Size; PMDL Mdl; PUCHAR Va; } BUF;
static PUCHAR   g_TabRaw, g_Tab;
static ULONG64  g_TabPa;
static ULONG    g_TabUsed;
static BUF      g_Rsv;

#define TA(v) ((ULONG)((v) & 0xFFFFF000) | (ULONG)((v) >> 32))
static BOOLEAN Flushed(VOID)
{
    ULONG i;
    for (i = 0; i < 1000 && !R(P_IOMMU, 0x12C); i++) KeStallExecutionProcessor(1);
    W(P_IOMMU, 0x12C, 0);
    if (i == 1000) Log("video: translator flush timed out\n");
    return i < 1000;
}

static BOOLEAN Announce(ULONG64 iova, ULONG size)
{
    const ULONG64 e = iova + size - 1;
    const ULONG64 r = Smc(0xBB00FFA7, TA(iova), TA(e), 0);
    if (r) Log("video: hypervisor refused %llx + %x: %llx\n", iova, size, r);
    W(P_IOMMU, 0x2C, 3); W(P_IOMMU, 0x24, TA(iova)); W(P_IOMMU, 0x28, TA(e)); W(P_IOMMU, 0x20, 1);
    return Flushed() && !r;
}

static BOOLEAN Entries(ULONG64 iova, ULONG size, const PFN_NUMBER *pfn)
{
    ULONG *pd = (ULONG *)g_Tab, i;
    for (i = 0; i < size >> 12; i++) {
        const ULONG64 v = iova + ((ULONG64)i << 12);
        const ULONG a = (ULONG)(v >> 20);
        ULONG *pt;
        if (!pd[a]) {
            if (!pfn) continue;
            if (g_TabUsed == TABLES) return FALSE;
            pd[a] = (ULONG)(g_TabPa + 0x10000 + g_TabUsed++ * 1024) | 9;
            MwHwCleanRange(&pd[a], 4);
        }
        pt = (ULONG *)(g_Tab + ((pd[a] & ~0x3FFu) - (ULONG)g_TabPa)) + (v >> 12 & 255);
        if (pfn) {
            const ULONG64 pa = (ULONG64)pfn[i] << 12;
            *pt = (ULONG)pa | 0xC42 | (ULONG)(pa >> 32 & 1) << 9 | (ULONG)(pa >> 33 & 1) << 4 | (ULONG)(pa >> 34 & 1) << 5;
        } else *pt = 0;
        if ((v >> 12 & 15) == 15 || i + 1 == size >> 12) MwHwCleanRange((PVOID)((ULONG_PTR)pt & ~(ULONG_PTR)63), 64);
    }
    return TRUE;
}

static VOID BufFree(BUF *b)
{
    if (!b->Used) return;
    if (b->Mdl) {
        Entries(b->Iova, b->Size, NULL);
        Announce(b->Iova, b->Size);
        if (b->Va) MmUnmapLockedPages(b->Va, b->Mdl);
        MmFreePagesFromMdl(b->Mdl);
        ExFreePool(b->Mdl);
    }
    RtlZeroMemory(b, sizeof(*b));
}

static BOOLEAN BufMake(BUF *b, ULONG type, ULONG64 iova, ULONG size, MEMORY_CACHING_TYPE cache)
{
    PHYSICAL_ADDRESS lo, hi, skip;
    size = (size + 0xFFF) & ~0xFFFu;
    RtlZeroMemory(b, sizeof(*b));
    lo.QuadPart = 0x40000000; hi.QuadPart = 0x4FFFFFFFFLL; skip.QuadPart = 0;
    b->Used = 1; b->Type = type; b->Iova = iova; b->Size = size;
    b->Mdl = MmAllocatePagesForMdlEx(lo, hi, skip, size, cache, MM_ALLOCATE_FULLY_REQUIRED);
    if (!b->Mdl) { RtlZeroMemory(b, sizeof(*b)); return FALSE; }
    b->Va = (PUCHAR)MmMapLockedPagesSpecifyCache(b->Mdl, KernelMode, cache, NULL, FALSE, NormalPagePriority | MdlMappingNoExecute);
    if (b->Va) {
        RtlZeroMemory(b->Va, size);
        MwHwCleanRange(b->Va, size);
        if (Entries(iova, size, MmGetMdlPfnArray(b->Mdl)) && Announce(iova, size)) return TRUE;
    }
    BufFree(b);
    return FALSE;
}

static BOOLEAN Post(ULONG mb, ULONG pin, const ULONG *w, ULONG n)
{
    ULONG i;
    if (!Till(P_MB + mb, 0x100, 1u << pin, 0)) return FALSE;
    for (i = 0; i < n; i++) R(P_MB + mb, pin * 8 + i * 4) = w[i];
    __dsb(_ARM64_BARRIER_SY);
    W(P_MB + mb, 0x100, 1u << pin);
    return TRUE;
}

static BOOLEAN Fetch(ULONG mb, ULONG pin, ULONG *w, ULONG n)
{
    ULONG i;
    if (!(R(P_MB + mb, 0x10C) >> pin & 1)) return FALSE;
    for (i = 0; i < n; i++) w[i] = R(P_MB + mb, pin * 8 + i * 4);
    W(P_MB + mb, 0x10C, 1u << pin);
    W(P_CFG, 0x94, 1);
    return TRUE;
}

#define SESSIONS   4u
#define MAX_FB     24u
#define MAX_WORK   128u
#define BITS_SIZE  0x200000u
#define VSI_LISTS  64u
#define VSI_LIST(l) (8 * VSI_LISTS + 16 + (l) * (48 * VSI_LISTS + 16))
#define VSI_DEC    VSI_LIST(2)
#define VSI_PIC    (VSI_DEC + 200)
typedef struct {
    BOOLEAN Used, Made, Header;
    HANDLE  Pid;
    ULONG   Codec, Width, Height, Vsi, Fbs, BufW, BufH;
    PUCHAR  Shm;
    BUF     Bits, Fb[MAX_FB], Work[MAX_WORK];
    BOOLEAN Busy[MAX_FB];
} SESSION;
static SESSION *g_S[SESSIONS];
static KEVENT   g_Lock;
static BOOLEAN  g_Notify, g_Running, g_Dead, g_Vde;
static LONG     g_LockMade;
static PEX_TIMER g_Timer;
#define RSV_IOVA  0x15FA00000ull
#define RSV_SIZE  0x5F8000u
#define SHM_OFF   0x580000u
#define SHM_SIZE  0x78000u
#define CTX(i)    (0x16u + (i))
#define INST(i)   (0x4D570001u + (i))

static ULONG64 Gap(ULONG type, ULONG size)
{
    const ULONG64 lo = type ? 0x170000000ull : 0x160000000ull;
    ULONG64 at = lo;
    ULONG s, k;
again:
    for (s = 0; s < SESSIONS; s++)
        if (g_S[s])
            for (k = 0; k < MAX_WORK; k++) {
                const BUF *b = &g_S[s]->Work[k];
                if (b->Used && b->Type == type && at < b->Iova + b->Size + 0x10000 && b->Iova < at + size + 0x10000) {
                    at = (b->Iova + b->Size + 0x1FFFF) & ~0xFFFFull;
                    goto again;
                }
            }
    return at + size <= lo + 0x10000000ull ? at : 0;
}

static BOOLEAN Tx(const ULONG *p, ULONG bytes)
{
    ULONG w[18] = { 1, bytes };
    RtlCopyMemory(w + 2, p, bytes);
    return Post(0, 0, w, 18);
}

static VOID Serve(ULONG *m)
{
    const ULONG i = m[4] - INST(0);
    SESSION *s = i < SESSIONS ? g_S[i] : NULL;
    ULONG k;
    const ULONG id = m[0], type = m[6], pool = type == 2 ? 1 : type;
    m[1] = i < SESSIONS ? CTX(i) : 0;
    if (id == 0xC005) {
        ULONG64 iova = 0;
        ULONG size = (m[7] + 0x103F) & ~0xFFFu;
        if (type == 6) { iova = RSV_IOVA + SHM_OFF; m[7] = SHM_SIZE; m[14] = 0x5FBFF001; m[15] = 0x5FBFD001; }
        else if (pool <= 1 && s && m[7] && m[7] <= 0x4000000) {
            for (k = 0; k < MAX_WORK && s->Work[k].Used; k++) ;
            if (k < MAX_WORK) iova = Gap(pool, size);
            if (iova && !BufMake(&s->Work[k], pool, iova, size, MmWriteCombined)) iova = 0;
        }
        if (!iova) Log("video: no memory for the decoder (kind %u, %x bytes)\n", type, m[7]);
        m[0] = 0xD005; m[2] = iova ? 0 : (ULONG)-1;
        m[8] = m[10] = (ULONG)iova; m[9] = m[11] = (ULONG)(iova >> 32); m[12] = 0x1000; m[13] = 0;
        Tx(m, 0x40);
    } else if (id == 0xC006) {
        m[0] = 0xD006; m[2] = 0; Tx(m, 0x40);
    } else if (id == 0xC009) {
        m[0] = 0xD008; m[2] = s && type == s->Codec ? 0 : (ULONG)-1; Tx(m, 0x20);
    } else if (id >= 0xC001 && id <= 0xC004) {
        m[0] = id + 0x1000; if (m[0] & 1) m[2] = 0; Tx(m, 0x20);
    } else if (id == 0xC007) { m[0] = 0xD007; m[2] = 0; Tx(m, 0x20); }
    else Log("video: message %x\n", id);
}

static VOID Faults(const char *when)
{
    static ULONG said;
    const ULONG a = R(P_IOMMU, 0x130), b = R(P_IOMMU, 0x134);
    if ((a | b) && said++ < 20)
        Log("video: translator fault (%s) %x %x address %x %x id %x\n", when, a, b, R(P_IOMMU, 0x13C), R(P_IOMMU, 0x144), R(P_IOMMU, 0x150));
}

static BOOLEAN Pump(ULONG want, ULONG *out)
{
    const ULONG64 t0 = KeQueryInterruptTime();
    ULONG w[18], *m = w + 2, n = 0;
    while (KeQueryInterruptTime() - t0 < 15000000ull) {
        if (!Fetch(0, 9, w, 18)) {
            if (n++ < 10 || !g_Timer) { if (g_Timer) KeStallExecutionProcessor(10); else Nap(500); }
            else { ExSetTimer(g_Timer, -2500, 0, NULL); KeWaitForSingleObject(g_Timer, Executive, KernelMode, FALSE, NULL); }
            continue;
        }
        n = 0;
        if (m[0] == want) { if (out) RtlCopyMemory(out, m, 64); return TRUE; }
        if (m[0] >> 12 == 0xC) Serve(m);
        else Log("video: answer %x, wanted %x\n", m[0], want);
    }
    Log("video: no answer %x, core status %x pc %x: no more video until Windows restarts\n", want, R(P_CORE, 0x70), R(P_CORE, 0x80));
    Faults("no answer");
    g_Dead = TRUE;
    return FALSE;
}

static BOOLEAN Cmd(ULONG i, ULONG id, ULONG a, ULONG b, ULONG c, ULONG bytes, ULONG want)
{
    ULONG p[16] = { id, CTX(i), g_S[i]->Vsi, a, b, c, 0 };
    if (g_Dead) return FALSE;
    if (Tx(p, bytes)) return Pump(want, NULL);
    g_Dead = TRUE;
    return FALSE;
}

static BOOLEAN Vde(BOOLEAN on)
{
    ULONG v = R(P_SPM, 0xE34), i;
#define V(x) (v = (x), W(P_SPM, 0xE34, v))
    if (on == g_Vde) return TRUE;
    if (on) {
        if (!((v & 0x10) == 0 && (v & 0xC) == 0xC)) {
            V(v | 4); V(v | 8);
            if (!Till(P_SPM, 0xF34, 1 << 13, 1 << 13) || !Till(P_SPM, 0xF38, 1 << 13, 1 << 13)) return FALSE;
            KeStallExecutionProcessor(100);
            V(v & ~0x10u); V(v & ~2u); V(v | 1); V(v & ~0x100u);
            if (!Till(P_SPM, 0xE34, 0x1000, 0)) return FALSE;
            W(P_INFRA, 0xC28, 1 << 13); if (!Till(P_INFRA, 0xC2C, 1 << 13, 0)) return FALSE;
            W(P_INFRA, 0xC18, 1 << 20); if (!Till(P_INFRA, 0xC1C, 1 << 20, 0)) return FALSE;
        }
        g_Vde = TRUE;
        W(P_GCON, 0, 0x111); W(P_GCON, 8, 1); W(P_GCON, 0x190, R(P_GCON, 0x190) | 1); W(P_GCON, 0x200, 0x101);
        for (i = 0; i < 13; i++) W(P_LARB, 0x380 + 4 * i, R(P_LARB, 0x380 + 4 * i) | 0x5501);
        W(P_LARB, 0x24, 0x370256); W(P_LARB, 0x40, 1);
    } else {
        W(P_INFRA, 0xC14, 1 << 20); Till(P_INFRA, 0xC1C, 1 << 20, 1 << 20);
        W(P_INFRA, 0xC24, 1 << 13); Till(P_INFRA, 0xC2C, 1 << 13, 1 << 13);
        V(v | 0x100); Till(P_SPM, 0xE34, 0x1000, 0x1000);
        V(v | 2); V(v & ~1u); V(v | 0x10); V(v & ~4u); V(v & ~8u);
        Till(P_SPM, 0xF34, 1 << 13, 0);
        g_Vde = FALSE;
    }
#undef V
    return TRUE;
}

static BOOLEAN FirstStart(VOID)
{
    UNICODE_STRING n = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\gpu\\VideoStarted");
    UNICODE_STRING t = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\vt\\Started");
    OBJECT_ATTRIBUTES a;
    HANDLE k;
    ULONG d = 0;
    InitializeObjectAttributes(&a, &t, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&k, KEY_READ, &a))) { ZwClose(k); return FALSE; }
    InitializeObjectAttributes(&a, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateKey(&k, KEY_READ, &a, 0, NULL, REG_OPTION_VOLATILE, &d))) return FALSE;
    ZwClose(k);
    return d == REG_CREATED_NEW_KEY;
}

static BOOLEAN Start(VOID)
{
    static const ULONG64 region[4][2] = { { 0x110000000ull, 512 }, { 0x130000000ull, 512 }, { 0x150000000ull, 256 }, { 0x160000000ull, 256 } };
    PHYSICAL_ADDRESS lo, hi, none;
    ULONG i, w[2];
    if (g_Running) return !g_Dead;
    if (g_Dead) return FALSE;
    g_Dead = TRUE;
    for (i = 0; i < P_COUNT; i++) {
        PHYSICAL_ADDRESS p;
        p.QuadPart = g_Pa[i];
        if (!g_Reg[i] && !(g_Reg[i] = (PUCHAR)MmMapIoSpaceEx(p, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE))) return FALSE;
    }
    if (~R(P_SPM, 0xF34) & (3u << 27) || ~R(P_SPM, 0xF38) & (3u << 27)) { Log("video: the video processor has no power\n"); return FALSE; }
    if (R(P_IOMMU, 0)) { Log("video: the translator is in use\n"); return FALSE; }
    if (Smc(0xBB00FFA4, 0, 0, 0) != 1) { Log("video: another hypervisor interface\n"); return FALSE; }
    lo.QuadPart = 0x40000000; hi.QuadPart = 0xFFFFFFFF; none.QuadPart = 0;
    g_TabRaw = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(TAB_BYTES + 0x10000, lo, hi, none, MmCached);
    if (!g_TabRaw) { Log("video: no memory for the tables\n"); return FALSE; }
    g_TabPa = (ULONG64)MmGetPhysicalAddress(g_TabRaw).QuadPart;
    g_Tab = g_TabRaw + ((0 - g_TabPa) & 0xFFFF);
    g_TabPa = (g_TabPa + 0xFFFF) & ~0xFFFFull;
    RtlZeroMemory(g_Tab, TAB_BYTES);
    MwHwCleanRange(g_Tab, TAB_BYTES);
    if (!FirstStart()) { Log("video: the video processor already ran since Windows started\n"); return FALSE; }

    for (i = 0; i < 4; i++) Smc(0xBB00FFA5, region[i][0] >> 12, region[i][1] << 8, 0);
    W(P_IOMMU, 0x110, R(P_IOMMU, 0x110) | 0xA); W(P_IOMMU, 0x50, 0); W(P_IOMMU, 0x48, R(P_IOMMU, 0x48) & ~0xA000Au);
    W(P_IOMMU, 0x114, (ULONG)(g_TabPa + 0x10000 + TABLES * 1024)); W(P_IOMMU, 0x120, 0x63); W(P_IOMMU, 0x124, 0x1FBF);
    if (Smc(0xC2000514, 0x400, 0, 0)) { Log("video: secure translator refused\n"); return FALSE; }
    W(P_IOMMU, 0, (ULONG)g_TabPa);
    W(P_IOMMU, 0x2C, 3); W(P_IOMMU, 0x20, 2); Flushed();
    if (!BufMake(&g_Rsv, 0, RSV_IOVA, RSV_SIZE, MmWriteCombined)) { Log("video: no memory for the firmware\n"); return FALSE; }

    if (Smc(0xC200052E, 1, 0, 0)) { Log("video: power on refused\n"); return FALSE; }
    KeStallExecutionProcessor(100);
    for (i = 0; i < 5; i++) W(P_MB + i, 0x10C, 0xFFFFFFFF);
    W(P_CORE, 0x44, 0x5FA00001); W(P_CORE, 0x48, RSV_SIZE);
    if (Smc(0xC200052C, 3, 0, 0)) { Log("video: start refused\n"); return FALSE; }
    for (i = 0; i < 100; i++) {
        if (Fetch(3, 15, w, 1)) { g_Running = TRUE; g_Dead = FALSE; Log("video: processor ready (%x)\n", w[0]); return TRUE; }
        Nap(10000);
    }
    Log("video: the processor did not start, status %x pc %x\n", R(P_CORE, 0x70), R(P_CORE, 0x80));
    Faults("start");
    return FALSE;
}

static VOID Poke(SESSION *s, ULONG o, ULONG64 v) { *(volatile ULONG64 *)(s->Shm + o) = v; }
static ULONG Peek(SESSION *s, ULONG o) { return *(volatile ULONG *)(s->Shm + o); }
#define BITS_IOVA(i)   (0x110000000ull + (i) * 0x400000ull)
#define FB_IOVA(i, f)  (0x180000000ull + (i) * 0x10000000ull + (f) * 0x400000ull)
#define FB_MARK        0x2001u

static BOOLEAN Feed(ULONG i, ULONG bytes, LONG fb)
{
    SESSION *s = g_S[i];
    Poke(s, VSI_DEC + 8, BITS_IOVA(i));
    Poke(s, VSI_DEC + 152, 0x1001);
    if (fb >= 0) {
        Poke(s, VSI_DEC + 24, FB_IOVA(i, fb));
        Poke(s, VSI_DEC + 160, FB_MARK + fb);
        Poke(s, VSI_DEC + 168, 1 | (ULONG64)fb << 32);
    } else Poke(s, VSI_DEC + 160, 0);
    __dsb(_ARM64_BARRIER_SY);
    return Cmd(i, 0xA001, bytes, BITS_SIZE, 0, 0x1C, 0xB001);
}

static VOID Returned(SESSION *s)
{
    LONG l;
    for (l = 1; l >= 0; l--) {
        const ULONG b = VSI_LIST(l), t = b + 48 * VSI_LISTS;
        ULONG r = Peek(s, t), n = Peek(s, t + 8), k;
        if (r >= VSI_LISTS || n > VSI_LISTS) continue;
        for (; n; n--, r = (r + 1) % VSI_LISTS) {
            k = Peek(s, b + 48 * r) - FB_MARK;
            if (!l && k < MAX_FB) s->Busy[k] = FALSE;
        }
        *(volatile ULONG *)(s->Shm + t) = r;
        *(volatile ULONG *)(s->Shm + t + 8) = 0;
    }
    __dsb(_ARM64_BARRIER_SY);
}

static VOID Close(ULONG i)
{
    SESSION *s = g_S[i];
    ULONG k;
    if (!s) return;
    if (s->Made && !g_Dead) { Cmd(i, 0xA004, 0, 0, 0, 0x10, 0xB004); Cmd(i, 0xA003, 0, 0, 0, 0x10, 0xB003); }
    if (g_Dead && s->Made) { Log("video: a session's memory is kept\n"); g_S[i] = NULL; return; }
    for (k = 0; k < MAX_FB; k++) BufFree(&s->Fb[k]);
    for (k = 0; k < MAX_WORK; k++) BufFree(&s->Work[k]);
    BufFree(&s->Bits);
    g_S[i] = NULL;
    ExFreePoolWithTag(s, TAG);
    for (k = 0; k < SESSIONS && !g_S[k]; k++) ;
    if (k == SESSIONS && g_Running) Vde(FALSE);
}

static NTSTATUS Open(MW_ESC_VIDEO *e)
{
    ULONG i, m[16];
    SESSION *s;
    if (e->HeaderSize && e->HeaderSize != 5) return STATUS_NOT_SUPPORTED;
    if (e->Width < 64 || e->Height < 64 || e->Width > 1920 || e->Height > 1088) return STATUS_NOT_SUPPORTED;
    for (i = 0; i < SESSIONS && g_S[i]; i++) ;
    if (i == SESSIONS) return STATUS_TOO_MANY_SESSIONS;
    if (!Start() || !Vde(TRUE)) return STATUS_DEVICE_NOT_READY;
    s = (SESSION *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*s), TAG);
    if (!s) return STATUS_NO_MEMORY;
    g_S[i] = s;
    s->Codec = e->HeaderSize ? e->HeaderSize : 1;
    s->Used = TRUE; s->Pid = PsGetCurrentProcessId(); s->Width = e->Width; s->Height = e->Height;
    if (!BufMake(&s->Bits, 2, BITS_IOVA(i), BITS_SIZE, MmWriteCombined)) { Close(i); return STATUS_NO_MEMORY; }
    {
        ULONG p[16] = { 0xA000, CTX(i), 0, 0, INST(i), 0 };
        s->Made = TRUE;
        if (!Tx(p, 0x18) || !Pump(0xB000, m)) { g_Dead = TRUE; Close(i); return STATUS_DEVICE_NOT_READY; }
    }
    s->Vsi = m[6];
    if (m[2] || s->Vsi < 0xCFF80000 || s->Vsi > 0xCFF80000 + SHM_SIZE - 0x4000) {
        Log("video: no instance: %x %x\n", m[2], s->Vsi);
        s->Made = FALSE; Close(i);
        return STATUS_DEVICE_NOT_READY;
    }
    s->Shm = g_Rsv.Va + SHM_OFF + (s->Vsi - 0xCFF80000);
    if (!Cmd(i, 0xA005, 1, 0, 0, 0x40, 0xB005) || !Cmd(i, 0xA005, 0, 0, 0, 0x40, 0xB005)) { Close(i); return STATUS_DEVICE_NOT_READY; }
    e->Session = i + 1; e->Error = e->HeaderSize;
    Log("video: session %u, codec %u, %ux%u, process %llu\n", i, s->Codec, e->Width, e->Height, (ULONG64)(ULONG_PTR)s->Pid);
    return STATUS_SUCCESS;
}

static VOID Rows(PUCHAR out, ULONG pitch, const UCHAR *in, ULONG bufw, ULONG w, ULONG h, ULONG bh)
{
    ULONG x, y, k;
    for (y = 0; y < h; y += bh)
        for (x = 0; x < w; x += 16) {
            const ULONG64 *a = (const ULONG64 *)(in + (SIZE_T)y * bufw + x * bh);
            PUCHAR o = out + (SIZE_T)y * pitch + x;
            const ULONG n = min(bh, h - y);
            if (w - x >= 16) for (k = 0; k < n; k++, a += 2, o += pitch) { ((UNALIGNED ULONG64 *)o)[0] = a[0]; ((UNALIGNED ULONG64 *)o)[1] = a[1]; }
            else for (k = 0; k < n; k++, a += 2, o += pitch) RtlCopyMemory(o, a, w - x);
        }
}

static NTSTATUS Decode(MW_ESC_VIDEO *e)
{
    const ULONG i = e->Session - 1;
    SESSION *s = i < SESSIONS ? g_S[i] : NULL;
    ULONG n = (e->BitsSize + 7) & ~7u, k, fb, uvh;
    LARGE_INTEGER t0, t1, f;
    if (!s || s->Pid != PsGetCurrentProcessId()) return STATUS_INVALID_HANDLE;
    if (g_Dead) return STATUS_DEVICE_NOT_READY;
    if (!e->BitsSize || n > BITS_SIZE - 64 || e->HeaderSize > e->BitsSize) return STATUS_INVALID_PARAMETER;
    uvh = (s->Height + 1) / 2;
    if (e->Pitch < s->Width || e->Pitch > 0x4000 || e->OutSize < (ULONG64)e->Pitch * (s->Height + uvh)) return STATUS_BUFFER_TOO_SMALL;
    t0 = KeQueryPerformanceCounter(&f);
    __try {
        ProbeForRead((PVOID)(ULONG_PTR)e->BitsVa, e->BitsSize, 1);
        ProbeForWrite((PVOID)(ULONG_PTR)e->OutVa, (SIZE_T)e->OutSize, 1);
        RtlCopyMemory(s->Bits.Va, (PVOID)(ULONG_PTR)e->BitsVa, e->BitsSize);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return STATUS_ACCESS_VIOLATION; }
    RtlZeroMemory(s->Bits.Va + e->BitsSize, n - e->BitsSize + 64);
    if (!s->Header) {
        UCHAR save[64];
        ULONG size;
        if (!e->HeaderSize) return STATUS_INVALID_PARAMETER;
        RtlCopyMemory(save, s->Bits.Va + e->HeaderSize, sizeof save);
        RtlZeroMemory(s->Bits.Va + e->HeaderSize, sizeof save);
        if (!Feed(i, e->HeaderSize, -1)) return STATUS_DEVICE_NOT_READY;
        s->BufW = Peek(s, VSI_PIC + 8); s->BufH = Peek(s, VSI_PIC + 12); size = Peek(s, VSI_PIC + 16);
        s->Fbs = min(Peek(s, VSI_DEC) + 3, MAX_FB);
        Log("video: session %u: picture %ux%u, buffer %ux%u, %x bytes, %u buffers\n", i, Peek(s, VSI_PIC), Peek(s, VSI_PIC + 4), s->BufW, s->BufH, size, s->Fbs);
        if (s->BufW < s->Width || s->BufH < s->Height || s->BufW & 15 || s->BufW > 2048 || s->BufH > 1152 || size < s->BufW * s->BufH * 3 / 2 || size > 0x3F0000 || s->Fbs < 4)
            return STATUS_NOT_SUPPORTED;
        for (k = 0; k < s->Fbs; k++) if (!s->Fb[k].Used && !BufMake(&s->Fb[k], 3, FB_IOVA(i, k), size + 0x1000, MmCached)) return STATUS_NO_MEMORY;
        if (!Cmd(i, 0xA005, 0, 0, 0, 0x40, 0xB005) || !Cmd(i, 0xA005, 7, 9, 0, 0x40, 0xB005) || !Cmd(i, 0xA005, 9, 0, 0, 0x40, 0xB005) || !Cmd(i, 0xA005, 10, 32, 0, 0x40, 0xB005)) return STATUS_DEVICE_NOT_READY;
        if (s->Codec == 1) {
            if (!Feed(i, e->HeaderSize, 0)) return STATUS_DEVICE_NOT_READY;
            s->Busy[0] = TRUE;
        }
        RtlCopyMemory(s->Bits.Va + e->HeaderSize, save, sizeof save);
        s->Header = TRUE;
        Returned(s);
    }
    for (fb = 0; fb < s->Fbs && s->Busy[fb]; fb++) ;
    if (fb == s->Fbs) { Log("video: session %u: every picture buffer is in use\n", i); return STATUS_INSUFFICIENT_RESOURCES; }
    s->Busy[fb] = TRUE;
    if (!Feed(i, e->BitsSize, (LONG)fb)) return STATUS_DEVICE_NOT_READY;
    e->Error = Peek(s, VSI_DEC + 180);
    Faults("picture");
    t1 = KeQueryPerformanceCounter(NULL);
    e->DecodeUs = (ULONG)((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart);
    MwHwCleanRange(s->Fb[fb].Va, s->Fb[fb].Size);
    __try {
        Rows((PUCHAR)(ULONG_PTR)e->OutVa, e->Pitch, s->Fb[fb].Va, s->BufW, s->Width, s->Height, 32);
        Rows((PUCHAR)(ULONG_PTR)e->OutVa + (SIZE_T)e->Pitch * s->Height, e->Pitch, s->Fb[fb].Va + (SIZE_T)s->BufW * s->BufH, s->BufW, s->Width, uvh, 16);
    } __except (EXCEPTION_EXECUTE_HANDLER) { Returned(s); return STATUS_ACCESS_VIOLATION; }
    Returned(s);
    e->CopyUs = (ULONG)((KeQueryPerformanceCounter(NULL).QuadPart - t1.QuadPart) * 1000000 / f.QuadPart);
    return STATUS_SUCCESS;
}

static VOID Gone(HANDLE parent, HANDLE pid, BOOLEAN made)
{
    ULONG i;
    UNREFERENCED_PARAMETER(parent);
    if (made) return;
    for (i = 0; i < SESSIONS && !(g_S[i] && g_S[i]->Pid == pid); i++) ;
    if (i == SESSIONS) return;
    KeWaitForSingleObject(&g_Lock, Executive, KernelMode, FALSE, NULL);
    for (i = 0; i < SESSIONS; i++) if (g_S[i] && g_S[i]->Pid == pid) { Log("video: session %u ends with its process\n", i); Close(i); }
    KeSetEvent(&g_Lock, 0, FALSE);
}

VOID MwVideoInit(VOID)
{
    if (InterlockedExchange(&g_LockMade, 1)) return;
    KeInitializeEvent(&g_Lock, SynchronizationEvent, TRUE);
}

NTSTATUS MwVideoEscape(MW_ESC_VIDEO *e)
{
    NTSTATUS s = STATUS_INVALID_PARAMETER;
    if (!g_LockMade) return STATUS_DEVICE_NOT_READY;
    KeEnterCriticalRegion();
    KeWaitForSingleObject(&g_Lock, Executive, KernelMode, FALSE, NULL);
    if (!g_Notify) g_Notify = NT_SUCCESS(PsSetCreateProcessNotifyRoutine(Gone, FALSE));
    if (!g_Timer) g_Timer = ExAllocateTimer(NULL, NULL, EX_TIMER_HIGH_RESOLUTION);
    if (e->Cmd == MW_VIDEO_OPEN) s = g_Notify ? Open(e) : STATUS_NO_MEMORY;
    else if (e->Cmd == MW_VIDEO_DECODE) s = Decode(e);
    else if (e->Cmd == MW_VIDEO_CLOSE) {
        const ULONG i = e->Session - 1;
        if (i < SESSIONS && g_S[i] && g_S[i]->Pid == PsGetCurrentProcessId()) { Close(i); s = STATUS_SUCCESS; }
        else s = STATUS_INVALID_HANDLE;
    }
    KeSetEvent(&g_Lock, 0, FALSE);
    KeLeaveCriticalRegion();
    return s;
}

VOID MwVideoStop(VOID)
{
    ULONG i;
    if (!g_LockMade) return;
    KeWaitForSingleObject(&g_Lock, Executive, KernelMode, FALSE, NULL);
    if (g_Notify) { g_Notify = FALSE; KeSetEvent(&g_Lock, 0, FALSE); PsSetCreateProcessNotifyRoutine(Gone, TRUE); KeWaitForSingleObject(&g_Lock, Executive, KernelMode, FALSE, NULL); }
    if (g_Running) {
        for (i = 0; i < SESSIONS; i++) Close(i);
        W(P_CFG, 0x98, 1 << 17);
        for (i = 0; i < 100 && R(P_CORE, 0x70) != 7; i++) Nap(1000);
        Vde(FALSE);
        Smc(0xC200052C, 2, 1, 0); Smc(0xC200052E, 0, 0, 0);
        W(P_IOMMU, 0, 0); W(P_IOMMU, 0x2C, 3); W(P_IOMMU, 0x20, 2); Flushed();
        g_Running = FALSE; g_Dead = TRUE;
        Log("video: processor stopped\n");
    }
    if (g_Timer) { ExDeleteTimer(g_Timer, TRUE, TRUE, NULL); g_Timer = NULL; }
    KeSetEvent(&g_Lock, 0, FALSE);
}
