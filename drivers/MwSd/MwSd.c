/*
 * MwSd - storport miniport for the SD card slot (MSDC1) of the moto g power 5G (2024) "cancunn" (MT6855).
 *
 * ACPI device MWSD0001: Memory32Fixed 0x11240000 (MSDC1), Interrupt GSIV 420 (not used: everything is polled).
 * The card itself is handled by uefi/.../MwSdDxe/SdCore.c, shared with the UEFI probe: clocks, controller init,
 * card identification, 4-bit bus, high speed, PIO block reads and writes. Card power (MT6369 VMCH/VMC) is switched on by MwSdDxe in UEFI
 * on every boot; this driver doesn't touch the PMIC (MwWifiCx drives it through the same PMIF channel).
 *
 * One disk, LUN 0, removable. Reads and writes run in a storport work item at PASSIVE_LEVEL (PIO straight to /
 * from the mapped data buffer), one request at a time (MultipleRequestPerLu FALSE).
 *
 * Debug log: text in reserved RAM at 0x232000000 (tools/sd/sdlog.sh on Android after a warm reset).
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 */
#include <miniport.h>
#include <storport.h>
#include <basetsd.h>
#include <stdarg.h>
#include <string.h>

__declspec(dllimport) PVOID MmMapIoSpaceEx(LARGE_INTEGER PhysicalAddress, SIZE_T NumberOfBytes, ULONG Protect);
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
#define MAX_XFER       (64 * 1024)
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
    Log("MwSd: no mapping for %llx\n", pa);
    return NULL;
}

static UINT32 SdRd32(UINT64 pa)            { volatile ULONG *r = SdReg(pa); return r ? *r : 0; }
static VOID   SdWr32(UINT64 pa, UINT32 v)  { volatile ULONG *r = SdReg(pa); if (r) *r = v; }
static VOID   SdStall(UINT32 us)
{
    while (us > 1000) { StorPortStallExecution(1000); us -= 1000; }
    StorPortStallExecution(us);
}

#define STATIC         static
#define SD_NO_PMIC
#define SD_R32(pa)     SdRd32 (pa)
#define SD_W32(pa, v)  SdWr32 ((pa), (v))
#define SD_STALL(us)   SdStall (us)
#define SD_LOG(x)      Log x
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
} DEVEXT, *PDEVEXT;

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
    PUCHAR              buf = (PUCHAR)srb->DataBuffer;
    ULONG64             lba = x->Lba;
    ULONG               left = x->Count;
    INT32               st = SD_OK;
    UNREFERENCED_PARAMETER(Worker);

    while (left != 0) {
        ULONG n = left > 128 ? 128 : left;
        st = SdXfer(lba, n, (UINT32 *)buf, x->Write);
        if (st != SD_OK) {
            Log("MwSd: %s %llx+%u: %d, retrying\n", x->Write ? "write" : "read", lba, n, st);
            st = SdXfer(lba, n, (UINT32 *)buf, x->Write);
            if (st != SD_OK) break;
        }
        lba  += n;
        buf  += n * 512;
        left -= n;
    }
    if (g_Log) {
        CNT(0)++;
        if (st != SD_OK) CNT(2)++;
        else if (x->Write) CNT(3) += (ULONG64)x->Count * 512;
        else CNT(1) += (ULONG64)x->Count * 512;
    }
    if (st == SD_OK) {
        Good(srb, x->Count * 512);
    } else {
        Log("MwSd: %s %llx+%u failed: %d\n", x->Write ? "write" : "read", x->Lba, x->Count, st);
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
        Log("MwSd: bad buffer: %u blocks, len %u, buffer %llx\n", cnt, srb->DataTransferLength,
            (ULONG64)(ULONG_PTR)srb->DataBuffer);
        srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
        return FALSE;
    }
    if (x->Pending != NULL) {
        srb->SrbStatus = SRB_STATUS_BUSY;
        return FALSE;
    }
    x->Pending = srb;
    x->Lba     = lba;
    x->Count   = cnt;
    x->Write   = write;
    w = x->Worker[x->NextWorker++ & 1];
    if (w == NULL || StorPortQueueWorkItem(x, XferWork, w, srb) != STOR_STATUS_SUCCESS) {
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

static BOOLEAN HwInterrupt(PVOID DeviceExtension)
{
    UNREFERENCED_PARAMETER(DeviceExtension);
    return FALSE;
}

static BOOLEAN HwPassiveInit(PVOID DeviceExtension)
{
    PDEVEXT x = (PDEVEXT)DeviceExtension;
    INT32   st;
    if (StorPortInitializeWorker(x, &x->Worker[0]) != STOR_STATUS_SUCCESS) x->Worker[0] = NULL;
    if (StorPortInitializeWorker(x, &x->Worker[1]) != STOR_STATUS_SUCCESS) x->Worker[1] = NULL;
    st = SdInit(FALSE);
    if (st != SD_OK) {
        Log("MwSd: init %d, once more\n", st);
        st = SdInit(FALSE);
    }
    x->Ready = (st == SD_OK);
    Log("MwSd: ready %u, %llx blocks, workers %u %u\n", x->Ready, mSd.Blocks, x->Worker[0] != NULL, x->Worker[1] != NULL);
    StorPortNotification(BusChangeDetected, x, 0);
    return TRUE;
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
    Log("MwSd: FindAdapter, %u access ranges\n", ConfigInfo->NumberOfAccessRanges);
    if (ConfigInfo->NumberOfAccessRanges < 1) return SP_RETURN_BAD_CONFIG;
    ar = &(*ConfigInfo->AccessRanges)[0];
    g_Win[0].Va = (PUCHAR)StorPortGetDeviceBase(x, ConfigInfo->AdapterInterfaceType, ConfigInfo->SystemIoBusNumber,
                                                ar->RangeStart, ar->RangeLength, (BOOLEAN)!ar->RangeInMemory);
    for (i = 1; i < MW_COUNT(g_Win); i++) {
        g_Win[i].Va = (PUCHAR)MapPa(g_Win[i].Pa, g_Win[i].Len);
    }
    for (i = 0; i < MW_COUNT(g_Win); i++) {
        if (g_Win[i].Va == NULL) {
            Log("MwSd: can't map %llx\n", g_Win[i].Pa);
            return SP_RETURN_ERROR;
        }
    }
    x->Ready = FALSE;
    x->Pending = NULL;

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
    return SP_RETURN_FOUND;
}

static BOOLEAN HwInitialize(PVOID DeviceExtension)
{
    return StorPortEnablePassiveInitialization(DeviceExtension, HwPassiveInit);
}

static BOOLEAN HwResetBus(PVOID DeviceExtension, ULONG PathId)
{
    PDEVEXT x = (PDEVEXT)DeviceExtension;
    Log("MwSd: reset bus %u, pending %u\n", PathId, x->Pending != NULL);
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
    Log("MwSd: StorPortInitialize %08x\n", st);
    return st;
}
