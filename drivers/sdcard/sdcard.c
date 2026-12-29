/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <miniport.h>
#include <storport.h>
#include <basetsd.h>
#include <stdarg.h>
#include <string.h>

__declspec(dllimport) PVOID MmMapIoSpaceEx(LARGE_INTEGER PhysicalAddress, SIZE_T NumberOfBytes, ULONG Protect);
__declspec(dllimport) PHYSICAL_ADDRESS MmGetPhysicalAddress(PVOID BaseAddress);
typedef struct { ULONG64 Opaque[4]; } MW_EVENT;
__declspec(dllimport) VOID     KeInitializeEvent(MW_EVENT *Event, int Type, BOOLEAN State);
__declspec(dllimport) LONG     KeSetEvent(MW_EVENT *Event, LONG Increment, BOOLEAN Wait);
__declspec(dllimport) VOID     KeClearEvent(MW_EVENT *Event);
__declspec(dllimport) LONG     KeWaitForSingleObject(PVOID Object, int Reason, char Mode, BOOLEAN Alertable, LARGE_INTEGER *Timeout);
typedef VOID MW_TIMER_CB(PVOID Timer, PVOID Context);
__declspec(dllimport) PVOID    ExAllocateTimer(MW_TIMER_CB *Callback, PVOID Context, ULONG Attributes);
__declspec(dllimport) BOOLEAN  ExSetTimer(PVOID Timer, LONGLONG Due, LONGLONG Period, PVOID Parameters);
#define MW_TIMER_HIGH_RESOLUTION 4
#define MW_PAGE_READWRITE  0x04
#define MW_PAGE_NOCACHE    0x200

#define MW_COUNT(a)    (sizeof (a) / sizeof ((a)[0]))
#define ST_GOOD        0x00
#define ST_CHECK_COND  0x02
#define SK_NOT_READY   0x02
#define SK_MEDIUM      0x03
#define SK_ILLEGAL     0x05
#define SK_PROTECT     0x07
#define ASC_WRITE_ERROR 0x0C
#define ASC_UNRECOVERED_READ 0x11
#define ASC_INVALID_OP 0x20
#define ASC_LBA_RANGE  0x21
#define ASC_INVALID_FIELD 0x24
#define ASC_WRITE_PROTECT 0x27
#define ASC_NO_MEDIUM  0x3A
#define MAX_XFER       (512 * 1024)
#define IO_LOG_MAX     64

#define LOG_PA         0x232000000ULL
#define LOG_SIZE       0x10000
static PUCHAR g_Log;
static ULONG  g_LogLen;

static VOID LogPut(char c)
{
    if (g_Log && g_LogLen < LOG_SIZE - 16 - 64 - 1) {
        g_Log[16 + g_LogLen++] = (UCHAR)c;
        *(volatile ULONG *)(g_Log + 8) = g_LogLen;
    }
}

static VOID LogNum(ULONG64 v, ULONG base, int width)
{
    char tmp[24];
    int  n = 0;
    do { ULONG d = (ULONG)(v % base); tmp[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10); v /= base; } while (v && n < 24);
    while (n < width && n < 24) tmp[n++] = '0';
    while (n) LogPut(tmp[--n]);
}

static VOID Log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    for (; *fmt; fmt++) {
        int width = 0, ll = 0;
        if (*fmt != '%') { LogPut(*fmt); continue; }
        fmt++;
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        while (*fmt == 'l') { ll = 1; fmt++; }
        switch (*fmt) {
        case 'x': LogNum(ll ? va_arg(ap, ULONG64) : va_arg(ap, ULONG), 16, width); break;
        case 'u': LogNum(ll ? va_arg(ap, ULONG64) : va_arg(ap, ULONG), 10, width); break;
        case 'd': { LONG v = va_arg(ap, LONG); if (v < 0) { LogPut('-'); v = -v; } LogNum((ULONG)v, 10, width); break; }
        case 's': { const char *s = va_arg(ap, const char *); while (s && *s) LogPut(*s++); break; }
        default:  LogPut(*fmt); break;
        }
    }
    va_end(ap);
}

static PVOID MapPa(ULONG64 pa, SIZE_T len)
{
    LARGE_INTEGER p;
    p.QuadPart = (LONGLONG)pa;
    return MmMapIoSpaceEx(p, len, MW_PAGE_READWRITE | MW_PAGE_NOCACHE);
}

static VOID LogInit(VOID)
{
    if (g_Log) return;
    g_Log = (PUCHAR)MapPa(LOG_PA, LOG_SIZE);
    if (g_Log) {
        ULONG i;
        for (i = 0; i < 16; i++) g_Log[i] = 0;
        memcpy(g_Log, "MWSDLOG1", 8);
        g_LogLen = 0;
        for (i = 0; i < 64; i++) g_Log[LOG_SIZE - 64 + i] = 0;
        memcpy(g_Log + LOG_SIZE - 64, "MWSDCNT1", 8);
    }
}

#define CNT(i) (((volatile ULONG64 *)(g_Log + LOG_SIZE - 64))[1 + (i)])

typedef struct { ULONG64 Pa; ULONG Len; PUCHAR Va; } MW_WINDOW;
static MW_WINDOW g_Win[] = {
    { 0x11240000, 0x1000, NULL },
    { 0x11C00000, 0x1000, NULL },
    { 0x10000000, 0x1000, NULL },
    { 0x11036000, 0x1000, NULL },
    { 0x10005000, 0x1000, NULL },
};

static volatile ULONG *SdReg(UINT64 pa)
{
    ULONG i;
    for (i = 0; i < MW_COUNT(g_Win); i++) {
        if (pa >= g_Win[i].Pa && pa < g_Win[i].Pa + g_Win[i].Len && g_Win[i].Va) {
            return (volatile ULONG *)(g_Win[i].Va + (pa - g_Win[i].Pa));
        }
    }
    Log("sdcard: no mapping for %llx\n", pa);
    return NULL;
}

static UINT32 SdRd32(UINT64 pa)            { volatile ULONG *r = SdReg(pa); return r ? *r : 0; }
static VOID   SdWr32(UINT64 pa, UINT32 v)  { volatile ULONG *r = SdReg(pa); if (r) *r = v; }
static VOID   SdStall(UINT32 us)
{
    while (us > 1000) { StorPortStallExecution(1000); us -= 1000; }
    StorPortStallExecution(us);
}

static MW_EVENT g_TimerEvent;
static PVOID    g_Timer;
static VOID TimerFired(PVOID Timer, PVOID Context)
{
    UNREFERENCED_PARAMETER(Timer);
    KeSetEvent((MW_EVENT *)Context, 0, FALSE);
}

static BOOLEAN WaitUntil(BOOLEAN (*done)(VOID), ULONG us)
{
    ULONG t;
    for (t = 0; t < 50; t += 5) {
        if (done()) return TRUE;
        StorPortStallExecution(5);
    }
    while (t < us) {
        LARGE_INTEGER limit;
        if (done()) return TRUE;
        limit.QuadPart = -200000;
        if (g_Timer) {
            KeClearEvent(&g_TimerEvent);
            ExSetTimer(g_Timer, -2500, 0, NULL);
            KeWaitForSingleObject(&g_TimerEvent, 0, 0, FALSE, &limit);
        } else {
            StorPortStallExecution(250);
        }
        t += 250;
    }
    return done();
}

#define STATIC         static
#define SD_NO_PMIC
#define SD_R32(pa)     SdRd32 (pa)
#define SD_W32(pa, v)  SdWr32 ((pa), (v))
#define SD_STALL(us)   SdStall (us)
#define SD_LOG(x)      Log x
#define SD_WAIT_UNTIL(fn, us) WaitUntil ((fn), (us))
#pragma warning(disable: 4505)
#include "..\..\uefi\Platforms\Motorola\cancunnPkg\Drivers\MwSdDxe\SdCore.c"

typedef struct _DEVEXT {
    BOOLEAN              Ready;
    PVOID                Worker[2];
    ULONG                NextWorker;
    PSCSI_REQUEST_BLOCK  Pending;
    ULONG64              Lba;
    ULONG                Count;
    BOOLEAN              Write;
    ULONG                IoLog;
    PSTOR_SCATTER_GATHER_LIST Sg;
    PULONG               Desc;
    ULONG64              DescPa;
    ULONG                DmaMode;
    PUCHAR               Shadow;
    ULONG                Reports;
    ULONG                DmaBad;
    ULONG                Line;
    ULONG                Granule;
    volatile LONG        DataInt;
    MW_EVENT             DataEvent;
    STOR_DPC             DataDpc;
} DEVEXT, *PDEVEXT;

#define DMA_SA_H4      0x8C
#define DMA_SA         0x90
#define DMA_CTRL       0x98
#define DMA_CFG        0x9C
#define DMA_START      (1u << 0)
#define DMA_STOP       (1u << 1)
#define DMA_SETUP      ((6u << 12) | (1u << 8))
#define DMA_ACTIVE     (1u << 0)
#define DMA_CHECKSUMS  (1u << 1)
#define INT_DESC_BAD   ((1u << 17) | (1u << 18) | (1u << 19))
#define INT_DATA_END   (INT_XFER_COMPL | INT_DATTMO | INT_DATCRCERR | INT_DESC_BAD)
#define GPD_READY      (1u << 0)
#define GPD_HAS_BD     (1u << 1)
#define BD_LAST        (1u << 0)
#define DESC_SIZE      4096
#define OFF_BD         64
#define MAX_BD         ((DESC_SIZE - OFF_BD) / 16)
#define DMA_READS      1
#define DMA_WRITES     2
#define DMA_VERIFY     4
#define DMA_VERIFY_WRITES 8
#define DMA_VERIFY_SMALL 16
#define DMA_DEFAULT    1
#define DMA_CUR        0x94
#define BUS_DEFAULT    2
#define SD_EDMA        (-5)

static VOID CacheOp(PDEVEXT x, PVOID va, ULONG n, BOOLEAN inval)
{
    ULONG64 p = (ULONG64)(ULONG_PTR)va & ~(ULONG64)(x->Line - 1), e = (ULONG64)(ULONG_PTR)va + n;
    for (; p < e; p += x->Line) {
        if (inval) __sys(0x1bf1, (__int64)p);
        else       __sys(0x1bd1, (__int64)p);
    }
    __dsb(_ARM64_BARRIER_SY);
}

static VOID CacheInfo(PDEVEXT x)
{
    ULONG64 ctr = (ULONG64)_ReadStatusReg(ARM64_SYSREG(3, 3, 0, 0, 1));
    x->Line    = 4u << ((ctr >> 16) & 15);
    x->Granule = 4u << ((ctr >> 24) & 15);
    if (x->Granule < 64 || x->Granule > 2048) x->Granule = 2048;
    if (x->Granule < x->Line) x->Granule = x->Line;
}

static VOID DescSeal(volatile ULONG *d, ULONG flags, ULONG64 next, ULONG64 ptr, ULONG len)
{
    ULONG w[4], i, sum = 0;
    w[0] = flags | ((ULONG)(next >> 32) & 15) << 24 | ((ULONG)(ptr >> 32) & 15) << 28;
    w[1] = (ULONG)next; w[2] = (ULONG)ptr; w[3] = len;
    for (i = 0; i < 16; i++) sum += ((UCHAR *)w)[i];
    w[0] |= ((0xFF - sum) & 0xFF) << 8;
    d[1] = w[1]; d[2] = w[2]; d[3] = w[3]; d[0] = w[0];
}

static BOOLEAN DescBuild(PDEVEXT x, PSTOR_SCATTER_GATHER_LIST sg, ULONG off, ULONG len, ULONG mask)
{
    volatile ULONG *bd = x->Desc + OFF_BD / 4;
    ULONG i, n = 0;
    for (i = 0; i < sg->NumberOfElements && len; i++) {
        ULONG64 pa = (ULONG64)sg->List[i].PhysicalAddress.QuadPart;
        ULONG   have = sg->List[i].Length;
        if (off >= have) { off -= have; continue; }
        pa += off; have -= off; off = 0;
        if (have > len) have = len;
        if (n == MAX_BD || ((pa | have) & mask) || (pa >> 36)) return FALSE;
        len -= have;
        DescSeal(bd + 4 * n, len ? 0 : BD_LAST, len ? x->DescPa + OFF_BD + 16 * (n + 1) : 0, pa, have);
        n++;
    }
    if (len || !n) return FALSE;
    for (i = 8; i < OFF_BD / 4; i++) x->Desc[i] = 0;
    DescSeal(x->Desc, GPD_READY | GPD_HAS_BD, x->DescPa + 32, x->DescPa + OFF_BD, 0);
    __dsb(_ARM64_BARRIER_SY);
    return TRUE;
}

static BOOLEAN DmaIdle(VOID) { return !(SdR(DMA_CTRL) & DMA_STOP) && !(SdR(DMA_CFG) & DMA_ACTIVE); }

static INT32 DmaXfer(PDEVEXT x, ULONG64 lba, ULONG count, PUCHAR buf, PSTOR_SCATTER_GATHER_LIST sg, ULONG off, BOOLEAN write)
{
    ULONG  len = count * 512, mask = write ? 3 : x->Granule - 1;
    UINT32 r, got, op = write ? (count > 1 ? 25 : 24) : (count > 1 ? 18 : 17);
    UINT32 raw = (count > 1 ? RAW_READN : RAW_READ1) | (write ? (1u << 13) : 0);
    INT32  st;
    BOOLEAN idle;
    LARGE_INTEGER limit;

    if (!x->DmaMode || !sg || (((ULONG_PTR)buf | len) & mask) || !DescBuild(x, sg, off, len, mask)) return SD_EDMA;
    CacheOp(x, buf, len, (BOOLEAN)!write);
    SdW(MSDC_INTEN, 0);
    SdClr(MSDC_CFG, CFG_PIO);
    SdW(SDC_BLK_NUM, count);
    st = SdCmd(op, mSd.HighCapacity ? (UINT32)lba : (UINT32)(lba * 512), RSP_R1, raw, &r);
    if (st != SD_OK) {
        Log("sdcard: dma: CMD%u %llx+%u: %d\n", op, lba, count, st);
        SdResetHw();
        return SD_EDMA;
    }
    SdSet(DMA_CFG, DMA_CHECKSUMS);
    SdW(DMA_CTRL, DMA_SETUP);
    SdField(DMA_SA_H4, 0xFu, (UINT32)(x->DescPa >> 32) & 15);
    SdW(DMA_SA, (UINT32)x->DescPa);
    x->DataInt = 0;
    KeClearEvent(&x->DataEvent);
    __dsb(_ARM64_BARRIER_SY);
    SdW(MSDC_INTEN, INT_DATA_END);
    SdW(DMA_CTRL, DMA_SETUP | DMA_START);
    limit.QuadPart = -20000000;
    KeWaitForSingleObject(&x->DataEvent, 0, 0, FALSE, &limit);
    SdW(MSDC_INTEN, 0);
    got = (UINT32)x->DataInt;
    if (!got) Log("sdcard: dma: no interrupt, INT %08x\n", SdR(MSDC_INT));
    SdW(DMA_CTRL, DMA_SETUP | DMA_STOP);
    idle = WaitUntil(DmaIdle, 20000);
    if (count > 1) SdCmd(12, 0, RSP_R1B, 1u << 14, &r);
    if (write && !WaitUntil(SdDat0High, 1000000)) idle = FALSE;
    if (!write) CacheOp(x, buf, len, TRUE);
    if (!idle || (got & INT_DATA_END) != INT_XFER_COMPL) {
        Log("sdcard: dma: CMD%u %llx+%u failed: INT %08x, idle %u, CFG %08x\n", op, lba, count, got, idle, SdR(DMA_CFG));
        SdResetHw();
        return SD_EDMA;
    }
    return SD_OK;
}

static INT32 Verify(PDEVEXT x, ULONG64 lba, ULONG count, PUCHAR buf)
{
    ULONG page, i, n, wrong = 0, first = 0, last = 0, still = 0, zero = 0, len = count * 512;
    UINT32 cur = SdR(DMA_CUR), gpd = x->Desc[0], bdLast = 0;
    INT32 st = SD_OK;
    if (!x->Shadow || len > MAX_XFER) return SD_EDMA;
    for (i = 0; i < count && st == SD_OK; i += n) {
        n = count - i > 128 ? 128 : count - i;
        st = SdXfer(lba + i, n, (UINT32 *)(x->Shadow + i * 512), FALSE);
    }
    if (st != SD_OK) return SD_EDMA;
    for (page = 0; page < len; page += 4096) {
        n = len - page < 4096 ? len - page : 4096;
        if (memcmp(buf + page, x->Shadow + page, n) == 0) continue;
        if (!wrong++) first = page / 4096;
        last = page / 4096;
        for (i = 0; i < n && buf[page + i] == 0; i++) {}
        if (i == n) zero++;
        CacheOp(x, buf + page, n, TRUE);
        if (memcmp(buf + page, x->Shadow + page, n) != 0) still++;
    }
    if (g_Log) CNT(6)++;
    if (!wrong) return SD_OK;
    memcpy(buf, x->Shadow, len);
    if (x->Reports++ < 60) {
        PSTOR_SCATTER_GATHER_ELEMENT e = &x->Sg->List[0];
        for (i = 0; i < x->Sg->NumberOfElements && i < MAX_BD; i++) bdLast = x->Desc[(OFF_BD / 4) + 4 * i];
        Log("sdcard: WRONG %llx+%u: %u of %u pages, %u..%u, after another look %u, zero %u; int %08x cur %08x gpd %08x last bd %08x, "
            "%u pieces, first %llx+%x, buffer %llx\n", lba, count, wrong, (len + 4095) / 4096, first, last, still, zero, (ULONG)x->DataInt,
            cur, gpd, bdLast, x->Sg->NumberOfElements, (ULONG64)e->PhysicalAddress.QuadPart, e->Length, (ULONG64)(ULONG_PTR)buf);
    }
    return SD_OK;
}

static INT32 ShadowRead(PDEVEXT x, ULONG64 lba, ULONG count)
{
    INT32 st = SD_OK;
    ULONG i, n;
    for (i = 0; i < count && st == SD_OK; i += n) {
        n = count - i > 128 ? 128 : count - i;
        st = SdXfer(lba + i, n, (UINT32 *)(x->Shadow + i * 512), FALSE);
    }
    return st;
}

static ULONG Differ(const UCHAR *a, const UCHAR *b, ULONG count, PULONG first, PULONG last)
{
    ULONG i, n = 0;
    for (i = 0; i < count; i++) {
        if (memcmp(a + i * 512, b + i * 512, 512) == 0) continue;
        if (!n++) *first = i;
        *last = i;
    }
    return n;
}

static INT32 VerifyWrite(PDEVEXT x, ULONG64 lba, ULONG count, PUCHAR buf)
{
    ULONG   wrong, later, i, first = 0, last = 0, a = 0, b = 0;
    UINT32  cur = SdR(DMA_CUR), gpd = x->Desc[0], ps = SdR(MSDC_PS), r = 0;
    if (!x->Shadow || count * 512 > MAX_XFER) return SD_EDMA;
    SdCmd(13, mSd.Rca << 16, RSP_R1, 0, &r);
    if (ShadowRead(x, lba, count) != SD_OK) return SD_EDMA;
    if (g_Log) CNT(6)++;
    wrong = Differ(buf, x->Shadow, count, &first, &last);
    if (!wrong) return SD_OK;
    for (i = 0; i < 20; i++) StorPortStallExecution(1000);
    if (ShadowRead(x, lba, count) != SD_OK) return SD_EDMA;
    later = Differ(buf, x->Shadow, count, &a, &b);
    if (x->Reports++ < 60) {
        Log("sdcard: WRONG WRITE %llx+%u: %u blocks, %u..%u, 20 ms later %u; card status %08x PS %08x int %08x cur %08x gpd %08x, "
            "%u pieces, first %llx+%x, wanted %08x got %08x\n", lba, count, wrong, first, last, later, r, ps, (ULONG)x->DataInt, cur, gpd,
            x->Sg->NumberOfElements, (ULONG64)x->Sg->List[0].PhysicalAddress.QuadPart, x->Sg->List[0].Length,
            *(PULONG)(buf + first * 512), *(PULONG)(x->Shadow + first * 512));
    }
    return SD_EDMA;
}

static VOID Recover(VOID)
{
    static ULONG times;
    BOOLEAN ok;
    if (mSd.Mode < 2) return;
    SdResetHw();
    WaitUntil(SdDat0High, 500000);
    ok = ++times % 3 ? SdTune() : SdSetMode(mSd.Mode - 1);
    while (!ok && mSd.Mode > 1) ok = SdSetMode(mSd.Mode - 1);
    if (!ok) SdSlow();
    Log("sdcard: recovered, time %u: mode %u, %u Hz\n", times, mSd.Mode, mSd.ClockHz);
}

static INT32 Transfer(PDEVEXT x, ULONG64 lba, ULONG count, PUCHAR buf, ULONG off, BOOLEAN write)
{
    INT32 st = SD_OK;
    ULONG n;
    if ((x->DmaMode & (write ? DMA_WRITES : DMA_READS)) && x->Sg) {
        ULONG before = x->DmaBad;
        ULONG tries;
        for (tries = 0; tries < 2; tries++) {
            if (!DescBuild(x, x->Sg, off, count * 512, write ? 3 : x->Granule - 1)) break;
            st = DmaXfer(x, lba, count, buf, x->Sg, off, write);
            if (st == SD_OK && !write && (x->DmaMode & DMA_VERIFY)) st = Verify(x, lba, count, buf);
            if (st == SD_OK && write && (x->DmaMode & DMA_VERIFY_WRITES) && !((x->DmaMode & DMA_VERIFY_SMALL) && count >= 128)) st = VerifyWrite(x, lba, count, buf);
            if (st == SD_OK) { x->DmaBad = 0; if (g_Log) CNT(4)++; return SD_OK; }
            Recover();
        }
        if (tries && (x->DmaBad = before + 1) >= 4) {
            x->DmaMode = 0;
            Log("sdcard: dma off after repeated failures\n");
        }
    }
    if (g_Log) CNT(5)++;
    for (; count; count -= n, lba += n, buf += n * 512) {
        n = count > 128 ? 128 : count;
        st = SdXfer(lba, n, (UINT32 *)buf, write);
        if (st != SD_OK) {
            Recover();
            st = SdXfer(lba, n, (UINT32 *)buf, write);
        }
        if (st != SD_OK) return st;
    }
    return SD_OK;
}

#define TEST_BLOCKS 128
static VOID SelfTest(PDEVEXT x)
{
    PUCHAR  mem = NULL, a, b;
    ULONG   round, i, bad = 0, used = 0;
    __declspec(align(16)) UCHAR list[sizeof(STOR_SCATTER_GATHER_LIST) + (TEST_BLOCKS / 8) * sizeof(STOR_SCATTER_GATHER_ELEMENT)];
    PSTOR_SCATTER_GATHER_LIST sg = (PSTOR_SCATTER_GATHER_LIST)list;

    ULONG   mode = x->DmaMode;

    if (!mode || !x->Desc || !x->Ready) { x->DmaMode = 0; return; }
    if (StorPortAllocatePool(x, (2 * TEST_BLOCKS / 8 + 1) * 4096, 'dSwM', (PVOID *)&mem) != STOR_STATUS_SUCCESS || !mem) {
        x->DmaMode = 0;
        return;
    }
    a = (PUCHAR)(((ULONG_PTR)mem + 4095) & ~(ULONG_PTR)4095);
    b = a + TEST_BLOCKS * 512;
    sg->NumberOfElements = TEST_BLOCKS / 8;
    for (i = 0; i < TEST_BLOCKS / 8; i++) {
        sg->List[i].PhysicalAddress = MmGetPhysicalAddress(b + i * 4096);
        sg->List[i].Length = 4096;
    }
    for (round = 0; round < 6 && !bad; round++) {
        ULONG64 lba = round < 3 ? round * TEST_BLOCKS : mSd.Blocks / 7 * round;
        if (SdXfer(lba, TEST_BLOCKS, (UINT32 *)a, FALSE) != SD_OK) { bad = 1; break; }
        memset(b, 0x5A + round, TEST_BLOCKS * 512);
        if (DmaXfer(x, lba, TEST_BLOCKS, b, sg, 0, FALSE) != SD_OK) { bad = 2; break; }
        for (i = 0; i < TEST_BLOCKS * 64; i++) {
            if (((PULONG64)a)[i] != ((PULONG64)b)[i]) { bad = 3; break; }
            if (((PULONG64)a)[i]) used++;
        }
    }
    StorPortFreePool(x, mem);
    if (bad || !used) x->DmaMode = 0;
    if ((mode & (DMA_VERIFY | DMA_VERIFY_WRITES)) && StorPortAllocatePool(x, MAX_XFER, 'vSwM', (PVOID *)&x->Shadow) != STOR_STATUS_SUCCESS) x->Shadow = NULL;
    Log("sdcard: dma self test %s (reason %u, round %u, %u words with data)\n", x->DmaMode ? "ok" : "FAILED, off", bad, round, used);
}

static VOID PutBe32(UCHAR *p, ULONG v) { p[0] = (UCHAR)(v >> 24); p[1] = (UCHAR)(v >> 16); p[2] = (UCHAR)(v >> 8); p[3] = (UCHAR)v; }
static ULONG Be32(const UCHAR *p) { return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) | ((ULONG)p[2] << 8) | p[3]; }

static VOID Sense(PSCSI_REQUEST_BLOCK srb, UCHAR key, UCHAR asc, UCHAR ascq)
{
    srb->ScsiStatus = ST_CHECK_COND;
    srb->SrbStatus  = SRB_STATUS_ERROR;
    if (srb->SenseInfoBuffer && srb->SenseInfoBufferLength >= 18) {
        PUCHAR s = (PUCHAR)srb->SenseInfoBuffer;
        memset(s, 0, srb->SenseInfoBufferLength);
        s[0]  = 0x70;
        s[2]  = key;
        s[7]  = 10;
        s[12] = asc;
        s[13] = ascq;
        srb->SenseInfoBufferLength = 18;
        srb->SrbStatus |= SRB_STATUS_AUTOSENSE_VALID;
    }
}

static VOID Good(PSCSI_REQUEST_BLOCK srb, ULONG len)
{
    if (len < srb->DataTransferLength) srb->DataTransferLength = len;
    srb->ScsiStatus = ST_GOOD;
    srb->SrbStatus  = SRB_STATUS_SUCCESS;
}

static VOID Reply(PSCSI_REQUEST_BLOCK srb, const UCHAR *data, ULONG len)
{
    ULONG n = len < srb->DataTransferLength ? len : srb->DataTransferLength;
    if (n && srb->DataBuffer) memcpy(srb->DataBuffer, data, n);
    Good(srb, n);
}

static BOOLEAN CdbRange(const UCHAR *c, ULONG64 *lba, ULONG *cnt)
{
    switch (c[0]) {
    case 0x08: case 0x0A:
        *lba = ((ULONG)(c[1] & 0x1F) << 16) | ((ULONG)c[2] << 8) | c[3];
        *cnt = c[4] ? c[4] : 256;
        return TRUE;
    case 0x28: case 0x2A:
        *lba = Be32(c + 2);
        *cnt = ((ULONG)c[7] << 8) | c[8];
        return TRUE;
    case 0xA8: case 0xAA:
        *lba = Be32(c + 2);
        *cnt = Be32(c + 6);
        return TRUE;
    case 0x88: case 0x8A:
        *lba = ((ULONG64)Be32(c + 2) << 32) | Be32(c + 6);
        *cnt = Be32(c + 10);
        return TRUE;
    }
    return FALSE;
}

static VOID Inquiry(PSCSI_REQUEST_BLOCK srb)
{
    UCHAR d[64];
    const UCHAR *c = srb->Cdb;
    memset(d, 0, sizeof(d));
    if (c[1] & 1) {
        if (c[2] == 0x00) {
            d[3] = 2; d[4] = 0x00; d[5] = 0x80;
            Reply(srb, d, 6);
        } else if (c[2] == 0x80) {
            ULONG psn = (mSd.Cid[2] << 8) | (mSd.Cid[3] >> 24), i;
            d[1] = 0x80; d[3] = 8;
            for (i = 0; i < 8; i++) {
                ULONG n = (psn >> (28 - 4 * i)) & 0xF;
                d[4 + i] = (UCHAR)(n < 10 ? '0' + n : 'A' + n - 10);
            }
            Reply(srb, d, 12);
        } else {
            Sense(srb, SK_ILLEGAL, ASC_INVALID_FIELD, 0);
        }
        return;
    }
    d[0] = 0x00;
    d[1] = 0x80;
    d[2] = 0x05;
    d[3] = 0x02;
    d[4] = 31;
    memcpy(d + 8,  "MediaTek", 8);
    memcpy(d + 16, "SD Card         ", 16);
    memcpy(d + 32, "1.0 ", 4);
    Reply(srb, d, 36);
}

static VOID XferWork(PVOID DeviceExtension, PVOID Context, PVOID Worker)
{
    PDEVEXT             x   = (PDEVEXT)DeviceExtension;
    PSCSI_REQUEST_BLOCK srb = (PSCSI_REQUEST_BLOCK)Context;
    INT32               st = Transfer(x, x->Lba, x->Count, (PUCHAR)srb->DataBuffer, 0, x->Write);
    UNREFERENCED_PARAMETER(Worker);

    if (g_Log) {
        CNT(0)++;
        if (st != SD_OK) CNT(2)++;
        else if (x->Write) CNT(3) += (ULONG64)x->Count * 512;
        else CNT(1) += (ULONG64)x->Count * 512;
    }
    if (st == SD_OK) {
        Good(srb, x->Count * 512);
    } else {
        Log("sdcard: %s %llx+%u failed: %d\n", x->Write ? "write" : "read", x->Lba, x->Count, st);
        Sense(srb, SK_MEDIUM, x->Write ? ASC_WRITE_ERROR : ASC_UNRECOVERED_READ, 0);
        srb->SrbStatus = (srb->SrbStatus & SRB_STATUS_AUTOSENSE_VALID) | SRB_STATUS_ERROR;
    }
    x->Pending = NULL;
    StorPortNotification(RequestComplete, x, srb);
}

static BOOLEAN StartXfer(PDEVEXT x, PSCSI_REQUEST_BLOCK srb, ULONG64 lba, ULONG cnt, BOOLEAN write)
{
    PVOID w;
    if (cnt == 0) { Good(srb, 0); return FALSE; }
    if (lba >= mSd.Blocks || cnt > mSd.Blocks - lba) {
        Sense(srb, SK_ILLEGAL, ASC_LBA_RANGE, 0);
        return FALSE;
    }
    if ((ULONG64)cnt * 512 > srb->DataTransferLength || srb->DataBuffer == NULL || ((ULONG_PTR)srb->DataBuffer & 3)) {
        Log("sdcard: bad buffer: %u blocks, len %u, buffer %llx\n", cnt, srb->DataTransferLength,
            (ULONG64)(ULONG_PTR)srb->DataBuffer);
        srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
        return FALSE;
    }
    if (x->Pending != NULL) {
        srb->SrbStatus = SRB_STATUS_BUSY;
        return FALSE;
    }
    x->Pending = srb;
    x->Sg      = StorPortGetScatterGatherList(x, srb);
    x->Lba     = lba;
    x->Count   = cnt;
    x->Write   = write;
    w = x->Worker[x->NextWorker++ & 1];
    if (w == NULL || StorPortQueueWorkItem(x, XferWork, w, srb) != STOR_STATUS_SUCCESS) {
        x->Sg = NULL;
        if (g_Log) CNT(6) += 1ull << 32;
        XferWork(x, srb, NULL);
    }
    return TRUE;
}

static BOOLEAN HwStartIo(PVOID DeviceExtension, PSCSI_REQUEST_BLOCK srb)
{
    PDEVEXT x = (PDEVEXT)DeviceExtension;

    switch (srb->Function) {
    case SRB_FUNCTION_EXECUTE_SCSI: {
        const UCHAR *c = srb->Cdb;
        ULONG64 lba;
        ULONG   cnt;
        UCHAR   d[32];

        if (x->IoLog < IO_LOG_MAX) {
            x->IoLog++;
            Log("io cdb %02x len %u ready %u\n", c[0], srb->DataTransferLength, x->Ready);
        }
        if (srb->PathId != 0 || srb->TargetId != 0 || srb->Lun != 0) {
            srb->SrbStatus = SRB_STATUS_SELECTION_TIMEOUT;
            break;
        }
        if (c[0] == 0x12) { Inquiry(srb); break; }
        if (!x->Ready) {
            Sense(srb, SK_NOT_READY, ASC_NO_MEDIUM, 0);
            break;
        }
        memset(d, 0, sizeof(d));
        switch (c[0]) {
        case 0x00:
        case 0x1B:
        case 0x1E:
        case 0x35: case 0x91:
        case 0x2F:
            Good(srb, 0);
            break;
        case 0x03:
            d[0] = 0x70; d[7] = 10;
            Reply(srb, d, 18);
            break;
        case 0x25: {
            ULONG64 last = mSd.Blocks - 1;
            PutBe32(d, last > 0xFFFFFFFF ? 0xFFFFFFFF : (ULONG)last);
            PutBe32(d + 4, 512);
            Reply(srb, d, 8);
            break;
        }
        case 0x9E:
            if ((c[1] & 0x1F) != 0x10) {
                Sense(srb, SK_ILLEGAL, ASC_INVALID_FIELD, 0);
                break;
            }
            PutBe32(d, (ULONG)((mSd.Blocks - 1) >> 32));
            PutBe32(d + 4, (ULONG)(mSd.Blocks - 1));
            PutBe32(d + 8, 512);
            Reply(srb, d, 32);
            break;
        case 0x1A:
            d[0] = 3;
            Reply(srb, d, 4);
            break;
        case 0x5A:
            d[1] = 6;
            Reply(srb, d, 8);
            break;
        case 0x08: case 0x28: case 0xA8: case 0x88:
        case 0x0A: case 0x2A: case 0xAA: case 0x8A:
            CdbRange(c, &lba, &cnt);
            if (StartXfer(x, srb, lba, cnt, (c[0] & 0x02) != 0)) return TRUE;
            break;
        default:
            Sense(srb, SK_ILLEGAL, ASC_INVALID_OP, 0);
            break;
        }
        break;
    }
    case SRB_FUNCTION_RESET_BUS:
    case SRB_FUNCTION_RESET_DEVICE:
    case SRB_FUNCTION_RESET_LOGICAL_UNIT:
    case SRB_FUNCTION_FLUSH:
    case SRB_FUNCTION_SHUTDOWN:
    case SRB_FUNCTION_PNP:
    case SRB_FUNCTION_POWER:
        srb->SrbStatus = SRB_STATUS_SUCCESS;
        break;
    default:
        srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
        break;
    }
    StorPortNotification(RequestComplete, x, srb);
    return TRUE;
}

static VOID DataDpc(PSTOR_DPC Dpc, PVOID DeviceExtension, PVOID A, PVOID B)
{
    UNREFERENCED_PARAMETER(Dpc); UNREFERENCED_PARAMETER(A); UNREFERENCED_PARAMETER(B);
    KeSetEvent(&((PDEVEXT)DeviceExtension)->DataEvent, 0, FALSE);
}

static BOOLEAN HwInterrupt(PVOID DeviceExtension)
{
    PDEVEXT x = (PDEVEXT)DeviceExtension;
    ULONG   s = SdR(MSDC_INT) & SdR(MSDC_INTEN);
    if (!s) return FALSE;
    SdW(MSDC_INT, s);
    SdW(MSDC_INTEN, 0);
    x->DataInt = (LONG)s;
    StorPortIssueDpc(x, &x->DataDpc, NULL, NULL);
    return TRUE;
}

static BOOLEAN HwPassiveInit(PVOID DeviceExtension)
{
    PDEVEXT x = (PDEVEXT)DeviceExtension;
    INT32   st;
    if (StorPortInitializeWorker(x, &x->Worker[0]) != STOR_STATUS_SUCCESS) x->Worker[0] = NULL;
    if (StorPortInitializeWorker(x, &x->Worker[1]) != STOR_STATUS_SUCCESS) x->Worker[1] = NULL;
    if (!g_Timer) g_Timer = ExAllocateTimer(TimerFired, &g_TimerEvent, MW_TIMER_HIGH_RESOLUTION);
    st = SdInit(FALSE);
    if (st != SD_OK) {
        Log("sdcard: init %d, once more\n", st);
        st = SdInit(FALSE);
    }
    x->Ready = (st == SD_OK);
    SelfTest(x);
    Log("sdcard: ready %u, %llx blocks, workers %u %u\n", x->Ready, mSd.Blocks, x->Worker[0] != NULL, x->Worker[1] != NULL);
    StorPortNotification(BusChangeDetected, x, 0);
    return TRUE;
}

static VOID ReadMode(PDEVEXT x)
{
    ULONG n = sizeof(ULONG);
    PUCHAR p = StorPortAllocateRegistryBuffer(x, &n);
    x->DmaMode = DMA_DEFAULT;
    mSd.MaxMode = BUS_DEFAULT;
    if (!p) return;
    n = sizeof(ULONG);
    if (StorPortRegistryRead(x, (PUCHAR)"MwDma", 1, MINIPORT_REG_DWORD, p, &n) && n == sizeof(ULONG)) x->DmaMode = *(PULONG)p & 31;
    n = sizeof(ULONG);
    if (StorPortRegistryRead(x, (PUCHAR)"MwBus", 1, MINIPORT_REG_DWORD, p, &n) && n == sizeof(ULONG)) mSd.MaxMode = *(PULONG)p & 3;
    StorPortFreeRegistryBuffer(x, p);
    Log("sdcard: dma mode %u, bus mode up to %u\n", x->DmaMode, mSd.MaxMode);
}

static ULONG HwFindAdapter(PVOID DeviceExtension, PVOID HwContext, PVOID BusInformation, PCHAR ArgumentString,
                           PPORT_CONFIGURATION_INFORMATION ConfigInfo, PBOOLEAN Reserved3)
{
    PDEVEXT       x = (PDEVEXT)DeviceExtension;
    PACCESS_RANGE ar;
    ULONG         i;
    UNREFERENCED_PARAMETER(HwContext); UNREFERENCED_PARAMETER(BusInformation);
    UNREFERENCED_PARAMETER(ArgumentString); UNREFERENCED_PARAMETER(Reserved3);

    LogInit();
    Log("sdcard: FindAdapter, %u access ranges\n", ConfigInfo->NumberOfAccessRanges);
    if (ConfigInfo->NumberOfAccessRanges < 1) return SP_RETURN_BAD_CONFIG;
    ar = &(*ConfigInfo->AccessRanges)[0];
    g_Win[0].Va = (PUCHAR)StorPortGetDeviceBase(x, ConfigInfo->AdapterInterfaceType, ConfigInfo->SystemIoBusNumber,
                                                ar->RangeStart, ar->RangeLength, (BOOLEAN)!ar->RangeInMemory);
    for (i = 1; i < MW_COUNT(g_Win); i++) {
        g_Win[i].Va = (PUCHAR)MapPa(g_Win[i].Pa, g_Win[i].Len);
    }
    for (i = 0; i < MW_COUNT(g_Win); i++) {
        if (g_Win[i].Va == NULL) {
            Log("sdcard: can't map %llx\n", g_Win[i].Pa);
            return SP_RETURN_ERROR;
        }
    }
    x->Ready = FALSE;
    x->Pending = NULL;
    x->Sg = NULL;
    x->DmaBad = 0;
    x->Shadow = NULL;
    ReadMode(x);
    CacheInfo(x);
    KeInitializeEvent(&x->DataEvent, 1, FALSE);
    KeInitializeEvent(&g_TimerEvent, 1, FALSE);

    ConfigInfo->MaximumTransferLength       = MAX_XFER;
    ConfigInfo->NumberOfPhysicalBreaks      = MAX_XFER / 4096 + 1;
    ConfigInfo->AlignmentMask               = 3;
    ConfigInfo->NumberOfBuses               = 1;
    ConfigInfo->MaximumNumberOfTargets      = 1;
    ConfigInfo->MaximumNumberOfLogicalUnits = 1;
    ConfigInfo->ScatterGather               = TRUE;
    ConfigInfo->Master                      = TRUE;
    ConfigInfo->CachesData                  = FALSE;
    ConfigInfo->Dma32BitAddresses           = TRUE;
    ConfigInfo->Dma64BitAddresses           = SCSI_DMA64_MINIPORT_FULL64BIT_SUPPORTED;
    ConfigInfo->MapBuffers                  = STOR_MAP_ALL_BUFFERS_INCLUDING_READ_WRITE;
    ConfigInfo->SynchronizationModel        = StorSynchronizeFullDuplex;
    ConfigInfo->InitiatorBusId[0]           = 1;

    x->Desc = (PULONG)StorPortGetUncachedExtension(x, ConfigInfo, DESC_SIZE);
    if (x->Desc) {
        ULONG len = 0;
        x->DescPa = (ULONG64)StorPortGetPhysicalAddress(x, NULL, x->Desc, &len).QuadPart;
        if (len < DESC_SIZE || (x->DescPa >> 36)) x->Desc = NULL;
        Log("sdcard: descriptors at %llx, %u bytes, cache line %u, granule %u\n", x->DescPa, len, x->Line, x->Granule);
    }
    return SP_RETURN_FOUND;
}

static BOOLEAN HwInitialize(PVOID DeviceExtension)
{
    StorPortInitializeDpc(DeviceExtension, &((PDEVEXT)DeviceExtension)->DataDpc, DataDpc);
    return StorPortEnablePassiveInitialization(DeviceExtension, HwPassiveInit);
}

static BOOLEAN HwResetBus(PVOID DeviceExtension, ULONG PathId)
{
    PDEVEXT x = (PDEVEXT)DeviceExtension;
    Log("sdcard: reset bus %u, pending %u\n", PathId, x->Pending != NULL);
    return TRUE;
}

static SCSI_ADAPTER_CONTROL_STATUS HwAdapterControl(PVOID DeviceExtension, SCSI_ADAPTER_CONTROL_TYPE Type, PVOID Parameters)
{
    UNREFERENCED_PARAMETER(DeviceExtension);
    if (Type == ScsiQuerySupportedControlTypes) {
        PSCSI_SUPPORTED_CONTROL_TYPE_LIST l = (PSCSI_SUPPORTED_CONTROL_TYPE_LIST)Parameters;
        if (l->MaxControlType > ScsiQuerySupportedControlTypes) l->SupportedTypeList[ScsiQuerySupportedControlTypes] = TRUE;
        if (l->MaxControlType > ScsiStopAdapter)               l->SupportedTypeList[ScsiStopAdapter] = TRUE;
        if (l->MaxControlType > ScsiRestartAdapter)            l->SupportedTypeList[ScsiRestartAdapter] = TRUE;
        return ScsiAdapterControlSuccess;
    }
    if (Type == ScsiStopAdapter || Type == ScsiRestartAdapter) {
        return ScsiAdapterControlSuccess;
    }
    return ScsiAdapterControlUnsuccessful;
}

ULONG DriverEntry(PVOID DriverObject, PVOID RegistryPath)
{
    HW_INITIALIZATION_DATA h;
    ULONG st;
    memset(&h, 0, sizeof(h));
    h.HwInitializationDataSize = sizeof(h);
    h.AdapterInterfaceType     = ACPIBus;
    h.HwInitialize             = HwInitialize;
    h.HwStartIo                = HwStartIo;
    h.HwInterrupt              = HwInterrupt;
    h.HwFindAdapter            = HwFindAdapter;
    h.HwResetBus               = HwResetBus;
    h.HwAdapterControl         = HwAdapterControl;
    h.DeviceExtensionSize      = sizeof(DEVEXT);
    h.NumberOfAccessRanges     = 1;
    h.MapBuffers               = STOR_MAP_ALL_BUFFERS_INCLUDING_READ_WRITE;
    h.NeedPhysicalAddresses    = TRUE;
    h.TaggedQueuing            = FALSE;
    h.AutoRequestSense         = TRUE;
    h.MultipleRequestPerLu     = FALSE;
    LogInit();
    st = StorPortInitialize(DriverObject, RegistryPath, &h, NULL);
    Log("sdcard: StorPortInitialize %08x\n", st);
    return st;
}
