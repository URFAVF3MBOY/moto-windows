#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include <bthxddi.h>
#include <ntstrsafe.h>

NTSYSAPI ULONG NTAPI RtlRandomEx(PULONG Seed);

#define B_IER      0x04
#define B_DMA_EN   0x4C
#define B_WAK      0x64
#define D_FLAG     0x00
#define D_INT_EN   0x04
#define D_EN       0x08
#define D_RST      0x0C
#define D_STOP     0x10
#define D_FLUSH    0x14
#define D_ADDR     0x1C
#define D_LEN      0x24
#define D_THRE     0x28
#define D_WPT      0x2C
#define D_RPT      0x30
#define D_LEFT     0x40
#define D_ADDR_H   0x54
#define D_WRAP     0x10000u
#define RING       8192u

#define PERI_PA    0x11036000ULL
#define PERI_STA   0x10
#define PERI_CLR   0x2C
#define PERI_CLK   ((1u << 9) | (1u << 28))

#define CH_HCI     0
#define CH_WMT     4
#define MAX_PKT    2048
#define WINDOW     6
#define QBYTES     32768

typedef struct { ULONG Head, Bytes; UCHAR Data[QBYTES]; } PKTQ;

typedef struct {
    WDFDEVICE    Device, Child;
    WDFINTERRUPT Interrupt;
    WDFSPINLOCK  Lock;
    PUCHAR       Btif, Dma, Peri;
    SIZE_T       BtifLen, DmaLen;
    PUCHAR       TxRing, RxRing;
    PHYSICAL_ADDRESS TxPa, RxPa;
    PETHREAD     Thread;
    KEVENT       Stop, Reply;
    BOOLEAN      Running, Open, Logging, Storm;
    ULONG        Empty;
    ULONG        Generation;

    UCHAR        TxSeq, Acked, RxSeq;
    ULONG64      LastIo, Stalled;
    ULONG        TxWpt;
    UCHAR        Hdr[4];
    ULONG        HdrN, FrmN, FrmLen;
    UCHAR        Frm[4096 + 2];
    ULONG        PktN, PktLen;
    UCHAR        Pkt[MAX_PKT];
    UCHAR        ReplyCh;
    ULONG        ReplyLen;
    UCHAR        ReplyBuf[300];
    PKTQ         Events, Acl;
    ULONG        Sent, Received, Dropped, BadFrames;
    UCHAR        TxBuf[MAX_PKT + 8];
} BT, *PBT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(BT, BtGet)

typedef struct { PBT Bt; WDFQUEUE Reads[2], Writes; volatile LONG Serving[2], Pumping; } KID, *PKID;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(KID, KidGet)

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD BtAdd;
static EVT_WDF_DEVICE_PREPARE_HARDWARE BtPrepare;
static EVT_WDF_DEVICE_RELEASE_HARDWARE BtRelease;
static EVT_WDF_DEVICE_SELF_MANAGED_IO_INIT BtStart;
static EVT_WDF_DEVICE_SELF_MANAGED_IO_SUSPEND BtStopIo;
static EVT_WDF_INTERRUPT_ISR BtIsr;
static EVT_WDF_INTERRUPT_DPC BtDpc;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL KidIoctl;
static KSTART_ROUTINE BtThread;

static char  g_Log[32768];
static volatile LONG g_LogN;
static LONG  g_LogDone;

static void Log(const char *fmt, ...)
{
    char s[200];
    size_t n = 0;
    LONG at;
    va_list a;
    va_start(a, fmt);
    RtlStringCbVPrintfA(s, sizeof(s), fmt, a);
    va_end(a);
    RtlStringCbLengthA(s, sizeof(s), &n);
    at = InterlockedExchangeAdd(&g_LogN, (LONG)n);
    if (at >= 0 && at + n < sizeof(g_Log)) {
        RtlCopyMemory(g_Log + at, s, n);
    } else {
        InterlockedExchangeAdd(&g_LogN, -(LONG)n);
    }
}

static void LogHex(const char *what, const UCHAR *p, ULONG n)
{
    char s[3 * 24 + 1];
    ULONG i;
    s[0] = 0;
    for (i = 0; i < n && i < 24; i++) {
        RtlStringCbPrintfA(s + 3 * i, 4, "%02x ", p[i]);
    }
    Log("%s [%u] %s\r\n", what, n, s);
}

static void LogWrite(PBT bt)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\SystemRoot\\Temp\\mwbt.log");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE f;
    LONG n = g_LogN;
    if (!bt->Logging || n == g_LogDone) {
        return;
    }
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&f, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
        ZwWriteFile(f, NULL, NULL, NULL, &io, g_Log, n, NULL, NULL);
        ZwClose(f);
        g_LogDone = n;
    }
}

static ULONG Rd(PUCHAR base, ULONG off) { ULONG v = READ_REGISTER_NOFENCE_ULONG((PULONG)(base + off)); KeMemoryBarrier(); return v; }
static void  Wr(PUCHAR base, ULONG off, ULONG v) { KeMemoryBarrier(); WRITE_REGISTER_NOFENCE_ULONG((PULONG)(base + off), v); KeMemoryBarrier(); }
#define TXC(bt) ((bt)->Dma)
#define RXC(bt) ((bt)->Dma + 0x80)

static ULONG64 NowUs(void)
{
    LARGE_INTEGER f, c = KeQueryPerformanceCounter(&f);
    return (ULONG64)c.QuadPart * 1000000 / (ULONG64)f.QuadPart;
}

static BOOLEAN ChanStart(PUCHAR c, PHYSICAL_ADDRESS pa, ULONG thre)
{
    ULONG i;
    Wr(c, D_INT_EN, 0);
    Wr(c, D_RST, 1);
    for (i = 0; i < 100 && (Rd(c, D_EN) & 1); i++) {
        KeStallExecutionProcessor(10);
    }
    if (Rd(c, D_EN) & 1) {
        Wr(c, D_RST, 2);
        Wr(c, D_RST, 0);
        if (Rd(c, D_EN) & 1) {
            return FALSE;
        }
    }
    Wr(c, D_ADDR, pa.LowPart);
    Wr(c, D_ADDR_H, (ULONG)pa.HighPart);
    Wr(c, D_LEN, RING);
    Wr(c, D_WPT, 0);
    Wr(c, D_RPT, 0);
    Wr(c, D_THRE, thre);
    Wr(c, D_FLAG, 3);
    Wr(c, D_EN, 1);
    return Rd(c, D_ADDR) == pa.LowPart && Rd(c, D_LEN) == RING;
}

static void LinkStop(PBT bt)
{
    ULONG i, c;
    WdfSpinLockAcquire(bt->Lock);
    bt->Running = FALSE;
    Wr(RXC(bt), D_INT_EN, 0);
    for (c = 0; c < 2; c++) {
        PUCHAR ch = c ? RXC(bt) : TXC(bt);
        Wr(ch, D_STOP, 1);
        for (i = 0; i < 100 && (Rd(ch, D_EN) & 1); i++) {
            KeStallExecutionProcessor(10);
        }
        Wr(ch, D_STOP, 0);
    }
    Wr(bt->Btif, B_DMA_EN, 0);
    WdfSpinLockRelease(bt->Lock);
}

static BOOLEAN LinkStart(PBT bt)
{
    BOOLEAN ok;
    Wr(bt->Peri, PERI_CLR, PERI_CLK);
    KeStallExecutionProcessor(20);
    if (Rd(bt->Peri, PERI_STA) & PERI_CLK) {
        Log("link clocks stay off\r\n");
        return FALSE;
    }
    WdfSpinLockAcquire(bt->Lock);
    Wr(bt->Btif, B_IER, 0);
    Wr(bt->Btif, B_DMA_EN, 0);
    ok = ChanStart(TXC(bt), bt->TxPa, RING - 7) && ChanStart(RXC(bt), bt->RxPa, 1);
    if (ok) {
        bt->TxWpt = 0;
        bt->HdrN = bt->FrmLen = bt->FrmN = bt->PktN = bt->PktLen = 0;
        bt->Acked = (bt->TxSeq - 1) & 7;
        bt->LastIo = bt->Stalled = 0;
        Wr(bt->Btif, B_DMA_EN, 3);
        bt->Empty = 0;
        bt->Storm = FALSE;
        bt->Running = TRUE;
        Wr(RXC(bt), D_INT_EN, 1);
    }
    WdfSpinLockRelease(bt->Lock);
    return ok;
}

static USHORT Crc(const UCHAR *p, ULONG n)
{
    USHORT c = 0;
    while (n--) {
        c ^= *p++;
        for (int b = 0; b < 8; b++) {
            c = (c & 1) ? (USHORT)((c >> 1) ^ 0xA001) : (USHORT)(c >> 1);
        }
    }
    return c;
}

static BOOLEAN RingPut(PBT bt, const UCHAR *p, ULONG n)
{
    PUCHAR c = TXC(bt);
    ULONG at = bt->TxWpt & 0xFFFF, first;
    for (ULONG i = 0; i < 100 && (Rd(c, D_FLUSH) & 1); i++) {
        KeStallExecutionProcessor(2);
    }
    if (Rd(c, D_LEFT) < n + 8) {
        return FALSE;
    }
    first = min(n, RING - at);
    RtlCopyMemory(bt->TxRing + at, p, first);
    RtlCopyMemory(bt->TxRing, p + first, n - first);
    at += n;
    if (at >= RING) {
        at -= RING;
        bt->TxWpt ^= D_WRAP;
    }
    bt->TxWpt = (bt->TxWpt & D_WRAP) | at;
    Wr(c, D_WPT, bt->TxWpt);
    Wr(c, D_FLUSH, 1);
    return TRUE;
}

static void Wake(PBT bt)
{
    ULONG64 t = NowUs();
    if (t - bt->LastIo > 20000) {
        Wr(bt->Btif, B_WAK, Rd(bt->Btif, B_WAK) & ~1u);
        KeStallExecutionProcessor(50);
        KeStallExecutionProcessor(50);
        KeStallExecutionProcessor(50);
        Wr(bt->Btif, B_WAK, Rd(bt->Btif, B_WAK) | 1);
    }
    bt->LastIo = t;
}

static ULONG Outstanding(PBT bt) { return (bt->TxSeq - 1 - bt->Acked) & 7; }

static BOOLEAN StpSend(PBT bt, UCHAR ch, UCHAR first, BOOLEAN h4, const UCHAR *p, ULONG n)
{
    UCHAR *f = bt->TxBuf;
    ULONG len = n + (h4 ? 1 : 0);
    USHORT c;
    if (!bt->Running || len > MAX_PKT || Outstanding(bt) >= WINDOW) {
        return FALSE;
    }
    Wake(bt);
    f[0] = (UCHAR)(0x80 | (bt->TxSeq << 3) | bt->RxSeq);
    f[1] = (UCHAR)((ch << 4) | (len >> 8));
    f[2] = (UCHAR)len;
    f[3] = (UCHAR)(f[0] + f[1] + f[2]);
    f[4] = first;
    RtlCopyMemory(f + 4 + (h4 ? 1 : 0), p, n);
    c = Crc(f + 4, len);
    f[4 + len] = (UCHAR)c;
    f[5 + len] = (UCHAR)(c >> 8);
    if (!RingPut(bt, f, len + 6)) {
        return FALSE;
    }
    if (Outstanding(bt) == 0) {
        bt->Stalled = NowUs();
    }
    bt->TxSeq = (bt->TxSeq + 1) & 7;
    bt->Sent++;
    return TRUE;
}

static void StpAck(PBT bt)
{
    UCHAR a[4];
    a[0] = a[3] = (UCHAR)(0x80 | bt->RxSeq);
    a[1] = a[2] = 0;
    RingPut(bt, a, 4);
}

static void QPut(PBT bt, PKTQ *q, const UCHAR *p, USHORT n)
{
    UCHAR l[2] = { (UCHAR)n, (UCHAR)(n >> 8) };
    if (q->Bytes + n + 2 > QBYTES) {
        bt->Dropped++;
        return;
    }
    for (ULONG i = 0; i < n + 2u; i++) {
        q->Data[(q->Head + q->Bytes++) % QBYTES] = i < 2 ? l[i] : p[i - 2];
    }
}

static USHORT QLen(PKTQ *q)
{
    return q->Bytes == 0 ? 0 : (USHORT)(q->Data[q->Head] | (q->Data[(q->Head + 1) % QBYTES] << 8));
}

static void QGet(PKTQ *q, UCHAR *p, USHORT n)
{
    q->Head = (q->Head + 2) % QBYTES;
    for (ULONG i = 0; i < n; i++) {
        p[i] = q->Data[q->Head];
        q->Head = (q->Head + 1) % QBYTES;
    }
    q->Bytes -= n + 2u;
}

static void HciByte(PBT bt, UCHAR b)
{
    if (bt->PktN == 0 && b != 2 && b != 4) {
        bt->BadFrames++;
        return;
    }
    bt->Pkt[bt->PktN++] = b;
    if (bt->Pkt[0] == 4 && bt->PktN == 3) {
        bt->PktLen = 3u + b;
    } else if (bt->Pkt[0] == 2 && bt->PktN == 5) {
        bt->PktLen = 5u + bt->Pkt[3] + ((ULONG)b << 8);
        if (bt->PktLen > MAX_PKT) {
            Log("packet of %u bytes\r\n", bt->PktLen);
            bt->BadFrames++;
            bt->PktN = bt->PktLen = 0;
            return;
        }
    }
    if (bt->PktLen != 0 && bt->PktN == bt->PktLen) {
        if (bt->Open) {
            QPut(bt, bt->Pkt[0] == 4 ? &bt->Events : &bt->Acl, bt->Pkt + 1, (USHORT)(bt->PktLen - 1));
        } else if (bt->ReplyCh == CH_HCI) {
            bt->ReplyLen = min(bt->PktLen, sizeof(bt->ReplyBuf));
            RtlCopyMemory(bt->ReplyBuf, bt->Pkt, bt->ReplyLen);
            KeSetEvent(&bt->Reply, IO_NO_INCREMENT, FALSE);
        }
        bt->Received++;
        bt->PktN = bt->PktLen = 0;
    }
}

static void Frame(PBT bt)
{
    ULONG n = bt->FrmLen;
    UCHAR ch = bt->Hdr[1] >> 4, seq = (bt->Hdr[0] >> 3) & 7;
    if (Crc(bt->Frm, n) != (USHORT)(bt->Frm[n] | (bt->Frm[n + 1] << 8))) {
        bt->BadFrames++;
        Log("bad crc, channel %u, %u bytes\r\n", ch, n);
        return;
    }
    if (seq != ((bt->RxSeq + 1) & 7)) {
        bt->BadFrames++;
        Log("frame %u after %u\r\n", seq, bt->RxSeq);
        StpAck(bt);
        return;
    }
    bt->RxSeq = seq;
    StpAck(bt);
    if (ch == CH_HCI) {
        for (ULONG i = 0; i < n; i++) {
            HciByte(bt, bt->Frm[i]);
        }
    } else if (ch == CH_WMT && bt->ReplyCh == CH_WMT) {
        bt->ReplyLen = min(n, sizeof(bt->ReplyBuf));
        RtlCopyMemory(bt->ReplyBuf, bt->Frm, bt->ReplyLen);
        KeSetEvent(&bt->Reply, IO_NO_INCREMENT, FALSE);
    } else {
        LogHex(ch == 5 ? "chip text" : "other frame", bt->Frm, n);
    }
}

static void StpByte(PBT bt, UCHAR b)
{
    if (bt->FrmLen != 0) {
        bt->Frm[bt->FrmN++] = b;
        if (bt->FrmN == bt->FrmLen + 2) {
            Frame(bt);
            bt->FrmLen = bt->FrmN = 0;
        }
        return;
    }
    bt->Hdr[bt->HdrN++] = b;
    if (bt->HdrN == 1 && (b & 0xC0) != 0x80) {
        bt->HdrN = 0;
        return;
    }
    if (bt->HdrN < 4) {
        return;
    }
    if (bt->Hdr[3] != (UCHAR)(bt->Hdr[0] + bt->Hdr[1] + bt->Hdr[2])) {
        bt->BadFrames++;
        do {
            bt->Hdr[0] = bt->Hdr[1]; bt->Hdr[1] = bt->Hdr[2]; bt->Hdr[2] = bt->Hdr[3];
            bt->HdrN--;
        } while (bt->HdrN > 0 && (bt->Hdr[0] & 0xC0) != 0x80);
        return;
    }
    bt->HdrN = 0;
    bt->FrmN = 0;
    bt->FrmLen = ((bt->Hdr[1] & 15u) << 8) | bt->Hdr[2];
    if (((bt->Hdr[0] - bt->Acked) & 7u) <= Outstanding(bt)) {
        if ((bt->Hdr[0] & 7) != bt->Acked) {
            bt->Stalled = NowUs();
        }
        bt->Acked = bt->Hdr[0] & 7;
    }
}

static void ServeReads(PBT bt, PKID kid, ULONG acl)
{
    PKTQ *q = acl ? &bt->Acl : &bt->Events;
    if (InterlockedIncrement(&kid->Serving[acl]) != 1) {
        return;
    }
    do {
        InterlockedExchange(&kid->Serving[acl], 1);
        for (;;) {
            WDFREQUEST r = NULL;
            PBTHX_HCI_READ_WRITE_CONTEXT o;
            size_t cap;
            USHORT n;
            NTSTATUS s;
            WdfSpinLockAcquire(bt->Lock);
            n = QLen(q);
            if (n == 0 || !NT_SUCCESS(WdfIoQueueRetrieveNextRequest(kid->Reads[acl], &r))) {
                WdfSpinLockRelease(bt->Lock);
                break;
            }
            s = WdfRequestRetrieveOutputBuffer(r, FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + (size_t)n, (PVOID *)&o, &cap);
            if (NT_SUCCESS(s)) {
                QGet(q, o->Data, n);
                o->DataLen = n;
                o->Type = (UCHAR)(acl ? HciPacketAclData : HciPacketEvent);
            }
            WdfSpinLockRelease(bt->Lock);
            WdfRequestCompleteWithInformation(r, s, NT_SUCCESS(s) ? FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + (size_t)n : 0);
        }
    } while (InterlockedCompareExchange(&kid->Serving[acl], 0, 1) != 1);
}

static void PumpWrites(PBT bt, PKID kid)
{
    if (InterlockedIncrement(&kid->Pumping) != 1) {
        return;
    }
    do {
        InterlockedExchange(&kid->Pumping, 1);
        for (;;) {
            WDFREQUEST r = NULL;
            PBTHX_HCI_READ_WRITE_CONTEXT in;
            PULONG out;
            NTSTATUS s = STATUS_DEVICE_NOT_READY;
            ULONG n = 0;
            WdfSpinLockAcquire(bt->Lock);
            if ((bt->Running && (Outstanding(bt) >= WINDOW || Rd(TXC(bt), D_LEFT) < MAX_PKT + 64)) ||
                !NT_SUCCESS(WdfIoQueueRetrieveNextRequest(kid->Writes, &r))) {
                WdfSpinLockRelease(bt->Lock);
                break;
            }
            if (NT_SUCCESS(WdfRequestRetrieveInputBuffer(r, FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data), (PVOID *)&in, NULL)) &&
                NT_SUCCESS(WdfRequestRetrieveOutputBuffer(r, sizeof(ULONG), (PVOID *)&out, NULL))) {
                n = in->DataLen;
                if (StpSend(bt, CH_HCI, in->Type, TRUE, in->Data, n)) {
                    *out = n;
                    s = STATUS_SUCCESS;
                }
            }
            WdfSpinLockRelease(bt->Lock);
            WdfRequestCompleteWithInformation(r, s, NT_SUCCESS(s) ? sizeof(ULONG) : 0);
        }
    } while (InterlockedCompareExchange(&kid->Pumping, 0, 1) != 1);
}

static VOID KidIoctl(WDFQUEUE Queue, WDFREQUEST r, size_t outLen, size_t inLen, ULONG code)
{
    PKID kid = KidGet(WdfIoQueueGetDevice(Queue));
    PBT bt = kid->Bt;
    PVOID p;
    size_t n = 0;
    NTSTATUS s = STATUS_INVALID_DEVICE_REQUEST;
    switch (code) {
    case IOCTL_BTHX_GET_VERSION:
        s = WdfRequestRetrieveOutputBuffer(r, sizeof(BTHX_VERSION), &p, NULL);
        if (NT_SUCCESS(s)) {
            ((PBTHX_VERSION)p)->Version = BTHX_DDI_VERSION_1;
            n = sizeof(BTHX_VERSION);
        }
        break;
    case IOCTL_BTHX_SET_VERSION:
        s = WdfRequestRetrieveInputBuffer(r, sizeof(BTHX_VERSION), &p, NULL);
        if (NT_SUCCESS(s) && ((PBTHX_VERSION)p)->Version != BTHX_DDI_VERSION_1) {
            s = STATUS_NOT_SUPPORTED;
        }
        break;
    case IOCTL_BTHX_QUERY_CAPABILITIES:
        s = WdfRequestRetrieveOutputBuffer(r, sizeof(BTHX_CAPABILITIES), &p, NULL);
        if (NT_SUCCESS(s)) {
            PBTHX_CAPABILITIES c = (PBTHX_CAPABILITIES)p;
            RtlZeroMemory(c, sizeof(*c));
            c->MaxAclTransferInSize = MAX_PKT - 16;
            c->ScoSupport = ScoSupportHCIBypass;
            c->MaxScoChannels = 1;
            n = sizeof(BTHX_CAPABILITIES);
        }
        break;
    case IOCTL_BTHX_READ_HCI:
        s = WdfRequestRetrieveInputBuffer(r, 1, &p, NULL);
        if (NT_SUCCESS(s)) {
            UCHAR t = *(PUCHAR)p;
            if (t != HciPacketEvent && t != HciPacketAclData) {
                s = STATUS_INVALID_PARAMETER;
                break;
            }
            s = WdfRequestForwardToIoQueue(r, kid->Reads[t == HciPacketAclData]);
            if (NT_SUCCESS(s)) {
                ServeReads(bt, kid, t == HciPacketAclData);
                return;
            }
        }
        break;
    case IOCTL_BTHX_WRITE_HCI:
        s = WdfRequestRetrieveInputBuffer(r, FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data), &p, NULL);
        if (NT_SUCCESS(s)) {
            PBTHX_HCI_READ_WRITE_CONTEXT c = (PBTHX_HCI_READ_WRITE_CONTEXT)p;
            if ((c->Type != HciPacketCommand && c->Type != HciPacketAclData) || c->DataLen >= MAX_PKT ||
                inLen < FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + (size_t)c->DataLen || outLen < sizeof(ULONG)) {
                s = STATUS_INVALID_PARAMETER;
                break;
            }
            s = WdfRequestForwardToIoQueue(r, kid->Writes);
            if (NT_SUCCESS(s)) {
                PumpWrites(bt, kid);
                return;
            }
        }
        break;
    }
    WdfRequestCompleteWithInformation(r, s, n);
}

static BOOLEAN BtIsr(WDFINTERRUPT Interrupt, ULONG id)
{
    PBT bt = BtGet(WdfInterruptGetDevice(Interrupt));
    UNREFERENCED_PARAMETER(id);
    if (!(Rd(RXC(bt), D_FLAG) & Rd(RXC(bt), D_INT_EN) & 1)) {
        return FALSE;
    }
    Wr(RXC(bt), D_INT_EN, 0);
    WdfInterruptQueueDpcForIsr(Interrupt);
    return TRUE;
}

static BOOLEAN Drain(PBT bt)
{
    PUCHAR c = RXC(bt);
    BOOLEAN any = FALSE;
    for (ULONG pass = 0; pass < 64; pass++) {
        ULONG r = Rd(c, D_RPT), w = Rd(c, D_WPT), at = r & 0xFFFF, n;
        if (r == w) {
            break;
        }
        n = ((w & 0xFFFF) - at) & (RING - 1);
        if (n == 0) {
            n = RING;
        }
        while (n--) {
            StpByte(bt, bt->RxRing[at]);
            if (++at == RING) {
                at = 0;
                r ^= D_WRAP;
            }
        }
        Wr(c, D_RPT, (r & D_WRAP) | at);
        bt->LastIo = NowUs();
        any = TRUE;
    }
    return any;
}

static VOID BtDpc(WDFINTERRUPT Interrupt, WDFOBJECT Device)
{
    PBT bt = BtGet(Device);
    WDFDEVICE child = NULL;
    UNREFERENCED_PARAMETER(Interrupt);
    WdfSpinLockAcquire(bt->Lock);
    if (bt->Running) {
        bt->Empty = Drain(bt) ? 0 : bt->Empty + 1;
        Wr(RXC(bt), D_FLAG, 3);
        if (bt->Empty < 1000) {
            Wr(RXC(bt), D_INT_EN, 1);
        } else {
            bt->Storm = TRUE;
        }
    }
    if (bt->Child != NULL) {
        child = bt->Child;
        WdfObjectReference(child);
    }
    WdfSpinLockRelease(bt->Lock);
    if (child != NULL) {
        ServeReads(bt, KidGet(child), 0);
        ServeReads(bt, KidGet(child), 1);
        PumpWrites(bt, KidGet(child));
        WdfObjectDereference(child);
    }
}

static NTSTATUS Command(PBT bt, const char *name, UCHAR ch, const UCHAR *p, ULONG n, ULONG ms)
{
    LARGE_INTEGER t;
    BOOLEAN sent;
    t.QuadPart = -10000LL * ms;
    KeClearEvent(&bt->Reply);
    WdfSpinLockAcquire(bt->Lock);
    bt->ReplyCh = ch;
    sent = StpSend(bt, ch, 0, FALSE, p, n);
    WdfSpinLockRelease(bt->Lock);
    if (!sent) {
        Log("%s: not sent\r\n", name);
        return STATUS_DEVICE_NOT_READY;
    }
    if (KeWaitForSingleObject(&bt->Reply, Executive, KernelMode, FALSE, &t) != STATUS_SUCCESS) {
        Log("%s: no answer (tx %u/%u, rx %u, ring %x %x, %x %x)\r\n", name, bt->TxSeq, bt->Acked, bt->RxSeq,
            Rd(TXC(bt), D_WPT), Rd(TXC(bt), D_RPT), Rd(RXC(bt), D_WPT), Rd(RXC(bt), D_RPT));
        return STATUS_IO_TIMEOUT;
    }
    LogHex(name, bt->ReplyBuf, min(bt->ReplyLen, 7));
    return STATUS_SUCCESS;
}

static NTSTATUS Vendor(PBT bt, const char *name, USHORT op, const UCHAR *param, UCHAR n)
{
    UCHAR c[4 + 255];
    NTSTATUS s;
    RtlZeroMemory(c, sizeof(c));
    c[0] = 1;
    c[1] = (UCHAR)op;
    c[2] = (UCHAR)(op >> 8);
    c[3] = n;
    if (param != NULL) {
        RtlCopyMemory(c + 4, param, n);
    }
    s = Command(bt, name, CH_HCI, c, 4u + n, 2000);
    if (NT_SUCCESS(s) && (bt->ReplyLen < 7 || bt->ReplyBuf[1] != 0x0E || bt->ReplyBuf[6] != 0)) {
        s = STATUS_UNSUCCESSFUL;
    }
    return s;
}

static void GetAddress(PBT bt, UCHAR a[6])
{
    WDFKEY k;
    ULONG n = 0, type = 0;
    DECLARE_CONST_UNICODE_STRING(v, L"Address");
    UNREFERENCED_PARAMETER(bt);
    RtlZeroMemory(a, 6);
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_READ | KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &k))) {
        return;
    }
    if (!NT_SUCCESS(WdfRegistryQueryValue(k, &v, 6, a, &n, &type)) || n != 6 || type != REG_BINARY || (a[0] & 1)) {
        LARGE_INTEGER t = KeQueryPerformanceCounter(NULL);
        ULONG seed = t.LowPart;
        for (n = 0; n < 6; n++) {
            a[n] = (UCHAR)(RtlRandomEx(&seed) >> 8);
        }
        a[0] = (UCHAR)((a[0] & 0xFC) | 2);
        WdfRegistryAssignValue(k, &v, REG_BINARY, 6, a);
    }
    WdfRegistryClose(k);
}

#define NVRAM 440
static BOOLEAN GetNvram(UCHAR *d)
{
    WDFKEY k;
    ULONG n = 0, type = 0;
    NTSTATUS s;
    DECLARE_CONST_UNICODE_STRING(v, L"Nvram");
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &k))) {
        return FALSE;
    }
    s = WdfRegistryQueryValue(k, &v, NVRAM, d, &n, &type);
    WdfRegistryClose(k);
    return NT_SUCCESS(s) && n == NVRAM && type == REG_BINARY;
}

static const WCHAR LinkKey[] = L"MwWifiCx\\Link";

static ULONG LinkValue(PCWSTR name)
{
    RTL_QUERY_REGISTRY_TABLE q[2];
    ULONG v = 0;
    RtlZeroMemory(q, sizeof(q));
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    q[0].Name = (PWSTR)name;
    q[0].EntryContext = &v;
    return NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_SERVICES, LinkKey, q, NULL, NULL)) ? v : 0;
}

static void SaveSeq(PBT bt)
{
    ULONG t = bt->TxSeq, r = bt->RxSeq;
    if (LinkValue(L"Ready") == bt->Generation) {
        RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, LinkKey, L"TxSeq", REG_DWORD, &t, sizeof(t));
        RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, LinkKey, L"RxSeq", REG_DWORD, &r, sizeof(r));
    }
}

static BOOLEAN RadioOn(PBT bt)
{
    static const UCHAR On[] = { 1, 6, 2, 0, 0, 1 };
    static const UCHAR Radio[] = { 7, 0, 0, 0, 5, 8 };
    static const UCHAR Sleep[] = { 3, 4, 0, 0, 0, 0, 0 };
    static UCHAR d[NVRAM];
    UCHAR a[6], le[6], radio[8];
    NTSTATUS s = Command(bt, "Bluetooth on", CH_WMT, On, sizeof(On), 4000);
    if (!NT_SUCCESS(s) || bt->ReplyLen < 5 || bt->ReplyBuf[4] != 0) {
        return FALSE;
    }
    GetAddress(bt, a);
    for (ULONG i = 0; i < 6; i++) {
        le[i] = a[5 - i];
    }
    if (!GetNvram(d)) {
        Log("no record of this phone's radio settings, using the usual ones\r\n");
        RtlZeroMemory(d, sizeof(d));
        RtlCopyMemory(d + 0x0C, Radio, sizeof(Radio));
        RtlCopyMemory(d + 0x12, Sleep, sizeof(Sleep));
        d[0xB8] = 0xFF;
    }
    RtlCopyMemory(radio, d + 0x0C, 6);
    radio[6] = d[0x24];
    radio[7] = d[0x25];
    s = Vendor(bt, "address", 0xFC1A, le, 6);
    if (NT_SUCCESS(s)) s = Vendor(bt, "radio", 0xFC79, radio, sizeof(radio));
    if (NT_SUCCESS(s)) s = Vendor(bt, "radio total", 0xFC2D, d + 0xB8 - 1, 255);
    if (NT_SUCCESS(s)) s = Vendor(bt, "power offsets", 0xFC93, d + 0x58, 96);
    if (NT_SUCCESS(s)) s = Vendor(bt, "sleep", 0xFC7A, d + 0x12, 7);
    if (NT_SUCCESS(s)) s = Vendor(bt, "reset", 0x0C03, NULL, 0);
    Log("set-up %08x\r\n", s);
    return NT_SUCCESS(s);
}

static void RadioOff(PBT bt)
{
    static const UCHAR Off[] = { 1, 6, 2, 0, 0, 0 };
    Command(bt, "Bluetooth off", CH_WMT, Off, sizeof(Off), 2000);
}

static NTSTATUS AddChild(PBT bt)
{
    DECLARE_CONST_UNICODE_STRING(hw, L"MWBTHX\\HCI");
    DECLARE_CONST_UNICODE_STRING(compat, L"MS_BTHX_BTHMINI");
    DECLARE_CONST_UNICODE_STRING(inst, L"0");
    DECLARE_CONST_UNICODE_STRING(cont, L"{00000000-0000-0000-ffff-ffffffffffff}");
    DECLARE_CONST_UNICODE_STRING(text, L"MediaTek Bluetooth");
    WDF_OBJECT_ATTRIBUTES oa;
    WDF_IO_QUEUE_CONFIG qc;
    WDF_DEVICE_PNP_CAPABILITIES pnp;
    WDF_DEVICE_POWER_CAPABILITIES pw;
    WDFDEVICE child = NULL;
    PKID kid;
    NTSTATUS s;
    PWDFDEVICE_INIT init = WdfPdoInitAllocate(bt->Device);
    if (init == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    s = WdfPdoInitAssignDeviceID(init, &hw);
    if (NT_SUCCESS(s)) s = WdfPdoInitAddHardwareID(init, &hw);
    if (NT_SUCCESS(s)) s = WdfPdoInitAddCompatibleID(init, &compat);
    if (NT_SUCCESS(s)) s = WdfPdoInitAssignInstanceID(init, &inst);
    if (NT_SUCCESS(s)) s = WdfPdoInitAssignContainerID(init, &cont);
    if (NT_SUCCESS(s)) s = WdfPdoInitAddDeviceText(init, &text, &text, 0x409);
    if (NT_SUCCESS(s)) {
        WdfPdoInitSetDefaultLocale(init, 0x409);
        WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&oa, KID);
        oa.SynchronizationScope = WdfSynchronizationScopeNone;
        s = WdfDeviceCreate(&init, &oa, &child);
    }
    if (!NT_SUCCESS(s)) {
        if (init != NULL) {
            WdfDeviceInitFree(init);
        }
        return s;
    }
    kid = KidGet(child);
    kid->Bt = bt;
    WDF_DEVICE_PNP_CAPABILITIES_INIT(&pnp);
    pnp.Removable = WdfFalse;
    pnp.SurpriseRemovalOK = WdfTrue;
    pnp.Address = 0;
    pnp.UINumber = 0;
    WdfDeviceSetPnpCapabilities(child, &pnp);
    WDF_DEVICE_POWER_CAPABILITIES_INIT(&pw);
    pw.DeviceState[PowerSystemWorking] = PowerDeviceD0;
    for (ULONG i = PowerSystemSleeping1; i <= PowerSystemShutdown; i++) {
        pw.DeviceState[i] = PowerDeviceD3;
    }
    WdfDeviceSetPowerCapabilities(child, &pw);
    WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchManual);
    qc.PowerManaged = WdfFalse;
    s = WdfIoQueueCreate(child, &qc, WDF_NO_OBJECT_ATTRIBUTES, &kid->Reads[0]);
    if (NT_SUCCESS(s)) s = WdfIoQueueCreate(child, &qc, WDF_NO_OBJECT_ATTRIBUTES, &kid->Reads[1]);
    if (NT_SUCCESS(s)) s = WdfIoQueueCreate(child, &qc, WDF_NO_OBJECT_ATTRIBUTES, &kid->Writes);
    if (NT_SUCCESS(s)) {
        WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchSequential);
        qc.PowerManaged = WdfFalse;
        qc.EvtIoDeviceControl = KidIoctl;
        s = WdfIoQueueCreate(child, &qc, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    }
    if (NT_SUCCESS(s)) {
        WdfSpinLockAcquire(bt->Lock);
        RtlZeroMemory(&bt->Events, FIELD_OFFSET(PKTQ, Data));
        RtlZeroMemory(&bt->Acl, FIELD_OFFSET(PKTQ, Data));
        bt->Open = TRUE;
        bt->Child = child;
        WdfSpinLockRelease(bt->Lock);
        s = WdfFdoAddStaticChild(bt->Device, child);
    }
    if (!NT_SUCCESS(s)) {
        WdfSpinLockAcquire(bt->Lock);
        bt->Child = NULL;
        bt->Open = FALSE;
        WdfSpinLockRelease(bt->Lock);
        WdfObjectDelete(child);
    }
    return s;
}

static void DropChild(PBT bt)
{
    WDFDEVICE child;
    WdfSpinLockAcquire(bt->Lock);
    child = bt->Child;
    bt->Child = NULL;
    bt->Open = FALSE;
    WdfSpinLockRelease(bt->Lock);
    if (child != NULL) {
        WdfPdoMarkMissing(child);
    }
}

static VOID BtThread(PVOID Ctx)
{
    PBT bt = (PBT)Ctx;
    LARGE_INTEGER t;
    BOOLEAN on = FALSE;
    ULONG tries = 0;
    t.QuadPart = -10000LL * 500;
    for (;;) {
        ULONG ready = LinkValue(L"Ready");
        if (on && (ready != bt->Generation || bt->Storm || (Outstanding(bt) != 0 && NowUs() - bt->Stalled > 3000000))) {
            Log("link lost: chip start %u, now %u; frames waiting %u, interrupt %s\r\n", bt->Generation, ready, Outstanding(bt),
                bt->Storm ? "stuck" : "ok");
            DropChild(bt);
            LinkStop(bt);
            on = FALSE;
            if (ready == bt->Generation) {
                tries = 3;
            }
        }
        if (ready != bt->Generation) {
            tries = 0;
        }
        if (!on && ready != 0 && tries < 3) {
            bt->Generation = ready;
            tries++;
            bt->TxSeq = (UCHAR)(LinkValue(L"TxSeq") & 7);
            bt->RxSeq = (UCHAR)(LinkValue(L"RxSeq") & 7);
            Log("chip start %u, tx %u, rx %u\r\n", ready, bt->TxSeq, bt->RxSeq);
            if (LinkStart(bt)) {
                on = RadioOn(bt);
                if (on) {
                    NTSTATUS s = AddChild(bt);
                    Log("Bluetooth device %08x\r\n", s);
                    on = NT_SUCCESS(s);
                }
                if (!on) {
                    LinkStop(bt);
                    SaveSeq(bt);
                }
            } else {
                Log("link does not start\r\n");
            }
            t.QuadPart = -10000LL * 2000;
        }
        LogWrite(bt);
        if (KeWaitForSingleObject(&bt->Stop, Executive, KernelMode, FALSE, &t) == STATUS_SUCCESS) {
            break;
        }
    }
    if (on) {
        DropChild(bt);
        RadioOff(bt);
        LinkStop(bt);
        SaveSeq(bt);
    }
    Log("stopped: %u sent, %u received, %u dropped, %u bad\r\n", bt->Sent, bt->Received, bt->Dropped, bt->BadFrames);
    LogWrite(bt);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NTSTATUS BtPrepare(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Res)
{
    PBT bt = BtGet(Device);
    PHYSICAL_ADDRESS lo, hi, no, pa;
    ULONG mem = 0;
    UNREFERENCED_PARAMETER(Raw);
    lo.QuadPart = 0;
    hi.QuadPart = 0xFFFFFFFF;
    no.QuadPart = 0;
    for (ULONG i = 0; i < WdfCmResourceListGetCount(Res); i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Res, i);
        if (d->Type != CmResourceTypeMemory) {
            continue;
        }
        if (mem == 0) {
            bt->BtifLen = d->u.Memory.Length;
            bt->Btif = MmMapIoSpaceEx(d->u.Memory.Start, bt->BtifLen, PAGE_READWRITE | PAGE_NOCACHE);
        } else if (mem == 1) {
            bt->DmaLen = d->u.Memory.Length;
            bt->Dma = MmMapIoSpaceEx(d->u.Memory.Start, bt->DmaLen, PAGE_READWRITE | PAGE_NOCACHE);
        }
        mem++;
    }
    pa.QuadPart = PERI_PA;
    bt->Peri = MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    bt->TxRing = MmAllocateContiguousNodeMemory(2 * RING, lo, hi, no, PAGE_READWRITE | PAGE_NOCACHE, MM_ANY_NODE_OK);
    if (bt->Btif == NULL || bt->Dma == NULL || bt->DmaLen < 0x100 || bt->Peri == NULL || bt->TxRing == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(bt->TxRing, 2 * RING);
    bt->RxRing = bt->TxRing + RING;
    bt->TxPa = MmGetPhysicalAddress(bt->TxRing);
    bt->RxPa.QuadPart = bt->TxPa.QuadPart + RING;
    Wr(bt->Peri, PERI_CLR, PERI_CLK);
    KeStallExecutionProcessor(20);
    if (Rd(bt->Peri, PERI_STA) & PERI_CLK) {
        return STATUS_DEVICE_NOT_READY;
    }
    Wr(TXC(bt), D_INT_EN, 0);
    Wr(RXC(bt), D_INT_EN, 0);
    Wr(RXC(bt), D_FLAG, 3);
    return STATUS_SUCCESS;
}

static NTSTATUS BtRelease(WDFDEVICE Device, WDFCMRESLIST Res)
{
    PBT bt = BtGet(Device);
    UNREFERENCED_PARAMETER(Res);
    if (bt->Btif != NULL) MmUnmapIoSpace(bt->Btif, bt->BtifLen);
    if (bt->Dma != NULL) MmUnmapIoSpace(bt->Dma, bt->DmaLen);
    if (bt->Peri != NULL) MmUnmapIoSpace(bt->Peri, 0x1000);
    if (bt->TxRing != NULL) MmFreeContiguousMemory(bt->TxRing);
    bt->Btif = bt->Dma = bt->Peri = bt->TxRing = bt->RxRing = NULL;
    return STATUS_SUCCESS;
}

static NTSTATUS BtStart(WDFDEVICE Device)
{
    PBT bt = BtGet(Device);
    HANDLE h;
    OBJECT_ATTRIBUTES oa;
    NTSTATUS s;
    KeClearEvent(&bt->Stop);
    bt->Generation = 0;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    s = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, &oa, NULL, NULL, BtThread, bt);
    if (NT_SUCCESS(s)) {
        ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&bt->Thread, NULL);
        ZwClose(h);
    }
    return s;
}

static NTSTATUS BtStopIo(WDFDEVICE Device)
{
    PBT bt = BtGet(Device);
    if (bt->Thread != NULL) {
        KeSetEvent(&bt->Stop, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(bt->Thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(bt->Thread);
        bt->Thread = NULL;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS BtAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS cb;
    WDF_OBJECT_ATTRIBUTES oa;
    WDF_INTERRUPT_CONFIG ic;
    WDFDEVICE device;
    WDFKEY k;
    PBT bt;
    NTSTATUS s;
    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&cb);
    cb.EvtDevicePrepareHardware = BtPrepare;
    cb.EvtDeviceReleaseHardware = BtRelease;
    cb.EvtDeviceSelfManagedIoInit = BtStart;
    cb.EvtDeviceSelfManagedIoSuspend = BtStopIo;
    cb.EvtDeviceSelfManagedIoRestart = BtStart;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &cb);
    WdfDeviceInitSetDeviceType(Init, FILE_DEVICE_BUS_EXTENDER);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&oa, BT);
    s = WdfDeviceCreate(&Init, &oa, &device);
    if (!NT_SUCCESS(s)) {
        return s;
    }
    bt = BtGet(device);
    bt->Device = device;
    KeInitializeEvent(&bt->Stop, NotificationEvent, FALSE);
    KeInitializeEvent(&bt->Reply, SynchronizationEvent, FALSE);
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &k))) {
        DECLARE_CONST_UNICODE_STRING(v, L"LogFile");
        ULONG n = 0;
        if (NT_SUCCESS(WdfRegistryQueryULong(k, &v, &n))) {
            bt->Logging = n != 0;
        }
        WdfRegistryClose(k);
    }
    WDF_OBJECT_ATTRIBUTES_INIT(&oa);
    oa.ParentObject = device;
    s = WdfSpinLockCreate(&oa, &bt->Lock);
    if (NT_SUCCESS(s)) {
        WDF_INTERRUPT_CONFIG_INIT(&ic, BtIsr, BtDpc);
        s = WdfInterruptCreate(device, &ic, WDF_NO_OBJECT_ATTRIBUTES, &bt->Interrupt);
    }
    return s;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT Driver, PUNICODE_STRING Path)
{
    WDF_DRIVER_CONFIG c;
    WDF_DRIVER_CONFIG_INIT(&c, BtAdd);
    return WdfDriverCreate(Driver, Path, WDF_NO_OBJECT_ATTRIBUTES, &c, WDF_NO_HANDLE);
}
