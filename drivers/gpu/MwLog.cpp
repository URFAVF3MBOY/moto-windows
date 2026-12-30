// SPDX-License-Identifier: MIT
#include <ntddk.h>
#include <stdarg.h>
#include "MwLog.h"

#define LOG_PA   0x233000000ULL
#define LOG_SIZE 0x40000

static PUCHAR     g_Log;
static ULONG      g_LogLen;
static KSPIN_LOCK g_LogLock;
static ULONG64    g_LogTotal;

#define LOG_TEXT (LOG_SIZE - 16 - 64 - 1)
static void LogPut(char c)
{
    if (!g_Log) return;
    if (g_LogLen >= LOG_TEXT) { g_LogLen = 0; *(volatile ULONG *)(g_Log + 12) = 1; }
    g_Log[16 + g_LogLen++] = (UCHAR)c;
    g_LogTotal++;
    *(volatile ULONG *)(g_Log + 8) = g_LogLen;
}

static void LogNum(ULONG64 v, ULONG base, int width)
{
    char b[24];
    int n = 0;
    do { b[n++] = "0123456789abcdef"[v % base]; v /= base; } while (v && n < 24);
    while (n < width && n < 24) b[n++] = '0';
    while (n) LogPut(b[--n]);
}

extern "C" void MwLogInit(void)
{
    PHYSICAL_ADDRESS p;
    if (g_Log) return;
    KeInitializeSpinLock(&g_LogLock);
    p.QuadPart = (LONGLONG)LOG_PA;
    g_Log = (PUCHAR)MmMapIoSpaceEx(p, LOG_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (!g_Log) return;
    if (RtlCompareMemory(g_Log, "MWGPLOG1", 8) != 8) {
        RtlCopyMemory(g_Log, "MWGPLOG1", 8);
        *(volatile ULONG *)(g_Log + 8) = 0;
        *(volatile ULONG *)(g_Log + 12) = 0;
    }
    g_LogLen = *(volatile ULONG *)(g_Log + 8);
    if (g_LogLen > LOG_TEXT) g_LogLen = 0;
}

static bool TryPut(ULONG value, ULONG state, ULONG slot = 0)
{
    if (!g_Log) return false;
    volatile ULONG *t = (volatile ULONG *)(g_Log + LOG_SIZE - 32 - slot * 16);
    t[1] = value; t[2] = state; t[3] = ~(value ^ state); t[0] = 'YRTM';
    KeMemoryBarrier();
    return true;
}
static bool TryStart(ULONG value, ULONG slot)
{
    if (!g_Log) return false;
    volatile ULONG *t = (volatile ULONG *)(g_Log + LOG_SIZE - 32 - slot * 16);
    ULONG failed = 0;
    if (t[0] == 'YRTM' && t[1] == value && t[3] == ~(t[1] ^ t[2])) {
        const ULONG state = t[2] & 0xff;
        failed = t[2] >> 8;
        if (state == 1) TryPut(value, 3 | (failed + 1) << 8, slot);
        if (state == 1 || state == 3) return false;
        if (state == 2) failed = 0;
    }
    return TryPut(value, 1 | failed << 8, slot);
}
extern "C" void MwTryAgain(void)
{
    if (!g_Log) return;
    for (ULONG slot = 0; slot < 3; slot++) {
        volatile ULONG *t = (volatile ULONG *)(g_Log + LOG_SIZE - 32 - slot * 16);
        if (t[0] != 'YRTM' || t[3] != ~(t[1] ^ t[2]) || (t[2] & 0xff) != 3 || t[2] >> 8 >= 3) continue;
        TryPut(t[1], 4 | (t[2] & ~0xffu), slot);
        MwLog("gpu: setting %u was off at this start (%u failed): the next start tries it again\n", slot, t[2] >> 8);
    }
}
extern "C" bool MwTryStart(ULONG value) { return TryStart(value, 0); }
extern "C" bool MwTryStartVram(ULONG value) { return TryStart(value, 1); }
extern "C" void MwTryWorksVram(ULONG value) { TryPut(value, 2, 1); }
extern "C" bool MwTryStartFlip(ULONG value) { return TryStart(value, 2); }
extern "C" void MwTryWorksFlip(ULONG value) { TryPut(value, 2, 2); }
extern "C" void MwTryWorks(ULONG value) { TryPut(value, 2); }

extern "C" void MwLog(const char *fmt, ...)
{
    va_list ap;
    KIRQL irql;
    if (!g_Log) return;
    BOOLEAN locked = KeGetCurrentIrql() <= DISPATCH_LEVEL;
    if (locked) KeAcquireSpinLock(&g_LogLock, &irql);
    va_start(ap, fmt);
    for (; *fmt; fmt++) {
        int width = 0, ll = 0;
        if (*fmt != '%') { LogPut(*fmt); continue; }
        fmt++;
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        while (*fmt == 'l') { ll = 1; fmt++; }
        switch (*fmt) {
        case 'x': case 'X': LogNum(ll ? va_arg(ap, ULONG64) : va_arg(ap, ULONG), 16, width); break;
        case 'u': LogNum(ll ? va_arg(ap, ULONG64) : va_arg(ap, ULONG), 10, width); break;
        case 'd': { LONG v = va_arg(ap, LONG); if (v < 0) { LogPut('-'); v = -v; } LogNum((ULONG)v, 10, width); break; }
        case 'p': LogNum((ULONG64)va_arg(ap, void *), 16, 16); break;
        case 's': case 'a': { const char *s = va_arg(ap, const char *); while (s && *s) LogPut(*s++); break; }
        default:  LogPut(*fmt); break;
        }
    }
    va_end(ap);
    if (locked) KeReleaseSpinLock(&g_LogLock, irql);
}

extern "C" ULONG MwLogRead(PUCHAR dst, ULONG size, ULONG *pos, ULONG *wrapped, ULONG64 *total)
{
    KIRQL irql;
    if (!g_Log || size < LOG_TEXT) return 0;
    KeAcquireSpinLock(&g_LogLock, &irql);
    ULONG i = 0;
    for (; i + 8 <= LOG_TEXT; i += 8) *(UNALIGNED ULONG64 *)(dst + i) = *(volatile ULONG64 *)(g_Log + 16 + i);
    for (; i < LOG_TEXT; i++) dst[i] = *(volatile UCHAR *)(g_Log + 16 + i);
    *pos = g_LogLen;
    *wrapped = *(volatile ULONG *)(g_Log + 12);
    *total = g_LogTotal;
    KeReleaseSpinLock(&g_LogLock, irql);
    return LOG_TEXT;
}

typedef struct {
    HANDLE Section; PVOID MappedBase; PVOID ImageBase; ULONG ImageSize; ULONG Flags;
    USHORT LoadOrderIndex, InitOrderIndex, LoadCount, OffsetToFileName; UCHAR FullPathName[256];
} MW_MODULE;
typedef struct { ULONG NumberOfModules; MW_MODULE Modules[1]; } MW_MODULES;
extern "C" NTSTATUS NTAPI ZwQuerySystemInformation(ULONG, PVOID, ULONG, PULONG);
extern "C" NTSYSAPI USHORT NTAPI RtlCaptureStackBackTrace(ULONG, ULONG, PVOID *, PULONG);

extern "C" void *_AddressOfReturnAddress(void);
#pragma intrinsic(_AddressOfReturnAddress)

static KBUGCHECK_CALLBACK_RECORD g_BugRec;
static ULONG_PTR *g_BugData;
static struct { ULONG_PTR Base; ULONG Size; char Name[16]; } g_Mod[8];

static VOID MwBugCheck(PVOID Buffer, ULONG Length)
{
    PVOID frames[40];
    USHORT n, i;
    UNREFERENCED_PARAMETER(Buffer); UNREFERENCED_PARAMETER(Length);
    if (g_BugData)
        MwLog("gpu: BUGCHECK %llx (%llx, %llx, %llx, %llx)\n", (ULONG64)g_BugData[0], (ULONG64)g_BugData[1],
              (ULONG64)g_BugData[2], (ULONG64)g_BugData[3], (ULONG64)g_BugData[4]);
    else
        MwLog("gpu: BUGCHECK\n");
    if (g_BugData && (g_BugData[0] == 0x3B || g_BugData[0] == 0x7E || g_BugData[0] == 0x1E)) {
        for (int k = 1; k <= 3; k++) {
            PUCHAR p = (PUCHAR)g_BugData[k];
            if (!MmIsAddressValid(p) || !MmIsAddressValid(p + 0x110)) continue;
            MwLog("gpu:   P%d as exception record: code %x address %p info %p %p\n", k, *(ULONG *)p,
                  *(PVOID *)(p + 0x10), *(PVOID *)(p + 0x20), *(PVOID *)(p + 0x28));
            MwLog("gpu:   P%d as context: pc %p lr %p sp %p fp %p x0 %p x1 %p x2 %p x8 %p\n", k,
                  *(PVOID *)(p + 0x108), *(PVOID *)(p + 0xf8), *(PVOID *)(p + 0x100), *(PVOID *)(p + 0xf0),
                  *(PVOID *)(p + 0x8), *(PVOID *)(p + 0x10), *(PVOID *)(p + 0x18), *(PVOID *)(p + 0x48));
        }
    }
    n = RtlCaptureStackBackTrace(0, 40, frames, NULL);
    for (i = 0; i < n; i++) MwLog("gpu:   frame %u %p\n", i, frames[i]);
    {
        ULONG_PTR lo, hi;
        IoGetStackLimits(&lo, &hi);
        n = 0;
        for (ULONG_PTR a = (ULONG_PTR)_AddressOfReturnAddress() & ~(ULONG_PTR)7; a >= lo && a + 8 <= hi && n < 220; a += 8) {
            if (!MmIsAddressValid((PVOID)a)) break;
            ULONG_PTR v = *(ULONG_PTR *)a;
            for (int k = 0; k < 8; k++)
                if (g_Mod[k].Base && v >= g_Mod[k].Base + 0x1000 && v < g_Mod[k].Base + g_Mod[k].Size && !(v & 3)) {
                    MwLog("gpu:   stack %p %s+%x\n", (PVOID)a, g_Mod[k].Name, (ULONG)(v - g_Mod[k].Base));
                    n++;
                    break;
                }
        }
    }
}

extern "C" void MwLogModules(void)
{
    ULONG len = 0;
    ZwQuerySystemInformation(11 , &len, 0, &len);
    if (!len) return;
    MW_MODULES *m = (MW_MODULES *)ExAllocatePool2(POOL_FLAG_PAGED, len, 'gLwM');
    if (!m) return;
    if (NT_SUCCESS(ZwQuerySystemInformation(11, m, len, &len))) {
        ULONG g = 0;
        for (ULONG i = 0; i < m->NumberOfModules; i++) {
            const char *f = (const char *)m->Modules[i].FullPathName + m->Modules[i].OffsetToFileName;
            if (!_stricmp(f, "dxgkrnl.sys") || !_stricmp(f, "dxgmms2.sys") || !_stricmp(f, "gpu.sys") ||
                !_stricmp(f, "ntoskrnl.exe") || !_stricmp(f, "win32kbase.sys") || !_stricmp(f, "cdd.dll"))
            {
                MwLog("gpu: module %s at %p size %x\n", f, m->Modules[i].ImageBase, m->Modules[i].ImageSize);
                if (g < 8) {
                    g_Mod[g].Size = m->Modules[i].ImageSize;
                    ULONG c = 0;
                    for (; c < 15 && f[c]; c++) g_Mod[g].Name[c] = f[c];
                    g_Mod[g].Name[c] = 0;
                    g_Mod[g++].Base = (ULONG_PTR)m->Modules[i].ImageBase;
                }
            }
        }
    }
    ExFreePoolWithTag(m, 'gLwM');
}

extern "C" void MwBugCheckInit(void)
{
    UNICODE_STRING name;
    ULONG len = 0;
    RtlInitUnicodeString(&name, L"KiBugCheckData");
    g_BugData = (ULONG_PTR *)MmGetSystemRoutineAddress(&name);
    KeInitializeCallbackRecord(&g_BugRec);
    KeRegisterBugCheckCallback(&g_BugRec, MwBugCheck, NULL, 0, (PUCHAR)"gpu");
    UNREFERENCED_PARAMETER(len);
    MwLogModules();
}

extern "C" void MwLogStack(const char *tag)
{
    ULONG_PTR lo, hi;
    IoGetStackLimits(&lo, &hi);
    ULONG_PTR fp = (ULONG_PTR)__getReg(29);
    for (unsigned i = 0; i < 24 && fp >= lo && fp + 16 <= hi && !(fp & 7); i++) {
        ULONG_PTR *rec = (ULONG_PTR *)fp;
        MwLog("gpu: stack %s %u %p\n", tag, i, (PVOID)rec[1]);
        if (rec[0] <= fp) break;
        fp = rec[0];
    }
}
