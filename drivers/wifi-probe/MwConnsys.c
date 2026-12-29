#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <stdarg.h>
#include "MwConnsys.h"

typedef UINT64 UINTN;
typedef INT64  INTN;
typedef char   CHAR8;
#define STATIC static
#define EFI_D_WARN  1
#define EFI_D_ERROR 2
#define BIT0  0x00000001u
#define BIT1  0x00000002u
#define BIT2  0x00000004u
#define BIT3  0x00000008u
#define BIT4  0x00000010u
#define BIT5  0x00000020u
#define BIT6  0x00000040u
#define BIT7  0x00000080u
#define BIT8  0x00000100u
#define BIT9  0x00000200u
#define BIT10 0x00000400u
#define BIT11 0x00000800u
#define BIT12 0x00001000u
#define BIT13 0x00002000u
#define BIT14 0x00004000u
#define BIT15 0x00008000u
#define BIT16 0x00010000u
#define BIT28 0x10000000u
#define BIT29 0x20000000u
#define BIT30 0x40000000u
#define BIT31 0x80000000u
#define SIZE_4KB 0x1000
#define SIZE_1MB 0x100000
#define ARRAY_SIZE(a)       (sizeof (a) / sizeof ((a)[0]))
#define MIN(a, b)           (((a) < (b)) ? (a) : (b))
#define ALIGN_VALUE(v, a)   (((v) + ((a) - 1)) & ~((a) - 1))

#define MW_PAGE_READWRITE    0x04
#define MW_PAGE_NOCACHE      0x200
#define MW_PAGE_WRITECOMBINE 0x400

typedef struct { UINT64 Pa; SIZE_T Len; BOOLEAN Ram; PUCHAR Va; } MW_WINDOW;
static MW_WINDOW g_Win[] = {
    { 0x10001000, 0x1000, FALSE },
    { 0x10005000, 0x1000, FALSE },
    { 0x11EC0000, 0x1000, FALSE },
    { 0x1C001000, 0x1000, FALSE },
    { 0x1C007000, 0x1000, FALSE },
    { 0x1C00D000, 0x1000, FALSE },
    { 0x1C804000, 0x1000, FALSE },
    { 0x1100C000, 0x1000, FALSE },
    { 0x11036000, 0x1000, FALSE },
    { 0x18000000, 0x100000, FALSE },
    { 0x7C000000, 0x500000, TRUE },
    { 0xBE000000, 0x600000, TRUE },
    { 0x230000000, 0x1000000, TRUE },
};

static PUCHAR MwVa(UINT64 pa)
{
    for (ULONG i = 0; i < ARRAYSIZE(g_Win); i++) {
        if (g_Win[i].Va != NULL && pa >= g_Win[i].Pa && pa < g_Win[i].Pa + g_Win[i].Len) {
            return g_Win[i].Va + (pa - g_Win[i].Pa);
        }
    }
    return NULL;
}

static volatile ULONG g_Dummy;
static UINT32 MmioRead32(UINT64 pa)
{
    PUCHAR va = MwVa(pa);
    return va ? READ_REGISTER_ULONG((volatile ULONG *)va) : 0xFFFFFFFF;
}
static VOID MmioWrite32(UINT64 pa, UINT32 v)
{
    PUCHAR va = MwVa(pa);
    if (va) {
        WRITE_REGISTER_ULONG((volatile ULONG *)va, v);
    }
}
static VOID MmioOr32(UINT64 pa, UINT32 v)  { MmioWrite32(pa, MmioRead32(pa) | v); }
static VOID MmioAnd32(UINT64 pa, UINT32 v) { MmioWrite32(pa, MmioRead32(pa) & v); }
#define PHYS(pa) ((VOID *)MwVa((UINT64)(pa)))

static VOID MicroSecondDelay(UINTN us)
{
    if (us >= 1000) {
        LARGE_INTEGER t;
        t.QuadPart = -(LONGLONG)us * 10;
        KeDelayExecutionThread(KernelMode, FALSE, &t);
    } else if (us) {
        KeStallExecutionProcessor((ULONG)us);
    }
}
#define CopyMem(d, s, n)  RtlCopyMemory((d), (s), (n))
#define ZeroMem(d, n)     RtlZeroMemory((d), (n))
#define CompareMem(a, b, n) (RtlCompareMemory((a), (b), (n)) == (n) ? 0 : 1)
#define WriteBackDataCacheRange(p, n)            KeMemoryBarrier()
#define InvalidateDataCacheRange(p, n)           KeMemoryBarrier()
#define WriteBackInvalidateDataCacheRange(p, n)  KeMemoryBarrier()

#define LOG_PA   0x231000000ULL
#define LOG_SIZE 0x40000
static PUCHAR g_Log;
static ULONG  g_LogLen;

VOID MwLog(int level, const char *fmt, ...)
{
    char f[256], line[512];
    size_t n = 0, len = 0;
    va_list ap;
    UNREFERENCED_PARAMETER(level);
    for (const char *p = fmt; *p && n < sizeof(f) - 1; p++) {
        f[n++] = *p;
        if (*p == '%') {
            p++;
            while (*p && n < sizeof(f) - 1 && (*p == '.' || *p == '-' || (*p >= '0' && *p <= '9'))) {
                f[n++] = *p++;
            }
            if (!*p) {
                break;
            }
            if (n < sizeof(f) - 1) {
                f[n++] = (*p == 'a') ? 's' : *p;
            }
        }
    }
    f[n] = 0;
    va_start(ap, fmt);
    if (!NT_SUCCESS(RtlStringCbVPrintfA(line, sizeof(line), f, ap))) {
        line[sizeof(line) - 1] = 0;
    }
    va_end(ap);
    if (g_Log == NULL) {
        return;
    }
    RtlStringCbLengthA(line, sizeof(line), &len);
    if (g_LogLen + len < LOG_SIZE - 16) {
        RtlCopyMemory(g_Log + 16 + g_LogLen, line, len);
        g_LogLen += (ULONG)len;
        *(volatile ULONG *)(g_Log + 8) = g_LogLen;
        KeMemoryBarrier();
    }
}
#define DEBUG(x) MwLog x

#pragma warning(push)
#pragma warning(disable: 4100 4189 4244 4267 4701 4702 4706)
#define MW_REORDER
#define MW_NOW_MS() (KeQueryInterruptTime() / 10000)
#include "..\..\uefi\Platforms\Motorola\cancunnPkg\Drivers\MwWifiDxe\ConnsysCore.c"
#pragma warning(pop)

#define FW_HDR_PA 0x230F00000ULL

static BOOLEAN g_Mapped;

NTSTATUS MwConnsysMap(void)
{
    PHYSICAL_ADDRESS pa;
    if (g_Mapped) {
        return STATUS_SUCCESS;
    }
    pa.QuadPart = (LONGLONG)LOG_PA;
    g_Log = (PUCHAR)MmMapIoSpaceEx(pa, LOG_SIZE, MW_PAGE_READWRITE | MW_PAGE_WRITECOMBINE);
    if (g_Log) {
        RtlZeroMemory(g_Log, 16);
        RtlCopyMemory(g_Log, "MWWFLOG1", 8);
        g_LogLen = 0;
    }
    for (ULONG i = 0; i < ARRAYSIZE(g_Win); i++) {
        pa.QuadPart = (LONGLONG)g_Win[i].Pa;
        g_Win[i].Va = (PUCHAR)MmMapIoSpaceEx(pa, g_Win[i].Len,
                                             MW_PAGE_READWRITE | (g_Win[i].Ram ? MW_PAGE_WRITECOMBINE : MW_PAGE_NOCACHE));
        if (g_Win[i].Va == NULL) {
            MwLog(EFI_D_ERROR, "wifi-probe: cannot map %llx (%llx bytes)\n", g_Win[i].Pa, (UINT64)g_Win[i].Len);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    g_Mapped = TRUE;
    return STATUS_SUCCESS;
}

static KGUARDED_MUTEX g_Lock;
static BOOLEAN g_LockInit;

static VOID Lock(void)
{
    if (!g_LockInit) {
        KeInitializeGuardedMutex(&g_Lock);
        g_LockInit = TRUE;
    }
    KeAcquireGuardedMutex(&g_Lock);
}

static ULONG g_LogFile;
static void ReadSettings(void)
{
    RTL_QUERY_REGISTRY_TABLE q[3];
    ULONG off = 0, file = 0;
    RtlZeroMemory(q, sizeof(q));
    q[0].Flags = q[1].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    q[0].DefaultType = q[1].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    q[0].Name = L"MwWifiOff"; q[0].EntryContext = &off;
    q[1].Name = L"MwLogFile"; q[1].EntryContext = &file;
    RtlQueryRegistryValues(RTL_REGISTRY_SERVICES, L"wifi\\Parameters", q, NULL, NULL);
    mWifiOff = off;
    g_LogFile = file;
    MwLog(EFI_D_WARN, "wifi-probe: settings: off %x, log file %u\n", off, file);
}

static void WriteLogFile(void)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\SystemRoot\\Temp\\mwwifi.log");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE f;
    PVOID copy;
    ULONG len = g_LogLen;
    if (!g_LogFile || g_Log == NULL || len == 0) {
        return;
    }
    copy = ExAllocatePool2(POOL_FLAG_NON_PAGED, len, 'fWwM');
    if (copy == NULL) {
        return;
    }
    RtlCopyMemory(copy, g_Log + 16, len);
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&f, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
        ZwWriteFile(f, NULL, NULL, NULL, &io, copy, len, NULL, NULL);
        ZwClose(f);
    }
    ExFreePoolWithTag(copy, 'fWwM');
}

static void LinkHandOver(BOOLEAN Up)
{
    static LONG starts;
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\wifi\\Link");
    UNICODE_STRING tx = RTL_CONSTANT_STRING(L"TxSeq"), rx = RTL_CONSTANT_STRING(L"RxSeq"), rdy = RTL_CONSTANT_STRING(L"Ready");
    OBJECT_ATTRIBUTES oa;
    HANDLE k;
    ULONG v, disp = 0;
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateKey(&k, KEY_ALL_ACCESS, &oa, 0, NULL, REG_OPTION_VOLATILE, &disp))) {
        return;
    }
    if (Up) {
        v = mTxSeq;
        ZwSetValueKey(k, &tx, 0, REG_DWORD, &v, sizeof(v));
        v = mRxSeq;
        ZwSetValueKey(k, &rx, 0, REG_DWORD, &v, sizeof(v));
    }
    v = Up ? (ULONG)(KeQueryInterruptTime() / 10000000) + (ULONG)InterlockedIncrement(&starts) : 0;
    ZwSetValueKey(k, &rdy, 0, REG_DWORD, &v, sizeof(v));
    ZwClose(k);
    if (!Up && disp == REG_OPENED_EXISTING_KEY) {
        LARGE_INTEGER w;
        w.QuadPart = -25000000;
        KeDelayExecutionThread(KernelMode, FALSE, &w);
    }
}

BOOLEAN MwConnsysStart(BOOLEAN ScanTestToo)
{
    PUCHAR h;
    if (!NT_SUCCESS(MwConnsysMap())) {
        return FALSE;
    }
    ReadSettings();
    h = MwVa(FW_HDR_PA);
    if (h == NULL || RtlCompareMemory(h, "MWWIFIFW", 8) != 8) {
        MwLog(EFI_D_ERROR, "wifi-probe: no preloaded firmware at %llx (boot-windows.sh loads it)\n", FW_HDR_PA);
        return FALSE;
    }
    LinkHandOver(FALSE);
    Lock();
    RtlCopyMemory(mPatchSize, h + 8, sizeof(mPatchSize));
    mKeepOn = TRUE;
    mNoScanTest = !ScanTestToo;
    MwLog(EFI_D_WARN, "wifi-probe: CONNSYS bring-up from Windows, files %x %x %x %x\n",
          mPatchSize[0], mPatchSize[1], mPatchSize[2], mPatchSize[3]);
    Probe(2);
    MwLog(EFI_D_WARN, "wifi-probe: bring-up %s\n", mWifiUp ? "done, Wi-Fi firmware running" : "FAILED");
    KeReleaseGuardedMutex(&g_Lock);
    if (mWifiUp) {
        LinkHandOver(TRUE);
    }
    if (mWifiUp && !ScanTestToo) {
        MwConnsysStartIo();
    }
    return mWifiUp;
}

static volatile LONG g_Connected;
static volatile LONG g_IoStop;
static HANDLE     g_IoThread;

typedef struct { MW_AP_CB Cb; void *Ctx; } SCAN_CTX;

static VOID ScanAdapter(VOID *Ctx, CONST UINT8 *Bssid, CONST UINT8 *Body, UINTN BodyLen, BOOLEAN Beacon, UINT8 Channel,
                        INT32 Rssi)
{
    SCAN_CTX *s = (SCAN_CTX *)Ctx;
    s->Cb(s->Ctx, Bssid, Body, (ULONG)BodyLen, Beacon, Channel, Rssi);
}

ULONG MwConnsysScan(MW_AP_CB Cb, void *Ctx)
{
    SCAN_CTX s;
    ULONG n;
    if (!mWifiUp) {
        return 0;
    }
    s.Cb = Cb;
    s.Ctx = Ctx;
    if (g_IoThread != NULL && !g_IoStop && g_Connected) {
        LARGE_INTEGER w;
        w.QuadPart = -100000;
        Lock();
        MwLog(EFI_D_WARN, "wifi-probe: scan requested (connected)\n");
        mScanNSeen = 0;
        mScanDone = FALSE;
        mScanCtx = &s;
        mScanCb = ScanAdapter;
        n = WifiScanStart();
        KeReleaseGuardedMutex(&g_Lock);
        for (ULONG t = 0; n && t < 600 && !mScanDone && g_Connected && !g_IoStop; t++) {
            KeDelayExecutionThread(KernelMode, FALSE, &w);
        }
        Lock();
        mScanCb = NULL;
        n = (ULONG)mScanNSeen;
        MwLog(EFI_D_WARN, "wifi-probe:   scan: %u access points, %s\n", n, mScanDone ? "scan done" : "no scan done event");
        KeReleaseGuardedMutex(&g_Lock);
        return n;
    }
    Lock();
    MwLog(EFI_D_WARN, "wifi-probe: scan requested\n");
    n = (ULONG)WifiScan(ScanAdapter, &s);
    KeReleaseGuardedMutex(&g_Lock);
    return n;
}

#define MW_FRAME_MAX 1600
#define MW_TXQ 256
#define MW_RXQ 1024
typedef struct { USHORT Len; UCHAR Data[MW_FRAME_MAX]; } MW_FRAME;

static MW_BSS     g_Bss;
static MW_ASSOC   g_Assoc;
static KSPIN_LOCK g_QLock;
static MW_FRAME   g_TxQ[MW_TXQ], g_RxQ[MW_RXQ];
static ULONG      g_TxHead, g_TxTail, g_RxHead, g_RxTail;
static ULONG      g_TxDrops, g_RxDrops, g_TxFrames, g_RxFrames;
static volatile UCHAR g_LastEapolPid;
static ULONG      g_TxRingFull;
static KEVENT     g_IoWake;
static PVOID      g_IoThreadObj;
static MW_NOTIFY_CB g_RxNotify, g_LinkLost;
static void      *g_RxNotifyCtx, *g_LinkLostCtx;

unsigned long MwConnsysLinkKbps(void)
{
    return MW_VHT(&g_Bss) ? 433300 : MW_HT(&g_Bss) ? 72200 : 54000;
}

BOOLEAN MwConnsysGetMac(unsigned char Mac[6])
{
    if (!mHaveMac) {
        return FALSE;
    }
    RtlCopyMemory(Mac, mOwnMac, 6);
    return TRUE;
}

void MwConnsysSetRxNotify(MW_NOTIFY_CB Cb, void *Ctx)
{
    MwLog(EFI_D_WARN, "wifi-probe: RX queue %s\n", Cb ? "started" : "stopped");
    g_RxNotify = NULL;
    g_RxNotifyCtx = Ctx;
    g_RxNotify = Cb;
}

void MwConnsysSetLinkLost(MW_NOTIFY_CB Cb, void *Ctx)
{
    g_LinkLost = NULL;
    g_LinkLostCtx = Ctx;
    g_LinkLost = Cb;
}

static void RsnLog(const char *What, const UCHAR *P, ULONG Len);

static void EapolTrace(const char *Where, const UCHAR *Eth, ULONG Len)
{
    static ULONG rsnLogged;
    if (Len >= 113 && Eth[12] == 0x88 && Eth[13] == 0x8E && Where[0] == 'f' && rsnLogged < 2) {
        ULONG kd = ((ULONG)Eth[111] << 8) | Eth[112];
        rsnLogged++;
        RsnLog("in WPA2 message 2 from Windows", Eth + 113, MIN(kd, Len - 113));
        if (g_Assoc.ReqLen > 28) {
            RsnLog("in our association request", g_Assoc.Req + 28, (ULONG)g_Assoc.ReqLen - 28);
        }
    }
    if (Len >= 14 + 7 && Eth[12] == 0x88 && Eth[13] == 0x8E) {
        MwLog(EFI_D_WARN, "wifi-probe: [%u ms] EAPOL %s len %u type %u key info %02x%02x, DA %s\n",
              (ULONG)(KeQueryInterruptTime() / 10000), Where, Len, Eth[15],
              Len >= 21 ? Eth[19] : 0, Len >= 21 ? Eth[20] : 0,
              RtlCompareMemory(Eth, mOwnMac, 6) == 6 ? "= own" : (RtlCompareMemory(Eth, g_Bss.Bssid, 6) == 6 ? "= AP" : "other"));
    }
}

static void RsnLog(const char *What, const UCHAR *P, ULONG Len)
{
    char hex[3 * 40 + 1];
    ULONG n = 0;
    for (ULONG i = 0; i + 2 <= Len; i += 2 + P[i + 1]) {
        if (P[i] == 0x30 && i + 2 + P[i + 1] <= Len) {
            for (ULONG k = 0; k < (ULONG)P[i + 1] + 2 && k < 40; k++) {
                RtlStringCbPrintfA(hex + 3 * k, sizeof(hex) - 3 * k, "%02x ", P[i + k]);
                n = k + 1;
            }
            hex[3 * n] = 0;
            MwLog(EFI_D_WARN, "wifi-probe: RSN %s: %s\n", What, hex);
            return;
        }
    }
    MwLog(EFI_D_WARN, "wifi-probe: RSN %s: none\n", What);
}

void MwConnsysCounters(unsigned long *Tx, unsigned long *Rx)
{
    *Tx = g_TxFrames;
    *Rx = g_RxFrames;
}

static ULONG g_RxTooLong;

static VOID RxPush(VOID *Ctx, CONST UINT8 *Eth, UINTN Len)
{
    KIRQL irql;
    UNREFERENCED_PARAMETER(Ctx);
    if (g_Connected && Len > MW_FRAME_MAX) {
        g_RxTooLong++;
    }
    if (!g_Connected || Len > MW_FRAME_MAX) {
        EapolTrace("rx, dropped (not connected yet)", Eth, (ULONG)Len);
        return;
    }
    EapolTrace(g_RxNotify ? "rx (queued)" : "rx (queued, no RX queue yet)", Eth, (ULONG)Len);
    g_RxFrames++;
    KeAcquireSpinLock(&g_QLock, &irql);
    if (g_RxHead - g_RxTail < MW_RXQ) {
        MW_FRAME *f = &g_RxQ[g_RxHead % MW_RXQ];
        f->Len = (USHORT)Len;
        RtlCopyMemory(f->Data, Eth, Len);
        g_RxHead++;
    } else {
        g_RxDrops++;
    }
    KeReleaseSpinLock(&g_QLock, irql);
}

BOOLEAN MwConnsysRxWaiting(void)
{
    KIRQL irql;
    BOOLEAN waiting;
    KeAcquireSpinLock(&g_QLock, &irql);
    waiting = g_RxHead != g_RxTail;
    KeReleaseSpinLock(&g_QLock, irql);
    return waiting;
}

ULONG MwConnsysRxPop(unsigned char *Buf, ULONG Cap)
{
    KIRQL irql;
    ULONG n = 0;
    KeAcquireSpinLock(&g_QLock, &irql);
    if (g_RxHead != g_RxTail) {
        MW_FRAME *f = &g_RxQ[g_RxTail % MW_RXQ];
        if (f->Len <= Cap) {
            RtlCopyMemory(Buf, f->Data, f->Len);
            n = f->Len;
        } else {
            MwLog(EFI_D_WARN, "wifi-probe: RX frame %u bytes > fragment %u, dropped\n", f->Len, Cap);
        }
        g_RxTail++;
    }
    KeReleaseSpinLock(&g_QLock, irql);
    if (n != 0) {
        EapolTrace("to Windows", Buf, n);
    }
    return n;
}

BOOLEAN MwConnsysTx(const unsigned char *Eth, ULONG Len)
{
    KIRQL irql;
    BOOLEAN ok = FALSE;
    if (!g_Connected || Len < 14 || Len > MW_FRAME_MAX) {
        EapolTrace("from Windows, dropped (not connected)", Eth, Len);
        return FALSE;
    }
    EapolTrace("from Windows", Eth, Len);
    KeAcquireSpinLock(&g_QLock, &irql);
    if (g_TxHead - g_TxTail < MW_TXQ) {
        MW_FRAME *f = &g_TxQ[g_TxHead % MW_TXQ];
        f->Len = (USHORT)Len;
        RtlCopyMemory(f->Data, Eth, Len);
        g_TxHead++;
        ok = TRUE;
    } else {
        g_TxDrops++;
    }
    KeReleaseSpinLock(&g_QLock, irql);
    KeSetEvent(&g_IoWake, IO_NO_INCREMENT, FALSE);
    return ok;
}

static VOID IoThread(PVOID Ctx)
{
    static UCHAR frame[MW_FRAME_MAX];
    LARGE_INTEGER wait;
    UNREFERENCED_PARAMETER(Ctx);
    ExSetTimerResolution(10000, TRUE);
    wait.QuadPart = -20000;
    MwLog(EFI_D_WARN, "wifi-probe: IO thread running\n");
    mTxNoWait = TRUE;
    while (!g_IoStop) {
        BOOLEAN lost = FALSE;
        ULONG tx = 0, rxBefore = g_RxHead;
        UINTN n;
        Lock();
        for (;;) {
            KIRQL irql;
            USHORT len = 0;
            if (g_Connected && !TxDataRoom()) {
                static ULONG64 lastFull;
                ULONG64 t = KeQueryInterruptTime() / 10000;
                g_TxRingFull++;
                if (t - lastFull >= 1000) {
                    lastFull = t;
                    MwLog(EFI_D_WARN, "wifi-probe: [%u ms] TX ring 0 full (cidx %u didx %u)\n", (ULONG)t, mTxIdx[0],
                          R(WF(0x430c)));
                }
                break;
            }
            KeAcquireSpinLock(&g_QLock, &irql);
            if (g_TxHead != g_TxTail) {
                MW_FRAME *f = &g_TxQ[g_TxTail % MW_TXQ];
                len = f->Len;
                RtlCopyMemory(frame, f->Data, len);
                g_TxTail++;
            }
            KeReleaseSpinLock(&g_QLock, irql);
            if (len == 0) {
                break;
            }
            if (g_Connected) {
                static UCHAR pid = 0x10;
                BOOLEAN eapol = frame[12] == 0x88 && frame[13] == 0x8E;
                EapolTrace("tx", frame, len);
                TxData(frame, len, eapol ? pid : 0);
                if (eapol) {
                    g_LastEapolPid = pid;
                    if (++pid == 0) {
                        pid = 0x10;
                    }
                }
                g_TxFrames++;
                tx++;
            }
        }
        n = RxPoll(g_Connected ? g_Bss.Bssid : NULL, RxPush, NULL, &lost);
        KeReleaseGuardedMutex(&g_Lock);
        if (lost && InterlockedExchange(&g_Connected, 0)) {
            MwLog(EFI_D_WARN, "wifi-probe: link lost\n");
            if (g_LinkLost) {
                g_LinkLost(g_LinkLostCtx);
            }
        }
        if (g_RxHead != rxBefore && g_RxNotify) {
            g_RxNotify(g_RxNotifyCtx);
        }
        if (g_Connected) {
            static ULONG64 last;
            static ULONG lastRx = ~0u, lastTx = ~0u;
            ULONG64 now = KeQueryInterruptTime() / 10000;
            static ULONG64 lastQuery;
            static ULONG queryRx;
            if (now - lastQuery >= 2000 && g_RxFrames - queryRx > 200) {
                lastQuery = now;
                queryRx = g_RxFrames;
                Lock();
                LinkQuery(g_Bss.Bssid);
                KeReleaseGuardedMutex(&g_Lock);
            }
            if (now - last >= 1000 && (g_RxFrames != lastRx || g_TxFrames != lastTx)) {
                last = now;
                lastRx = g_RxFrames;
                lastTx = g_TxFrames;
                MwLog(EFI_D_WARN, "wifi-probe: [%u ms] data frames rx %u tx %u, drops rx %u tx %u, ring full %u, "
                      "ring 0 types %u/%u/%u/%u/%u/%u/%u/%u, ring 1 %u/%u/%u/%u/%u/%u/%u/%u\n", (ULONG)now, g_RxFrames,
                      g_TxFrames, g_RxDrops, g_TxDrops, g_TxRingFull,
                      mRxTypes[0][0], mRxTypes[0][1], mRxTypes[0][2], mRxTypes[0][3], mRxTypes[0][4], mRxTypes[0][5],
                      mRxTypes[0][6], mRxTypes[0][7], mRxTypes[1][0], mRxTypes[1][1], mRxTypes[1][2], mRxTypes[1][3],
                      mRxTypes[1][4], mRxTypes[1][5], mRxTypes[1][6], mRxTypes[1][7]);
                MwLog(EFI_D_WARN, "wifi-probe:   rx too long %u, big %u, odd %u, A-MSDU %u; sequence gaps %u, back %u, unknown %u\n",
                      g_RxTooLong, mRxBig, mRxOdd, mRxAmsdu, mRxSeqGap, mRxSeqBack, mRxSeqNone);
                MwLog(EFI_D_WARN, "wifi-probe:   order: waited %u, late %u, given up %u, copies %u; frames with the firmware %u, odd reports %u\n",
                      mRoHeld, mRoLate, mRoSkip, mRoDup, TOKEN_N - mTokFreeN, mTokOdd);
            }
        }
        if (n == 0 && tx == 0) {
            KeWaitForSingleObject(&g_IoWake, Executive, KernelMode, FALSE, &wait);
        }
    }
    ExSetTimerResolution(0, FALSE);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

BOOLEAN MwConnsysStartIo(void)
{
    OBJECT_ATTRIBUTES oa;
    if (g_IoThread != NULL) {
        return TRUE;
    }
    KeInitializeSpinLock(&g_QLock);
    KeInitializeEvent(&g_IoWake, SynchronizationEvent, FALSE);
    g_IoStop = 0;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(PsCreateSystemThread(&g_IoThread, THREAD_ALL_ACCESS, &oa, NULL, NULL, IoThread, NULL))) {
        g_IoThread = NULL;
        return FALSE;
    }
    ObReferenceObjectByHandle(g_IoThread, THREAD_ALL_ACCESS, NULL, KernelMode, &g_IoThreadObj, NULL);
    return TRUE;
}

void MwConnsysStopIo(void)
{
    if (g_IoThread == NULL) {
        return;
    }
    InterlockedExchange(&g_IoStop, 1);
    KeSetEvent(&g_IoWake, IO_NO_INCREMENT, FALSE);
    if (g_IoThreadObj != NULL) {
        KeWaitForSingleObject(g_IoThreadObj, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_IoThreadObj);
        g_IoThreadObj = NULL;
    }
    ZwClose(g_IoThread);
    g_IoThread = NULL;
    WriteLogFile();
}

int MwConnsysConnect(const unsigned char *Bssid, const unsigned char *Body, unsigned long BodyLen, unsigned char Channel,
                     MW_CONNECT_RESULT *Out)
{
    BOOLEAN ok;
    RtlZeroMemory(Out, sizeof(*Out));
    if (!mWifiUp || BodyLen < 12) {
        return FALSE;
    }
    Lock();
    if (g_Connected) {
        InterlockedExchange(&g_Connected, 0);
        WifiDisconnect(g_Bss.Bssid);
    }
    BssFromBeacon(&g_Bss, Bssid, Body, BodyLen, Channel);
    ok = WifiConnect(&g_Bss, &g_Assoc);
    if (ok) {
        KIRQL irql;
        KeAcquireSpinLock(&g_QLock, &irql);
        g_TxHead = g_TxTail = g_RxHead = g_RxTail = 0;
        KeReleaseSpinLock(&g_QLock, irql);
        mRxTrace = 20;
        RoReset();
        InterlockedExchange(&g_Connected, 1);
    }
    KeReleaseGuardedMutex(&g_Lock);
    Out->Status = g_Assoc.Status;
    Out->Aid = g_Assoc.Aid;
    Out->Band = g_Bss.Band;
    Out->Rsn = g_Bss.RsnLen != 0;
    Out->Pairwise = g_Bss.RsnLen ? g_Bss.Rsn[13] : 0;
    Out->Group = g_Bss.RsnLen ? g_Bss.Rsn[7] : 0;
    Out->Akm = g_Bss.RsnLen ? g_Bss.Rsn[19] : 0;
    if (g_Assoc.ReqLen > 24) {
        Out->ReqLen = (ULONG)g_Assoc.ReqLen - 24;
        RtlCopyMemory(Out->Req, g_Assoc.Req + 24, Out->ReqLen);
    }
    if (g_Assoc.RespLen > 24) {
        Out->RespLen = (ULONG)MIN(g_Assoc.RespLen - 24, sizeof(Out->Resp));
        RtlCopyMemory(Out->Resp, g_Assoc.Resp + 24, Out->RespLen);
    }
    MwLog(EFI_D_WARN, "wifi-probe: [%u ms] connect %s (status %u, AID %u)\n", (ULONG)(KeQueryInterruptTime() / 10000),
          ok ? "ok" : "failed", Out->Status, Out->Aid);
    return ok;
}

void MwConnsysDisconnect(void)
{
    Lock();
    if (InterlockedExchange(&g_Connected, 0)) {
        WifiDisconnect(g_Bss.Bssid);
    }
    KeReleaseGuardedMutex(&g_Lock);
}

void MwConnsysSetKey(int Pairwise, unsigned char KeyId, unsigned char Alg, const unsigned char *Key, unsigned char KeyLen,
                     const unsigned char *Rsc)
{
    if (Pairwise) {
        LARGE_INTEGER ms;
        ms.QuadPart = -10000;
        for (int i = 0; i < 200; i++) {
            BOOLEAN queued;
            KIRQL irql;
            KeAcquireSpinLock(&g_QLock, &irql);
            queued = g_TxHead != g_TxTail;
            KeReleaseSpinLock(&g_QLock, irql);
            if (!queued && (g_LastEapolPid == 0 || mTxStatusPid == g_LastEapolPid)) {
                break;
            }
            KeDelayExecutionThread(KernelMode, FALSE, &ms);
        }
    }
    Lock();
    WifiSetKey(g_Bss.Bssid, (BOOLEAN)Pairwise, KeyId, Alg, Key, KeyLen, Rsc);
    KeReleaseGuardedMutex(&g_Lock);
}

static const UCHAR kSnap[6] = { 0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00 };

ULONG MwConnsysRxPop80211(unsigned char *Buf, ULONG Cap)
{
    static UCHAR eth[MW_FRAME_MAX];
    ULONG n = MwConnsysRxPop(eth, sizeof(eth));
    ULONG out;
    if (n < 14) {
        return 0;
    }
    out = 24 + 8 + (n - 14);
    if (out > Cap) {
        MwLog(EFI_D_WARN, "wifi-probe: RX frame %u bytes > fragment %u, dropped\n", out, Cap);
        return 0;
    }
    RtlZeroMemory(Buf, 24);
    Buf[0] = 0x08;
    Buf[1] = 0x02;
    RtlCopyMemory(Buf + 4, eth, 6);
    RtlCopyMemory(Buf + 10, g_Bss.Bssid, 6);
    RtlCopyMemory(Buf + 16, eth + 6, 6);
    RtlCopyMemory(Buf + 24, kSnap, 6);
    RtlCopyMemory(Buf + 30, eth + 12, n - 12);
    return out;
}

BOOLEAN MwConnsysTx80211(const unsigned char *F, ULONG Len)
{
    static UCHAR eth[MW_FRAME_MAX];
    static ULONG traced;
    ULONG hdr, p;
    if (Len < 24 + 8) {
        return FALSE;
    }
    if ((F[0] & 0x0C) != 0x08) {
        if (traced < 10) {
            traced++;
            MwLog(EFI_D_WARN, "wifi-probe: TX from Windows: non-data 802.11 frame fc %02x%02x len %u, dropped\n", F[0], F[1], Len);
        }
        return FALSE;
    }
    hdr = 24 + ((F[0] & 0x80) ? 2 : 0) + (((F[1] & 0x03) == 0x03) ? 6 : 0) + (((F[0] & 0x80) && (F[1] & 0x80)) ? 4 : 0);
    p = hdr;
    if (p + 8 > Len || F[p] != 0xAA || F[p + 1] != 0xAA || F[p + 2] != 0x03) {
        if (traced < 10) {
            traced++;
            MwLog(EFI_D_WARN, "wifi-probe: TX from Windows: data frame without SNAP (fc %02x%02x len %u), dropped\n", F[0], F[1], Len);
        }
        return FALSE;
    }
    if (Len - p - 6 + 12 > sizeof(eth)) {
        return FALSE;
    }
    RtlCopyMemory(eth, ((F[1] & 0x03) == 0x01) ? F + 16 : F + 4, 6);
    RtlCopyMemory(eth + 6, ((F[1] & 0x03) == 0x01) ? F + 10 : F + 10, 6);
    RtlCopyMemory(eth + 12, F + p + 6, Len - p - 6);
    return MwConnsysTx(eth, Len - p - 6 + 12);
}
