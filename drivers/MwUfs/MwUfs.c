/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <miniport.h>
#include <storport.h>
#include <stdarg.h>
#include <string.h>
#include <intrin.h>

#define MW_BARRIER()   __dmb(_ARM64_BARRIER_SY)
#define ST_GOOD        0x00
#define ST_CHECK_COND  0x02
#define ST_BUSY        0x08
#define ST_QUEUE_FULL  0x28

__declspec(dllimport) PVOID MmMapIoSpaceEx(LARGE_INTEGER PhysicalAddress, SIZE_T NumberOfBytes, ULONG Protect);
__declspec(dllimport) PHYSICAL_ADDRESS MmGetPhysicalAddress(PVOID BaseAddress);
#define MW_PAGE_READWRITE  0x04
#define MW_PAGE_NOCACHE    0x200

#define REG_CAP        0x00
#define REG_VER        0x08
#define REG_AHIT       0x18
#define REG_IS         0x20
#define REG_IE         0x24
#define REG_HCS        0x30
#define REG_HCE        0x34
#define REG_UTRLBA     0x50
#define REG_UTRLBAU    0x54
#define REG_UTRLDBR    0x58
#define REG_UTRLCLR    0x5C
#define REG_UTRLRSR    0x60
#define REG_UTMRLBA    0x70
#define REG_UTMRLBAU   0x74
#define REG_UTMRLRSR   0x80
#define REG_UICCMD     0x90
#define REG_UICARG1    0x94
#define REG_UICARG2    0x98
#define REG_UICARG3    0x9C

#define IS_UTRCS       (1u << 0)
#define IS_UE          (1u << 2)
#define IS_UCCS        (1u << 10)
#define IS_ERRORS      ((1u << 11) | (1u << 12) | (1u << 16) | (1u << 17))
#define IE_RUN         (IS_UTRCS | IS_UE | IS_ERRORS)
#define HCS_DP         (1u << 0)
#define HCS_UTRLRDY    (1u << 1)
#define HCS_UTMRLRDY   (1u << 2)
#define HCS_UCRDY      (1u << 3)

#define NSLOTS         32
#define UCD_SIZE       4096
#define UCD_RSP        512
#define UCD_PRDT       1024
#define MAX_PRDT       ((UCD_SIZE - UCD_PRDT) / 16)
#define OFF_UTRL       0x0000
#define OFF_UTMRL      0x0400
#define OFF_UCD        0x1000
#define MAX_XFER       (32 * 4096)
#define NBOUNCE        8
#define OFF_BOUNCE     (OFF_UCD + NSLOTS * UCD_SIZE)
#define UNC_SIZE       (OFF_BOUNCE + NBOUNCE * MAX_XFER)
#define INIT_SLOT      0

typedef struct _DEVEXT {
    PUCHAR               Regs;
    PUCHAR               Unc;
    ULONG64              UncPa;
    ULONG                Busy;
    PSCSI_REQUEST_BLOCK  Srb[NSLOTS];
    BOOLEAN              Ready;
    ULONG                IoLog;
    ULONG64              AreaStart;
    ULONG64              AreaLen;
    ULONG                Mode;
    ULONG                Direct;
    ULONG                Line;
    ULONG                Granule;
    BOOLEAN              Pa64;
    ULONG                Slots;
    BOOLEAN              DumpMode;
} DEVEXT, *PDEVEXT;
#define MODE_READ      1
#define MODE_WRITE     2
#define MODE_TESTWRITE 4
#define MODE_NOSLEEP   8
#define MODE_DEFAULT   (MODE_READ | MODE_WRITE)

#define CAP_AUTOH8     (1u << 23)
#define AHIT_10MS      ((3u << 10) | 10)
#define TEST_MAGIC     0x545345544655574Dull
#define AREA_LUN       2
#define IO_LOG_MAX     200

#define LOG_PA         0x23CF02000ULL
#define LOG_SIZE       0xE000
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
        case 's': { const char *s = va_arg(ap, const char *); while (s && *s) LogPut(*s++); break; }
        default:  LogPut(*fmt); break;
        }
    }
    va_end(ap);
}

static VOID LogInit(VOID)
{
    LARGE_INTEGER pa;
    if (g_Log) return;
    pa.QuadPart = LOG_PA;
    g_Log = (PUCHAR)MmMapIoSpaceEx(pa, LOG_SIZE, MW_PAGE_READWRITE | MW_PAGE_NOCACHE);
    if (g_Log) {
        ULONG i;
        for (i = 0; i < 16; i++) g_Log[i] = 0;
        memcpy(g_Log, "MWUFSLOG", 8);
        g_LogLen = 0;
        for (i = 0; i < 64; i++) g_Log[LOG_SIZE - 64 + i] = 0;
        memcpy(g_Log + LOG_SIZE - 64, "MWUFSCNT", 8);
    }
}

#define CNT(i) (((volatile ULONG64 *)(g_Log + LOG_SIZE - 64))[1 + (i)])
static VOID CountIo(UCHAR op, ULONG bytes, BOOLEAN ok)
{
    if (!g_Log) return;
    CNT(0)++;
    if (!ok) CNT(3)++;
    else if (op == 0x28 || op == 0x88) CNT(1) += bytes;
    else if (op == 0x2A || op == 0x8A) CNT(2) += bytes;
    CNT(4) = *(volatile ULONG64 *)0xFFFFF78000000008ull;
}

static ULONG Rd(PDEVEXT x, ULONG off) { return StorPortReadRegisterUlong(x, (PULONG)(x->Regs + off)); }
static VOID  Wr(PDEVEXT x, ULONG off, ULONG v) { StorPortWriteRegisterUlong(x, (PULONG)(x->Regs + off), v); }

static PUCHAR   Ucd(PDEVEXT x, ULONG slot)   { return x->Unc + OFF_UCD + slot * UCD_SIZE; }
static ULONG64  UcdPa(PDEVEXT x, ULONG slot) { return x->UncPa + OFF_UCD + slot * UCD_SIZE; }
static PULONG   Utrd(PDEVEXT x, ULONG slot)  { return (PULONG)(x->Unc + OFF_UTRL + slot * 32); }
static PUCHAR   Bounce(PDEVEXT x, ULONG slot)   { return x->Unc + OFF_BOUNCE + (slot - 1) * MAX_XFER; }
static ULONG64  BouncePa(PDEVEXT x, ULONG slot) { return x->UncPa + OFF_BOUNCE + (slot - 1) * MAX_XFER; }

static ULONG Be32(const UCHAR *p) { return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) | ((ULONG)p[2] << 8) | p[3]; }
static VOID  PutBe32(UCHAR *p, ULONG v) { p[0] = (UCHAR)(v >> 24); p[1] = (UCHAR)(v >> 16); p[2] = (UCHAR)(v >> 8); p[3] = (UCHAR)v; }

#define MW_DC_CVAC     0x1bd1
#define MW_DC_CIVAC    0x1bf1
static VOID CacheOp(PDEVEXT x, PVOID va, ULONG n, BOOLEAN inval)
{
    ULONG64 p = (ULONG64)(ULONG_PTR)va & ~(ULONG64)(x->Line - 1), e = (ULONG64)(ULONG_PTR)va + n;
    if (inval) for (; p < e; p += x->Line) __sys(MW_DC_CIVAC, (__int64)p);
    else       for (; p < e; p += x->Line) __sys(MW_DC_CVAC, (__int64)p);
    __dsb(_ARM64_BARRIER_SY);
}

static VOID CacheInfo(PDEVEXT x)
{
    ULONG64 ctr = (ULONG64)_ReadStatusReg(ARM64_SYSREG(3, 3, 0, 0, 1));
    x->Line    = 4u << ((ctr >> 16) & 15);
    x->Granule = 4u << ((ctr >> 24) & 15);
    if (x->Granule < 64 || x->Granule > 2048) x->Granule = 2048;
    if (x->Granule < x->Line) x->Granule = x->Line;
    x->Pa64 = (Rd(x, REG_CAP) >> 24) & 1;
    x->Slots = (Rd(x, REG_CAP) & 31) + 1;
}

static ULONG DirectDir(PDEVEXT x, PSCSI_REQUEST_BLOCK srb)
{
    ULONG64 va = (ULONG64)(ULONG_PTR)srb->DataBuffer;
    ULONG   n = srb->DataTransferLength;
    if (srb->Function != SRB_FUNCTION_EXECUTE_SCSI || !va || !n || n > MAX_XFER) return 0;
    if ((srb->Cdb[0] == 0x28 || srb->Cdb[0] == 0x88) && (x->Mode & MODE_READ) &&
        (srb->SrbFlags & SRB_FLAGS_DATA_IN) && !((va | n) & (x->Granule - 1))) return 2;
    if ((srb->Cdb[0] == 0x2A || srb->Cdb[0] == 0x8A) && (x->Mode & (MODE_WRITE | MODE_TESTWRITE)) &&
        (srb->SrbFlags & SRB_FLAGS_DATA_OUT) && !((va | n) & 3)) return 1;
    return 0;
}

static ULONG DirectPrdt(PDEVEXT x, PSCSI_REQUEST_BLOCK srb, PULONG prdt)
{
    PSTOR_SCATTER_GATHER_LIST sg;
    ULONG   dir = DirectDir(x, srb), i, mask;
    ULONG64 sum = 0;
    if (!dir) return 0;
    if (dir == 1 && !(x->Mode & MODE_WRITE) && *(volatile ULONG64 *)srb->DataBuffer != TEST_MAGIC) return 0;
    mask = dir == 2 ? x->Granule - 1 : 3;
    sg = StorPortGetScatterGatherList(x, srb);
    if (!sg || !sg->NumberOfElements || sg->NumberOfElements > MAX_PRDT) return 0;
    for (i = 0; i < sg->NumberOfElements; i++) {
        ULONG64 a = (ULONG64)sg->List[i].PhysicalAddress.QuadPart;
        ULONG   n = sg->List[i].Length;
        if (!n || ((a | n) & mask) || (!x->Pa64 && (a + n) >> 32)) return 0;
        prdt[4 * i] = (ULONG)a; prdt[4 * i + 1] = (ULONG)(a >> 32); prdt[4 * i + 2] = 0; prdt[4 * i + 3] = n - 1;
        sum += n;
    }
    return sum == srb->DataTransferLength ? sg->NumberOfElements : 0;
}

static BOOLEAN HwBuildIo(PVOID DeviceExtension, PSCSI_REQUEST_BLOCK srb)
{
    PDEVEXT x = (PDEVEXT)DeviceExtension;
    ULONG   dir = DirectDir(x, srb);
    if (dir) CacheOp(x, srb->DataBuffer, srb->DataTransferLength, dir == 2);
    return TRUE;
}

static ULONG UicCmd(PDEVEXT x, ULONG cmd, ULONG a1, ULONG a2, ULONG a3, PULONG out)
{
    ULONG t;
    for (t = 0; t < 1000 && !(Rd(x, REG_HCS) & HCS_UCRDY); t++) StorPortStallExecution(100);
    Wr(x, REG_IS, IS_UCCS);
    Wr(x, REG_UICARG1, a1);
    Wr(x, REG_UICARG2, a2);
    Wr(x, REG_UICARG3, a3);
    Wr(x, REG_UICCMD, cmd);
    for (t = 0; t < 5000; t++) {
        if (Rd(x, REG_IS) & IS_UCCS) {
            Wr(x, REG_IS, IS_UCCS);
            if (out) *out = Rd(x, REG_UICARG3);
            return Rd(x, REG_UICARG2) & 0xFF;
        }
        StorPortStallExecution(100);
    }
    return 0xFFFF;
}
static ULONG DmeSet(PDEVEXT x, ULONG attr, ULONG v) { return UicCmd(x, 0x02, attr << 16, 0, v, NULL); }
static ULONG DmeGet(PDEVEXT x, ULONG attr, BOOLEAN peer)
{
    ULONG v = 0;
    return UicCmd(x, peer ? 0x03 : 0x01, attr << 16, 0, 0, &v) == 0 ? v : 0xFFFFFFFF;
}

#define PA_ACTIVETXDATALANES   0x1560
#define PA_CONNECTEDTXLANES    0x1561
#define PA_TXGEAR              0x1568
#define PA_TXTERMINATION       0x1569
#define PA_HSSERIES            0x156A
#define PA_PWRMODE             0x1571
#define PA_ACTIVERXDATALANES   0x1580
#define PA_CONNECTEDRXLANES    0x1581
#define PA_RXGEAR              0x1583
#define PA_RXTERMINATION       0x1584
#define PA_MAXRXHSGEAR         0x1587
#define PA_PWRMODEUSERDATA0    0x15B0
#define DME_FC0PROTTIMEOUT     0xD041
#define DME_TC0REPLAYTIMEOUT   0xD042
#define DME_AFC0REQTIMEOUT     0xD043
#define IS_UPMS                (1u << 4)
#define HCS_UPMCRS(h)          (((h) >> 8) & 7)

static BOOLEAN SetFastMode(PDEVEXT x)
{
    ULONG txl = DmeGet(x, PA_CONNECTEDTXLANES, FALSE), rxl = DmeGet(x, PA_CONNECTEDRXLANES, FALSE);
    ULONG hg = DmeGet(x, PA_MAXRXHSGEAR, FALSE), dg = DmeGet(x, PA_MAXRXHSGEAR, TRUE);
    ULONG gear, lanes, r = 0, t, hcs;

    Log("link: lanes tx %x rx %x, max HS gear host %x device %x\n", txl, rxl, hg, dg);
    if (txl == 0xFFFFFFFF || rxl == 0xFFFFFFFF || hg == 0xFFFFFFFF || dg == 0xFFFFFFFF) return FALSE;
    gear  = hg < dg ? hg : dg;
    if (gear > 3) gear = 3;
    lanes = txl < rxl ? txl : rxl;
    if (gear == 0 || lanes == 0) return FALSE;

    r |= DmeSet(x, PA_RXGEAR, gear);
    r |= DmeSet(x, PA_ACTIVERXDATALANES, lanes);
    r |= DmeSet(x, PA_RXTERMINATION, 1);
    r |= DmeSet(x, PA_TXGEAR, gear);
    r |= DmeSet(x, PA_ACTIVETXDATALANES, lanes);
    r |= DmeSet(x, PA_TXTERMINATION, 1);
    r |= DmeSet(x, PA_HSSERIES, 2);
    r |= DmeSet(x, PA_PWRMODEUSERDATA0 + 0, 8191);
    r |= DmeSet(x, PA_PWRMODEUSERDATA0 + 1, 65535);
    r |= DmeSet(x, PA_PWRMODEUSERDATA0 + 2, 32767);
    r |= DmeSet(x, PA_PWRMODEUSERDATA0 + 3, 8191);
    r |= DmeSet(x, PA_PWRMODEUSERDATA0 + 4, 65535);
    r |= DmeSet(x, PA_PWRMODEUSERDATA0 + 5, 32767);
    r |= DmeSet(x, DME_FC0PROTTIMEOUT, 8191);
    r |= DmeSet(x, DME_TC0REPLAYTIMEOUT, 65535);
    r |= DmeSet(x, DME_AFC0REQTIMEOUT, 32767);
    if (r != 0) {
        Log("link: setting the HS attributes failed (%x)\n", r);
        return FALSE;
    }
    Wr(x, REG_IS, IS_UPMS);
    r = DmeSet(x, PA_PWRMODE, 0x11);
    for (t = 0; t < 1000 && !(Rd(x, REG_IS) & IS_UPMS); t++) StorPortStallExecution(1000);
    hcs = Rd(x, REG_HCS);
    Wr(x, REG_IS, IS_UPMS);
    Log("link: PA_PWRMODE fast: r %x, UPMS after %u ms, UPMCRS %x -> HS-G%u rate B x%u lanes\n",
        r, t, HCS_UPMCRS(hcs), gear, lanes);
    if (r != 0 || t == 1000 || HCS_UPMCRS(hcs) != 1) return FALSE;
    Log("link: now rx gear %x tx gear %x pwrmode %x\n", DmeGet(x, PA_RXGEAR, FALSE), DmeGet(x, PA_TXGEAR, FALSE),
        DmeGet(x, PA_PWRMODE, FALSE));
    return TRUE;
}

static VOID SetupUtrd(PDEVEXT x, ULONG slot, ULONG dd, BOOLEAN irq, ULONG nprdt)
{
    PULONG  d  = Utrd(x, slot);
    ULONG64 pa = UcdPa(x, slot);
    d[0] = (1u << 28) | (dd << 25) | (irq ? (1u << 24) : 0);
    d[1] = 0;
    d[2] = 0x0F;
    d[3] = 0;
    d[4] = (ULONG)pa;
    d[5] = (ULONG)(pa >> 32);
    d[6] = ((UCD_RSP / 4) << 16) | ((UCD_PRDT - UCD_RSP) / 4);
    d[7] = ((UCD_PRDT / 4) << 16) | nprdt;
}

static ULONG SendPolled(PDEVEXT x, ULONG slot, ULONG timeoutMs)
{
    ULONG t;
    MW_BARRIER();
    Wr(x, REG_UTRLDBR, 1u << slot);
    for (t = 0; t < timeoutMs * 10; t++) {
        if (!(Rd(x, REG_UTRLDBR) & (1u << slot))) {
            MW_BARRIER();
            return Utrd(x, slot)[2] & 0xFF;
        }
        StorPortStallExecution(100);
    }
    Wr(x, REG_UTRLCLR, ~(1u << slot));
    return 0x100;
}

static ULONG NopOut(PDEVEXT x)
{
    PUCHAR c = Ucd(x, INIT_SLOT);
    ULONG  ocs;
    memset(c, 0, UCD_PRDT);
    c[0] = 0x00;
    SetupUtrd(x, INIT_SLOT, 0, FALSE, 0);
    ocs = SendPolled(x, INIT_SLOT, 50);
    Log("NOP OUT: ocs %x resp type %02x response %02x\n", ocs, c[UCD_RSP], c[UCD_RSP + 6]);
    return (ocs == 0 && c[UCD_RSP] == 0x20 && c[UCD_RSP + 6] == 0) ? 0 : 1;
}

static ULONG QueryFlag(PDEVEXT x, UCHAR func, UCHAR opcode, UCHAR idn)
{
    PUCHAR c = Ucd(x, INIT_SLOT);
    ULONG  ocs;
    memset(c, 0, UCD_PRDT);
    c[0] = 0x16;
    c[5] = func;
    c[12] = opcode;
    c[13] = idn;
    SetupUtrd(x, INIT_SLOT, 0, FALSE, 0);
    ocs = SendPolled(x, INIT_SLOT, 100);
    if (ocs != 0 || c[UCD_RSP] != 0x36 || c[UCD_RSP + 6] != 0) {
        Log("query %02x/%02x idn %02x: ocs %x type %02x response %02x\n", func, opcode, idn, ocs, c[UCD_RSP], c[UCD_RSP + 6]);
        return 0xFFFFFFFF;
    }
    return c[UCD_RSP + 23] & 1;
}

static BOOLEAN PolledRead(PDEVEXT x, UCHAR lun, ULONG lba, ULONG n)
{
    PUCHAR  c = Ucd(x, 1);
    PULONG  prdt = (PULONG)(c + UCD_PRDT);
    ULONG64 a = BouncePa(x, 1);
    ULONG   bytes = n * 4096, ocs, tries;

    if (bytes > MAX_XFER) return FALSE;
    for (tries = 0; tries < 5; tries++) {
        memset(c, 0, UCD_PRDT);
        c[0] = 0x01; c[1] = 0x40; c[2] = lun; c[3] = 1;
        PutBe32(c + 12, bytes);
        c[16] = 0x28;
        PutBe32(c + 18, lba);
        c[23] = (UCHAR)(n >> 8); c[24] = (UCHAR)n;
        prdt[0] = (ULONG)a; prdt[1] = (ULONG)(a >> 32); prdt[2] = 0; prdt[3] = bytes - 1;
        SetupUtrd(x, 1, 2, FALSE, 1);
        ocs = SendPolled(x, 1, 500);
        if (ocs == 0 && c[UCD_RSP + 6] == 0 && c[UCD_RSP + 7] == ST_GOOD) return TRUE;
        Log("polled read lun %u lba %x: ocs %x response %02x status %02x sense key %x asc %02x/%02x\n", lun, lba, ocs,
            c[UCD_RSP + 6], c[UCD_RSP + 7], c[UCD_RSP + 36] & 0xF, c[UCD_RSP + 46], c[UCD_RSP + 47]);
        if (ocs != 0 || c[UCD_RSP + 6] != 0 || c[UCD_RSP + 7] != ST_CHECK_COND) return FALSE;
        StorPortStallExecution(10000);
    }
    return FALSE;
}

static BOOLEAN PolledTur(PDEVEXT x, UCHAR lun)
{
    PUCHAR c = Ucd(x, 1);
    ULONG  ocs, tries;
    for (tries = 0; tries < 10; tries++) {
        memset(c, 0, UCD_PRDT);
        c[0] = 0x01; c[2] = lun; c[3] = 1;
        c[16] = 0x00;
        SetupUtrd(x, 1, 0, FALSE, 0);
        ocs = SendPolled(x, 1, 500);
        Log("TUR lun %u: ocs %x response %02x status %02x sense key %x asc %02x/%02x\n", lun, ocs,
            c[UCD_RSP + 6], c[UCD_RSP + 7], c[UCD_RSP + 36] & 0xF, c[UCD_RSP + 46], c[UCD_RSP + 47]);
        if (ocs == 0 && c[UCD_RSP + 6] == 0 && c[UCD_RSP + 7] == ST_GOOD) return TRUE;
        StorPortStallExecution(10000);
    }
    return FALSE;
}

static BOOLEAN NameIs(const UCHAR *e, const char *name)
{
    ULONG i;
    for (i = 0; name[i]; i++) {
        if (e[56 + 2 * i] != (UCHAR)name[i] || e[57 + 2 * i] != 0) return FALSE;
    }
    return e[56 + 2 * i] == 0 && e[57 + 2 * i] == 0;
}

static VOID FindArea(PDEVEXT x)
{
    PUCHAR  b = Bounce(x, 1);
    ULONG64 entLba, udEnd = 0, fiStart = 0;
    ULONG   n, esz, i, blocks, t;
    PUCHAR  r = Ucd(x, 1) + UCD_RSP;
    PULONG  d = Utrd(x, 1);

    x->AreaStart = x->AreaLen = 0;
    PolledTur(x, 0); PolledTur(x, 1); PolledTur(x, AREA_LUN);
    for (t = 0; ; t++) {
        memset(b, 0xA5, 64);
        if (PolledRead(x, AREA_LUN, 1, 1) && memcmp(b, "EFI PART", 8) == 0) break;
        Log("area: try %u: rsp type %02x residual %x utrd %08x %08x, data", t, r[0], Be32(r + 12), d[0], d[2]);
        for (i = 0; i < 16; i++) Log(" %02x", b[i]);
        StorPortStallExecution(20000);
        Log(" / 20 ms later %02x %02x\n", b[0], b[1]);
        if (t == 3) {
            Log("area: no GPT on LUN %u\n", AREA_LUN);
            return;
        }
    }
    Log("area: GPT found on try %u\n", t);
    entLba = *(ULONG64 *)(b + 72); n = *(ULONG *)(b + 80); esz = *(ULONG *)(b + 84);
    blocks = (n * esz + 4095) / 4096;
    if (esz < 128 || n == 0 || n > 256 || blocks > MAX_XFER / 4096 || !PolledRead(x, AREA_LUN, (ULONG)entLba, blocks)) {
        Log("area: bad GPT entries (n %u size %u)\n", n, esz);
        return;
    }
    for (i = 0; i < n; i++) {
        PUCHAR e = b + i * esz;
        if (NameIs(e, "userdata"))  udEnd   = *(ULONG64 *)(e + 40);
        if (NameIs(e, "flashinfo")) fiStart = *(ULONG64 *)(e + 32);
    }
    if (udEnd == 0 || fiStart <= udEnd + 1 + 262144) {
        Log("area: none (userdata end %llx, flashinfo start %llx)\n", udEnd, fiStart);
        return;
    }
    x->AreaStart = udEnd + 1;
    x->AreaLen   = fiStart - x->AreaStart;
    Log("area: LUN %u blocks %llx-%llx (%llu MiB)\n", AREA_LUN, x->AreaStart, fiStart - 1, (x->AreaLen * 4096) >> 20);
}

#define ST_BLOCKS 16
static VOID SelfTest(PDEVEXT x)
{
    PUCHAR  buf = NULL, b = Bounce(x, 1), c = Ucd(x, 1);
    PULONG  prdt = (PULONG)(c + UCD_PRDT);
    ULONG   round, i, bad = 0, used = 0;

    if (!x->Mode || !x->AreaLen) return;
    if (StorPortAllocatePool(x, (ST_BLOCKS + 1) * 4096, 'fUwM', (PVOID *)&buf) != STOR_STATUS_SUCCESS || !buf) {
        x->Mode = 0;
        Log("direct: no memory for the test, off\n");
        return;
    }
    for (round = 0; round < 8 && !bad; round++) {
        ULONG  lba = (ULONG)(x->AreaStart + (round < 2 ? round * ST_BLOCKS : (x->AreaLen / 9) * round)), ocs;
        PUCHAR d = (PUCHAR)(((ULONG_PTR)buf + 4095) & ~(ULONG_PTR)4095);
        if (!PolledRead(x, AREA_LUN, lba, ST_BLOCKS)) { bad = 1; break; }
        memset(d, 0x5A + round, ST_BLOCKS * 4096);
        CacheOp(x, d, ST_BLOCKS * 4096, TRUE);
        memset(c, 0, UCD_PRDT);
        c[0] = 0x01; c[1] = 0x40; c[2] = AREA_LUN; c[3] = 1;
        PutBe32(c + 12, ST_BLOCKS * 4096);
        c[16] = 0x28;
        PutBe32(c + 18, lba);
        c[24] = ST_BLOCKS;
        for (i = 0; i < ST_BLOCKS; i++) {
            ULONG64 a = (ULONG64)MmGetPhysicalAddress(d + i * 4096).QuadPart;
            if (!x->Pa64 && (a >> 32)) bad = 2;
            prdt[4 * i] = (ULONG)a; prdt[4 * i + 1] = (ULONG)(a >> 32); prdt[4 * i + 2] = 0; prdt[4 * i + 3] = 4095;
        }
        if (bad) break;
        SetupUtrd(x, 1, 2, FALSE, ST_BLOCKS);
        ocs = SendPolled(x, 1, 500);
        CacheOp(x, d, ST_BLOCKS * 4096, TRUE);
        if (ocs != 0 || c[UCD_RSP + 6] != 0 || c[UCD_RSP + 7] != ST_GOOD) { bad = 3; break; }
        for (i = 0; i < ST_BLOCKS * 512; i++) {
            ULONG64 v = ((volatile ULONG64 *)b)[i];
            if (v != ((PULONG64)d)[i]) { bad = 4; break; }
            if (v) used++;
        }
    }
    StorPortFreePool(x, buf);
    Wr(x, REG_IS, IE_RUN);
    if (bad || !used) x->Mode = 0;
    Log("direct: self test %s (reason %u, round %u, %u words compared with data), mode %u\n",
        bad || !used ? "FAILED, off" : "ok", bad, round, used, x->Mode);
}

static VOID ReadMode(PDEVEXT x)
{
    ULONG  len = sizeof(ULONG);
    PUCHAR p = StorPortAllocateRegistryBuffer(x, &len);
    x->Mode = MODE_DEFAULT;
    if (p) {
        ULONG n = sizeof(ULONG);
        if (StorPortRegistryRead(x, (PUCHAR)"MwMode", 1, MINIPORT_REG_DWORD, p, &n) && n == sizeof(ULONG)) x->Mode = *(PULONG)p & 15;
        StorPortFreeRegistryBuffer(x, p);
    }
    if (x->DumpMode) x->Mode = 0;
}

static BOOLEAN CdbRange(const UCHAR *cdb, ULONG64 *lba, ULONG64 *cnt)
{
    switch (cdb[0]) {
    case 0x28: case 0x2A: case 0x2E: case 0x2F:
        *lba = Be32(cdb + 2); *cnt = ((ULONG)cdb[7] << 8) | cdb[8];
        return TRUE;
    case 0x88: case 0x8A: case 0x8E: case 0x8F:
        *lba = ((ULONG64)Be32(cdb + 2) << 32) | Be32(cdb + 6); *cnt = Be32(cdb + 10);
        return TRUE;
    default:
        return FALSE;
    }
}

static BOOLEAN CdbAllowed(const UCHAR *cdb, UCHAR len)
{
    switch (cdb[0]) {
    case 0x00: case 0x03: case 0x12: case 0x1A: case 0x1B:
        return len >= 6;
    case 0x25: case 0x28: case 0x2A: case 0x2E: case 0x2F:
    case 0x35: case 0x4D: case 0x5A:
        return len >= 10;
    case 0x88: case 0x8A: case 0x8E: case 0x8F: case 0x91:
        return len >= 16;
    case 0x9E:
        return len >= 16 && (cdb[1] & 0x1F) == 0x10;
    default:
        return FALSE;
    }
}

static VOID MapCdb(PDEVEXT x, UCHAR *cdb)
{
    ULONG64 lba, cnt;
    if (!CdbRange(cdb, &lba, &cnt)) return;
    lba += x->AreaStart;
    if (cdb[0] < 0x80) {
        PutBe32(cdb + 2, (ULONG)lba);
    } else {
        PutBe32(cdb + 2, (ULONG)(lba >> 32)); PutBe32(cdb + 6, (ULONG)lba);
    }
}

static VOID LinkSleep(PDEVEXT x, BOOLEAN on)
{
    ULONG t;
    if (on) {
        if ((Rd(x, REG_CAP) & CAP_AUTOH8) && !x->DumpMode && !(x->Mode & MODE_NOSLEEP)) Wr(x, REG_AHIT, AHIT_10MS);
        Log("link sleep: AHIT %08x\n", Rd(x, REG_AHIT));
        return;
    }
    if (Rd(x, REG_AHIT) == 0) return;
    Wr(x, REG_AHIT, 0);
    for (t = 0; t < 200 && !(Rd(x, REG_HCS) & HCS_DP); t++) StorPortStallExecution(50);
    Log("link sleep off: HCS %08x after %u us\n", Rd(x, REG_HCS), t * 50);
}

static BOOLEAN HostBringUp(PDEVEXT x, BOOLEAN fast)
{
    ULONG t, r, i, f;

    Log("bring-up: CAP %08x VER %08x HCE %08x HCS %08x\n", Rd(x, REG_CAP), Rd(x, REG_VER), Rd(x, REG_HCE), Rd(x, REG_HCS));
    Wr(x, REG_IE, 0);
    LinkSleep(x, FALSE);
    Wr(x, REG_HCE, 0);
    for (t = 0; t < 100 && (Rd(x, REG_HCE) & 1); t++) StorPortStallExecution(100);
    Wr(x, REG_HCE, 1);
    for (t = 0; t < 1000; t++) {
        if ((Rd(x, REG_HCE) & 1) && (Rd(x, REG_HCS) & HCS_UCRDY)) break;
        StorPortStallExecution(100);
    }
    Log("host enable: HCE %08x HCS %08x\n", Rd(x, REG_HCE), Rd(x, REG_HCS));
    if (!(Rd(x, REG_HCS) & HCS_UCRDY)) return FALSE;

    Log("TX LCC off: %x %x\n", DmeSet(x, 0x155E, 0), DmeSet(x, 0x155F, 0));
    for (i = 0; i < 3; i++) {
        r = UicCmd(x, 0x16, 0, 0, 0, NULL);
        Log("link startup %u: r %x HCS %08x IS %08x\n", i, r, Rd(x, REG_HCS), Rd(x, REG_IS));
        if (Rd(x, REG_HCS) & HCS_DP) break;
    }
    if (!(Rd(x, REG_HCS) & HCS_DP)) return FALSE;
    Wr(x, REG_IS, 0xFFFFFFFF);

    memset(x->Unc, 0, UNC_SIZE);
    Wr(x, REG_UTRLBA,   (ULONG)(x->UncPa + OFF_UTRL));
    Wr(x, REG_UTRLBAU,  (ULONG)((x->UncPa + OFF_UTRL) >> 32));
    Wr(x, REG_UTMRLBA,  (ULONG)(x->UncPa + OFF_UTMRL));
    Wr(x, REG_UTMRLBAU, (ULONG)((x->UncPa + OFF_UTMRL) >> 32));
    Wr(x, REG_UTRLRSR, 1);
    Wr(x, REG_UTMRLRSR, 1);
    Log("lists at %llx: HCS %08x\n", x->UncPa, Rd(x, REG_HCS));

    for (i = 0; i < 10 && NopOut(x) != 0; i++) StorPortStallExecution(10000);
    if (i == 10) return FALSE;

    f = QueryFlag(x, 0x81, 0x06, 0x01);
    Log("set fDeviceInit: %x\n", f);
    for (t = 0; t < 1500; t++) {
        f = QueryFlag(x, 0x01, 0x05, 0x01);
        if (f == 0) break;
        StorPortStallExecution(1000);
    }
    Log("fDeviceInit cleared after %u ms (value %x)\n", t, f);
    if (f != 0) return FALSE;

    if (fast) {
        if (!SetFastMode(x)) return FALSE;
        for (i = 0; i < 10 && NopOut(x) != 0; i++) StorPortStallExecution(10000);
        if (i == 10) {
            Log("link: no NOP IN after the gear change\n");
            return FALSE;
        }
    }

    Wr(x, REG_IS, 0xFFFFFFFF);
    Wr(x, REG_IE, IE_RUN);
    return TRUE;
}

static BOOLEAN HwPassiveInit(PVOID DeviceExtension)
{
    PDEVEXT x = (PDEVEXT)DeviceExtension;
    x->Ready = HostBringUp(x, TRUE);
    if (!x->Ready) {
        Log("high-speed bring-up failed - again in the slow mode\n");
        x->Ready = HostBringUp(x, FALSE);
    }
    if (x->Ready) {
        FindArea(x);
        SelfTest(x);
        LinkSleep(x, TRUE);
    }
    Log("ready: %u\n", x->Ready);
    if (x->Ready) {
        StorPortNotification(BusChangeDetected, x, 0);
    }
    return TRUE;
}

static ULONG HwFindAdapter(PVOID DeviceExtension, PVOID HwContext, PVOID BusInformation, PCHAR ArgumentString,
                           PPORT_CONFIGURATION_INFORMATION ConfigInfo, PBOOLEAN Reserved3)
{
    PDEVEXT          x = (PDEVEXT)DeviceExtension;
    PACCESS_RANGE    ar;
    ULONG            len = UNC_SIZE;
    STOR_PHYSICAL_ADDRESS pa;
    UNREFERENCED_PARAMETER(HwContext); UNREFERENCED_PARAMETER(BusInformation);
    UNREFERENCED_PARAMETER(ArgumentString); UNREFERENCED_PARAMETER(Reserved3);

    LogInit();
    Log("MwUfs: FindAdapter, %u access ranges, interface %u\n", ConfigInfo->NumberOfAccessRanges, ConfigInfo->AdapterInterfaceType);
    if (ConfigInfo->NumberOfAccessRanges < 1) return SP_RETURN_BAD_CONFIG;
    ar = &(*ConfigInfo->AccessRanges)[0];
    x->Regs = (PUCHAR)StorPortGetDeviceBase(x, ConfigInfo->AdapterInterfaceType, ConfigInfo->SystemIoBusNumber,
                                            ar->RangeStart, ar->RangeLength, (BOOLEAN)!ar->RangeInMemory);
    Log("regs %llx len %x -> %llx\n", (ULONG64)ar->RangeStart.QuadPart, ar->RangeLength, (ULONG64)(ULONG_PTR)x->Regs);
    if (x->Regs == NULL) return SP_RETURN_ERROR;

    ConfigInfo->MaximumTransferLength       = MAX_XFER;
    ConfigInfo->NumberOfPhysicalBreaks      = MAX_XFER / 4096;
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
    ConfigInfo->SynchronizationModel        = StorSynchronizeHalfDuplex;
    ConfigInfo->InitiatorBusId[0]           = 1;

    x->DumpMode = ConfigInfo->DumpMode != 0;
    CacheInfo(x);
    ReadMode(x);
    Log("direct: mode %u, cache line %u, granule %u, 64-bit %u, dump %u\n", x->Mode, x->Line, x->Granule, x->Pa64, x->DumpMode);

    x->Unc = (PUCHAR)StorPortGetUncachedExtension(x, ConfigInfo, UNC_SIZE);
    if (x->Unc == NULL) { Log("no uncached extension\n"); return SP_RETURN_ERROR; }
    pa = StorPortGetPhysicalAddress(x, NULL, x->Unc, &len);
    x->UncPa = (ULONG64)pa.QuadPart;
    Log("uncached %llx pa %llx (contiguous %x)\n", (ULONG64)(ULONG_PTR)x->Unc, x->UncPa, len);
    return SP_RETURN_FOUND;
}

static BOOLEAN HwInitialize(PVOID DeviceExtension)
{
    return StorPortEnablePassiveInitialization(DeviceExtension, HwPassiveInit);
}

static VOID CompleteSlot(PDEVEXT x, ULONG slot)
{
    PSCSI_REQUEST_BLOCK srb = x->Srb[slot];
    PUCHAR rsp = Ucd(x, slot) + UCD_RSP;
    ULONG  ocs = Utrd(x, slot)[2] & 0xFF;
    BOOLEAN direct = (x->Direct >> slot) & 1;

    x->Srb[slot] = NULL;
    x->Busy &= ~(1u << slot);
    x->Direct &= ~(1u << slot);
    if (srb == NULL) return;
    if (direct && (srb->SrbFlags & SRB_FLAGS_DATA_IN)) CacheOp(x, srb->DataBuffer, srb->DataTransferLength, TRUE);
    if (!direct && ocs == 0 && rsp[6] == 0 && (srb->SrbFlags & SRB_FLAGS_DATA_IN) && srb->DataBuffer && srb->DataTransferLength) {
        ULONG residual = Be32(rsp + 12);
        ULONG n = residual < srb->DataTransferLength ? srb->DataTransferLength - residual : 0;
        memcpy(srb->DataBuffer, Bounce(x, slot), n);
        if (rsp[7] == ST_GOOD && x->AreaLen) {
            PUCHAR  d = (PUCHAR)srb->DataBuffer;
            ULONG64 last = x->AreaLen - 1;
            if (srb->Cdb[0] == 0x25 && n >= 8) {
                PutBe32(d, last > 0xFFFFFFFEull ? 0xFFFFFFFF : (ULONG)last);
            } else if (srb->Cdb[0] == 0x9E && n >= 16) {
                PutBe32(d, (ULONG)(last >> 32)); PutBe32(d + 4, (ULONG)last);
                d[14] &= 0x3F;
            }
        }
    }
    if (x->IoLog < IO_LOG_MAX) {
        x->IoLog++;
        Log("  done slot %u lun %u cdb %02x: ocs %x resp %02x status %02x residual %x sense key %x asc %02x/%02x\n",
            slot, srb->Lun, srb->Cdb[0], ocs, rsp[6], rsp[7], Be32(rsp + 12), rsp[34 + 2] & 0xF, rsp[34 + 12], rsp[34 + 13]);
        if (srb->DataBuffer && (srb->SrbFlags & SRB_FLAGS_DATA_IN) && srb->Cdb[0] != 0x28 && srb->Cdb[0] != 0x88) {
            PUCHAR b = (PUCHAR)srb->DataBuffer;
            ULONG  i, n = srb->DataTransferLength < 48 ? srb->DataTransferLength : 48;
            Log("    data:");
            for (i = 0; i < n; i++) Log(" %02x", b[i]);
            Log("\n");
        }
    }
    if (srb->Cdb[0] == 0xA0) {
        srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
        StorPortNotification(RequestComplete, x, srb);
        return;
    }

    if (ocs != 0) {
        Log("slot %u cdb %02x: OCS %x\n", slot, srb->Cdb[0], ocs);
        srb->SrbStatus = SRB_STATUS_ERROR;
    } else if (rsp[6] != 0) {
        Log("slot %u cdb %02x: response %02x\n", slot, srb->Cdb[0], rsp[6]);
        srb->SrbStatus = SRB_STATUS_ERROR;
    } else {
        UCHAR status = rsp[7];
        srb->ScsiStatus = status;
        if (status == ST_GOOD) {
            ULONG residual = Be32(rsp + 12);
            srb->SrbStatus = SRB_STATUS_SUCCESS;
            if (residual && residual <= srb->DataTransferLength) {
                srb->DataTransferLength -= residual;
                srb->SrbStatus = SRB_STATUS_DATA_OVERRUN;
            }
        } else if (status == ST_CHECK_COND) {
            ULONG senseLen = ((ULONG)rsp[32] << 8) | rsp[33];
            srb->SrbStatus = SRB_STATUS_ERROR;
            if (srb->SenseInfoBuffer && srb->SenseInfoBufferLength && senseLen) {
                if (senseLen > srb->SenseInfoBufferLength) senseLen = srb->SenseInfoBufferLength;
                if (senseLen > 18) senseLen = 18;
                memcpy(srb->SenseInfoBuffer, rsp + 34, senseLen);
                srb->SenseInfoBufferLength = (UCHAR)senseLen;
                srb->SrbStatus |= SRB_STATUS_AUTOSENSE_VALID;
            }
        } else if (status == ST_BUSY || status == ST_QUEUE_FULL) {
            srb->SrbStatus = SRB_STATUS_BUSY;
        } else {
            srb->SrbStatus = SRB_STATUS_ERROR;
        }
    }
    CountIo(srb->Cdb[0], srb->DataTransferLength, srb->SrbStatus == SRB_STATUS_SUCCESS || srb->SrbStatus == SRB_STATUS_DATA_OVERRUN);
    StorPortNotification(RequestComplete, x, srb);
}

static BOOLEAN HwInterrupt(PVOID DeviceExtension)
{
    PDEVEXT x = (PDEVEXT)DeviceExtension;
    ULONG   is = Rd(x, REG_IS), done, slot;
    if (!(is & IE_RUN)) return FALSE;
    Wr(x, REG_IS, is);
    if (is & (IS_ERRORS | IS_UE)) Log("IS %08x\n", is);
    done = x->Busy & ~Rd(x, REG_UTRLDBR);
    MW_BARRIER();
    for (slot = 1; slot < NSLOTS; slot++) {
        if (done & (1u << slot)) CompleteSlot(x, slot);
    }
    return TRUE;
}

static BOOLEAN StartScsi(PDEVEXT x, PSCSI_REQUEST_BLOCK srb)
{
    PUCHAR c;
    PULONG prdt;
    ULONG  slot, n = 0, dd = 0, direct = 0;

    if (DirectDir(x, srb)) {
        for (slot = x->Slots - 1; slot > NBOUNCE && (x->Busy & (1u << slot)); slot--) {}
        if (slot > NBOUNCE) direct = DirectPrdt(x, srb, (PULONG)(Ucd(x, slot) + UCD_PRDT));
    }
    if (!direct) for (slot = 1; slot <= NBOUNCE && (x->Busy & (1u << slot)); slot++) {}
    if (!direct && slot > NBOUNCE) {
        srb->SrbStatus = SRB_STATUS_BUSY;
        StorPortNotification(RequestComplete, x, srb);
        return TRUE;
    }

    c = Ucd(x, slot);
    memset(c, 0, UCD_PRDT);
    c[0] = 0x01;
    if (srb->SrbFlags & SRB_FLAGS_DATA_IN)  { c[1] = 0x40; dd = 2; }
    if (srb->SrbFlags & SRB_FLAGS_DATA_OUT) { c[1] = 0x20; dd = 1; }
    c[2] = AREA_LUN;
    c[3] = (UCHAR)slot;
    PutBe32(c + 12, dd ? srb->DataTransferLength : 0);
    memcpy(c + 16, srb->Cdb, srb->CdbLength > 16 ? 16 : srb->CdbLength);
    MapCdb(x, c + 16);

    if (dd && srb->DataTransferLength) {
        ULONG64 a = BouncePa(x, slot);
        if (srb->DataTransferLength > MAX_XFER || srb->DataBuffer == NULL) {
            Log("bad transfer: len %u buffer %llx\n", srb->DataTransferLength, (ULONG64)(ULONG_PTR)srb->DataBuffer);
            srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
            StorPortNotification(RequestComplete, x, srb);
            return TRUE;
        }
        if (direct) {
            n = direct;
        } else {
        if (dd == 1) {
            memcpy(Bounce(x, slot), srb->DataBuffer, srb->DataTransferLength);
        }
        prdt = (PULONG)(c + UCD_PRDT);
        prdt[0] = (ULONG)a;
        prdt[1] = (ULONG)(a >> 32);
        prdt[2] = 0;
        prdt[3] = srb->DataTransferLength - 1;
        n = 1;
        }
    } else {
        dd = 0;
        c[1] = 0;
    }

    SetupUtrd(x, slot, dd, TRUE, n);
    x->Srb[slot] = srb;
    x->Busy |= 1u << slot;
    if (direct) x->Direct |= 1u << slot;
    if (g_Log) CNT(direct ? 5 : 6)++;
    MW_BARRIER();
    Wr(x, REG_UTRLDBR, 1u << slot);
    return TRUE;
}

static BOOLEAN HwStartIo(PVOID DeviceExtension, PSCSI_REQUEST_BLOCK srb)
{
    PDEVEXT x = (PDEVEXT)DeviceExtension;

    switch (srb->Function) {
    case SRB_FUNCTION_EXECUTE_SCSI:
        if (x->IoLog < IO_LOG_MAX) {
            Log("io lun %u cdb %02x len %u ready %u\n", srb->Lun, srb->Cdb[0], srb->DataTransferLength, x->Ready);
        }
        if (!x->Ready) {
            srb->SrbStatus = SRB_STATUS_NO_DEVICE;
            break;
        }
        if (srb->PathId != 0 || srb->TargetId != 0 || srb->Lun != 0 || x->AreaLen == 0) {
            srb->SrbStatus = SRB_STATUS_SELECTION_TIMEOUT;
            break;
        }
        {
            ULONG64 lba, cnt, last = x->AreaLen - 1;
            if (!CdbAllowed(srb->Cdb, srb->CdbLength)) {
                srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
                break;
            }
            if (CdbRange(srb->Cdb, &lba, &cnt) && (lba > last || cnt > x->AreaLen - lba)) {
                Log("refused cdb %02x lba %llx cnt %llx outside the area\n", srb->Cdb[0], lba, cnt);
                srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
                break;
            }
            return StartScsi(x, srb);
        }
        break;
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

static BOOLEAN HwResetBus(PVOID DeviceExtension, ULONG PathId)
{
    PDEVEXT x = (PDEVEXT)DeviceExtension;
    ULONG   slot;
    Log("reset bus %u, busy %08x DBR %08x\n", PathId, x->Busy, Rd(x, REG_UTRLDBR));
    for (slot = 1; slot < NSLOTS; slot++) {
        if (x->Busy & (1u << slot)) {
            Wr(x, REG_UTRLCLR, ~(1u << slot));
            x->Srb[slot] = NULL;
        }
    }
    x->Busy = x->Direct = 0;
    StorPortCompleteRequest(x, (UCHAR)PathId, SP_UNTAGGED, SP_UNTAGGED, SRB_STATUS_BUS_RESET);
    return TRUE;
}

static SCSI_ADAPTER_CONTROL_STATUS HwAdapterControl(PVOID DeviceExtension, SCSI_ADAPTER_CONTROL_TYPE Type, PVOID Parameters)
{
    PDEVEXT x = (PDEVEXT)DeviceExtension;
    if (Type == ScsiQuerySupportedControlTypes) {
        PSCSI_SUPPORTED_CONTROL_TYPE_LIST l = (PSCSI_SUPPORTED_CONTROL_TYPE_LIST)Parameters;
        if (l->MaxControlType > ScsiQuerySupportedControlTypes) l->SupportedTypeList[ScsiQuerySupportedControlTypes] = TRUE;
        if (l->MaxControlType > ScsiStopAdapter)               l->SupportedTypeList[ScsiStopAdapter] = TRUE;
        if (l->MaxControlType > ScsiRestartAdapter)            l->SupportedTypeList[ScsiRestartAdapter] = TRUE;
        return ScsiAdapterControlSuccess;
    }
    if (Type == ScsiStopAdapter) {
        Wr(x, REG_IE, 0);
        LinkSleep(x, FALSE);
        return ScsiAdapterControlSuccess;
    }
    if (Type == ScsiRestartAdapter) {
        if (x->Ready) { Wr(x, REG_IE, IE_RUN); LinkSleep(x, TRUE); }
        return ScsiAdapterControlSuccess;
    }
    return ScsiAdapterControlUnsuccessful;
}

__declspec(dllimport) BOOLEAN KeRegisterBugCheckCallback(PVOID Record, PVOID Routine, PVOID Buffer, ULONG Length, PUCHAR Component);
typedef struct { USHORT Length, MaximumLength; PWSTR Buffer; } MW_USTR;
__declspec(dllimport) PVOID   MmGetSystemRoutineAddress(MW_USTR *Name);
__declspec(dllimport) PVOID   RtlPcToFileHeader(PVOID PcValue, PVOID *BaseOfImage);
__declspec(dllimport) BOOLEAN MmIsAddressValid(PVOID Va);

static ULONG64     g_BcRecord[16];
static PULONG_PTR  g_KiBugCheckData;

typedef struct MW_LIST { struct MW_LIST *Flink, *Blink; } MW_LIST, *PMW_LIST;
static PMW_LIST g_PsLoadedModuleList;
static char        g_ModBuf[40];

static const char *ModName(PUCHAR base)
{
    PMW_LIST e;
    ULONG       n = 0;
    if (!g_PsLoadedModuleList || !MmIsAddressValid(g_PsLoadedModuleList)) return "?";
    for (e = g_PsLoadedModuleList->Flink; e != g_PsLoadedModuleList && n < 500; e = e->Flink, n++) {
        PUCHAR ent = (PUCHAR)e;
        if (!MmIsAddressValid(ent) || !MmIsAddressValid(ent + 0x68)) break;
        if (*(PUCHAR *)(ent + 0x30) == base) {
            USHORT len = *(PUSHORT)(ent + 0x58) / 2, i;
            PWCHAR w = *(PWCHAR *)(ent + 0x60);
            if (!MmIsAddressValid(w)) return "?";
            for (i = 0; i < len && i < sizeof(g_ModBuf) - 1; i++) g_ModBuf[i] = (char)w[i];
            g_ModBuf[i] = 0;
            return g_ModBuf;
        }
    }
    return "?";
}

static VOID LogCode(const char *what, PULONG64 p, ULONG n)
{
    ULONG i, shown = 0;
    PVOID base;
    for (i = 0; i < n && shown < 120; i++) {
        if (!MmIsAddressValid(p + i)) break;
        if (p[i] >= 0xFFFF000000000000ull && RtlPcToFileHeader((PVOID)p[i], &base)) {
            shown++;
            Log("  %s+%x: %llx = %s+%x\n", what, i * 8, p[i], ModName((PUCHAR)base), (ULONG)(p[i] - (ULONG64)base));
        }
    }
}

static VOID BugCheckLog(PVOID Buffer, ULONG Length)
{
    PULONG64 tf;
    ULONG    i, stacks = 0;
    UNREFERENCED_PARAMETER(Buffer); UNREFERENCED_PARAMETER(Length);
    if (!g_KiBugCheckData) { Log("BUGCHECK (no KiBugCheckData)\n"); return; }
    Log("BUGCHECK %x (%llx, %llx, %llx, %llx)\n", (ULONG)g_KiBugCheckData[0], (ULONG64)g_KiBugCheckData[1],
        (ULONG64)g_KiBugCheckData[2], (ULONG64)g_KiBugCheckData[3], (ULONG64)g_KiBugCheckData[4]);
    for (i = 1; i <= 4; i++) {
        tf = (PULONG64)g_KiBugCheckData[i];
        if ((ULONG64)tf < 0xFFFF000000000000ull || !MmIsAddressValid(tf)) continue;
        Log(" param %u points to memory:\n", i);
        {
            ULONG j;
            for (j = 0; j < 0x34; j += 4) {
                Log("  raw+%03x: %llx %llx %llx %llx\n", j * 8, tf[j], tf[j + 1], tf[j + 2], tf[j + 3]);
            }
        }
        LogCode("p", tf, 0x60);
        {
            ULONG j;
            PVOID base;
            for (j = 0; j < 0x60 && stacks < 4; j++) {
                ULONG64 v = tf[j] & ~7ull;
                if (v < 0xFFFF000000000000ull || !MmIsAddressValid((PVOID)v) || RtlPcToFileHeader((PVOID)v, &base)) continue;
                if (v - (ULONG64)tf < 0x1000 || (ULONG64)tf - v < 0x1000) continue;
                stacks++;
                {
                    ULONG64 s = v, k;
                    for (k = 0; k < 4 && !MmIsAddressValid((PVOID)s); k++) s = (s & ~0xFFFull) + 0x1000;
                    Log(" p+%x -> %llx, scanning from %llx:\n", j * 8, v, s);
                    LogCode("s", (PULONG64)s, 0x800);
                }
            }
        }
    }
    Log("BUGCHECK end\n");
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
    h.HwBuildIo                = HwBuildIo;
    h.HwInterrupt              = HwInterrupt;
    h.HwFindAdapter            = HwFindAdapter;
    h.HwResetBus               = HwResetBus;
    h.HwAdapterControl         = HwAdapterControl;
    h.DeviceExtensionSize      = sizeof(DEVEXT);
    h.NumberOfAccessRanges     = 1;
    h.MapBuffers               = STOR_MAP_ALL_BUFFERS_INCLUDING_READ_WRITE;
    h.NeedPhysicalAddresses    = TRUE;
    h.TaggedQueuing            = TRUE;
    h.AutoRequestSense         = TRUE;
    h.MultipleRequestPerLu     = TRUE;
    LogInit();
    {
        MW_USTR n;
        static WCHAR name[] = L"KiBugCheckData";
        n.Buffer = name; n.Length = sizeof(name) - sizeof(WCHAR); n.MaximumLength = sizeof(name);
        g_KiBugCheckData = (PULONG_PTR)MmGetSystemRoutineAddress(&n);
        {
            static WCHAR ml[] = L"PsLoadedModuleList";
            PVOID base = NULL;
            n.Buffer = ml; n.Length = sizeof(ml) - sizeof(WCHAR); n.MaximumLength = sizeof(ml);
            g_PsLoadedModuleList = (PMW_LIST)MmGetSystemRoutineAddress(&n);
            RtlPcToFileHeader((PVOID)(ULONG_PTR)DriverEntry, &base);
            Log("MwUfs.sys at %llx, PsLoadedModuleList %llx\n", (ULONG64)(ULONG_PTR)base, (ULONG64)(ULONG_PTR)g_PsLoadedModuleList);
        }
        Log("bugcheck log: %u (KiBugCheckData %llx)\n",
            KeRegisterBugCheckCallback(g_BcRecord, (PVOID)(ULONG_PTR)BugCheckLog, NULL, 0, (PUCHAR)"MwUfs"), (ULONG64)(ULONG_PTR)g_KiBugCheckData);
    }
    st = StorPortInitialize(DriverObject, RegistryPath, &h, NULL);
    Log("MwUfs: StorPortInitialize %08x\n", st);
    return st;
}
