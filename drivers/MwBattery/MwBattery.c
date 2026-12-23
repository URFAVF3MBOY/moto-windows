#include <ntddk.h>
#include <wdf.h>
#include <batclass.h>
#include <ntstrsafe.h>

#define TAG               'tBwM'
#define I2C_DATA_PORT     0x00
#define I2C_SLAVE_ADDR    0x94
#define I2C_INTR_MASK     0x08
#define I2C_INTR_STAT     0x0C
#define I2C_CONTROL       0x10
#define I2C_TRANSFER_LEN  0x14
#define I2C_TRANSAC_LEN   0x18
#define I2C_START         0x24
#define I2C_FIFO_ADDR_CLR 0x38
#define I2C_TRANSFER_AUX  0x44
#define CTL_RS            (1u << 1)
#define CTL_DMA_EN        (1u << 2)
#define CTL_DIR_CHANGE    (1u << 4)
#define ST_COMP           (1u << 0)
#define ST_ACKERR         (1u << 1)
#define ST_HS_NACKERR     (1u << 2)
#define ST_ARB_LOST       (1u << 3)
#define ST_RS_TRANSFER    (1u << 4)
#define ST_ALL            (ST_COMP | ST_ACKERR | ST_HS_NACKERR | ST_ARB_LOST | ST_RS_TRANSFER)
#define START_TRANSAC     (1u << 0)
#define START_RS_MUL_TRIG (1u << 14)

#define MT6375_PMU        0x34
#define MT6375_BM         0x1A
#define BM_FGADC_CON2     0x6F
#define BM_FGADC_CON3     0x70
#define BM_FGADC_CAR      0x78
#define BM_FGADC_CUR      0xE7
#define BM_SYSTEM_INFO    0xF9
#define MT6375_TCPC       0x4E
#define MT6375_HK2        0x64
#define PMU_CHG_TOP1      0x20
#define PMU_CHG_AICR      0x22
#define PMU_CHG_MIVR      0x23
#define PMU_CHG_VCHG      0x25
#define PMU_CHG_ICHG      0x26
#define PMU_CHG_EOC       0x28
#define PMU_CHG_WDT       0x2A
#define PMU_CHG_STAT      0x34
#define PMU_BC12_FUNC     0x50
#define PMU_BC12_STAT     0x51
#define PMU_ADC_CFG1      0xA4
#define PMU_ADC_CFG3      0xA6
#define PMU_ADC_CH1       0xAA
#define ADC_VBUS          1
#define ADC_VBAT          4
#define ADC_IBUS          5
#define ADC_TJ            8
#define HK2_OUT_BATON     0x08
#define HK2_OUT_VREF      0x0A
#define HK2_RQST0         0x38
#define TCPC_ROLE_CTRL    0x1A
#define TCPC_CC_STATUS    0x1D
#define TCPC_SYSCTRL2     0x90
#define PMU_PAS_CODE1     0x07
#define PMU_CHG_TOP2      0x21
#define PMU_CHG_VSYS      0x29
#define PMU_OTG_V         0x31
#define PMU_OTG_C         0x32
#define PMU_CHG_DUMY0     0x35
#define PMU_CHG_HD_BUCK5  0x40
#define TOP1_OTG_EN       0x04
#define PMU_CHG_STAT0     0xE0

#define FULL_UAH          5025700LL
#define NOMINAL_MV        3870LL
#define FULL_MWH          ((ULONG)(FULL_UAH * NOMINAL_MV / 1000000LL))
#define CAR_PAH           84700LL
#define CUR_NUA           607700LL

typedef struct {
    WDFDEVICE   Device;
    WDFWAITLOCK Lock;
    WDFTIMER    Timer;
    PVOID       ClassHandle;
    ULONG       Tag;
    volatile UCHAR *I2c;
    BOOLEAN     Started;
    LONG        Soc0;
    LONG        Car0;
    LONG        LastCurrentMa;
    LONG        LastSocTenths;
    BOOLEAN     Online;
    LONG        Mv;
    LONG        SetInMa, SetChgMa, SetCvMv;
    ULONG       Ticks;
    LONG        HotMa;
    ULONG       HotTick;
    BOOLEAN     Stopping, Awake;
    WDFTIMER    PortTimer;
    ULONG       Port, PortTicks, PortBad, PortFaults, PortLogs;
    BOOLEAN     PortRuns, Boost, PortRp;
    UCHAR       PortCc, BoostSaved[4], Bc12, PathAddr, PathSaved[3];
    LONG        PortVbus, PortIbus;
} DEVCTX, *PDEVCTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVCTX, Ctx)

static USHORT R16(PDEVCTX c, ULONG o) { return READ_REGISTER_USHORT((volatile USHORT *)(c->I2c + o)); }
static VOID   W16(PDEVCTX c, ULONG o, USHORT v) { WRITE_REGISTER_USHORT((volatile USHORT *)(c->I2c + o), v); }

static NTSTATUS I2cXfer(PDEVCTX c, UCHAR addr, const UCHAR *w, ULONG wlen, UCHAR *r, ULONG rlen)
{
    USHORT ctl, st = 0;
    ULONG  i, t;
    if (c->I2c == NULL || wlen == 0 || wlen > 16 || rlen > 16) return STATUS_INVALID_PARAMETER;
    ctl = R16(c, I2C_CONTROL) & (USHORT)~(CTL_DIR_CHANGE | CTL_RS | CTL_DMA_EN);
    if (rlen) ctl |= CTL_DIR_CHANGE | CTL_RS;
    W16(c, I2C_CONTROL, ctl);
    W16(c, I2C_SLAVE_ADDR, (USHORT)(addr << 1));
    W16(c, I2C_INTR_STAT, ST_ALL);
    W16(c, I2C_FIFO_ADDR_CLR, 1);
    W16(c, I2C_INTR_MASK, ST_ALL);
    W16(c, I2C_TRANSFER_LEN, (USHORT)wlen);
    W16(c, I2C_TRANSFER_AUX, (USHORT)rlen);
    W16(c, I2C_TRANSAC_LEN, rlen ? 2 : 1);
    for (i = 0; i < wlen; i++) WRITE_REGISTER_UCHAR((volatile UCHAR *)(c->I2c + I2C_DATA_PORT), w[i]);
    W16(c, I2C_START, START_TRANSAC | START_RS_MUL_TRIG);
    for (t = 0; t < 2000; t++) {
        st = R16(c, I2C_INTR_STAT);
        if (st & (ST_COMP | ST_ACKERR | ST_HS_NACKERR | ST_ARB_LOST)) break;
        KeStallExecutionProcessor(10);
    }
    W16(c, I2C_INTR_STAT, st);
    W16(c, I2C_INTR_MASK, 0);
    if (!(st & ST_COMP) || (st & (ST_ACKERR | ST_HS_NACKERR | ST_ARB_LOST))) {
        W16(c, I2C_FIFO_ADDR_CLR, 1);
        return STATUS_IO_DEVICE_ERROR;
    }
    for (i = 0; i < rlen; i++) r[i] = READ_REGISTER_UCHAR((volatile UCHAR *)(c->I2c + I2C_DATA_PORT));
    return STATUS_SUCCESS;
}

static NTSTATUS RegRead(PDEVCTX c, UCHAR addr, UCHAR reg, UCHAR *buf, ULONG n) { return I2cXfer(c, addr, &reg, 1, buf, n); }
static NTSTATUS RegWrite(PDEVCTX c, UCHAR addr, UCHAR reg, UCHAR v) { UCHAR b[2] = { reg, v }; return I2cXfer(c, addr, b, 2, NULL, 0); }

static NTSTATUS GaugeRead(PDEVCTX c, LONG *car, LONG *curMa)
{
    UCHAR con3, st = 0, b[4], ib[2];
    ULONG i;
    NTSTATUS s = RegRead(c, MT6375_BM, BM_FGADC_CON3, &con3, 1);
    if (!NT_SUCCESS(s)) return s;
    RegWrite(c, MT6375_BM, BM_FGADC_CON3, con3 | 0x01);
    for (i = 0; i < 100; i++) { if (NT_SUCCESS(RegRead(c, MT6375_BM, BM_FGADC_CON2, &st, 1)) && (st & 0x80)) break; }
    s = RegRead(c, MT6375_BM, BM_FGADC_CAR, b, 4);
    if (NT_SUCCESS(s)) s = RegRead(c, MT6375_BM, BM_FGADC_CUR, ib, 2);
    RegWrite(c, MT6375_BM, BM_FGADC_CON3, (UCHAR)((con3 & ~0x01) | 0x08));
    for (i = 0; i < 100; i++) { if (NT_SUCCESS(RegRead(c, MT6375_BM, BM_FGADC_CON2, &st, 1)) && !(st & 0x80)) break; }
    RegWrite(c, MT6375_BM, BM_FGADC_CON3, (UCHAR)(con3 & ~0x09));
    if (!NT_SUCCESS(s)) return s;
    *car = (LONG)((ULONG)b[0] | (ULONG)b[1] << 8 | (ULONG)b[2] << 16 | (ULONG)b[3] << 24);
    *curMa = (LONG)((LONGLONG)(SHORT)(ib[0] | ib[1] << 8) * CUR_NUA / 1000000LL);
    return STATUS_SUCCESS;
}

static NTSTATUS Measure(PDEVCTX c, LONG *socTenths, LONG *curMa, BOOLEAN *online)
{
    LONG car, cur;
    UCHAR top1 = 0;
    NTSTATUS s = GaugeRead(c, &car, &cur);
    if (!NT_SUCCESS(s)) return s;
    if (!c->Started) {
        UCHAR si[2];
        s = RegRead(c, MT6375_BM, BM_SYSTEM_INFO, si, 2);
        if (!NT_SUCCESS(s)) return s;
        c->Soc0 = (LONG)(((ULONG)si[0] | (ULONG)si[1] << 8) >> 9);
        if (c->Soc0 > 100) c->Soc0 = 100;
        c->Car0 = car;
        c->Started = TRUE;
    }
    {
        LONGLONG dPah = (LONGLONG)(car - c->Car0) * CAR_PAH;
        LONGLONG t = (LONGLONG)c->Soc0 * 10 + dPah / (FULL_UAH * 1000);
        if (t < 0) t = 0;
        if (t > 1000) t = 1000;
        *socTenths = (LONG)t;
    }
    *curMa = cur;
    *online = !c->Boost && NT_SUCCESS(RegRead(c, MT6375_PMU, PMU_CHG_STAT0, &top1, 1)) && (top1 & 0x01);
    if (*online && cur >= 0 && cur < 60 && *socTenths >= 980) *socTenths = 1000;
    return STATUS_SUCCESS;
}

#define CHG_KEY L"MwBattery\\Charge"

static VOID SleepMs(ULONG ms) { LARGE_INTEGER t; t.QuadPart = -10000LL * ms; KeDelayExecutionThread(KernelMode, FALSE, &t); }

static BOOLEAN AdcRead(PDEVCTX c, ULONG chan, LONG *raw)
{
    UCHAR v = 0, b[2];
    ULONG i;
    if (!NT_SUCCESS(RegRead(c, MT6375_PMU, PMU_ADC_CFG1, &v, 1))) return FALSE;
    if (!(v & 0x80) && !NT_SUCCESS(RegWrite(c, MT6375_PMU, PMU_ADC_CFG1, v | 0x80))) return FALSE;
    if (!NT_SUCCESS(RegWrite(c, MT6375_PMU, PMU_ADC_CFG3, (UCHAR)(chan << 4)))) return FALSE;
    for (i = 0; i < 10; i++) {
        SleepMs(5);
        if (NT_SUCCESS(RegRead(c, MT6375_PMU, PMU_ADC_CFG3, &v, 1)) && !(v & 0xF0)) break;
    }
    if (i == 10 || !NT_SUCCESS(RegRead(c, MT6375_PMU, (UCHAR)(PMU_ADC_CH1 + (chan - 1) * 2), b, 2))) return FALSE;
    *raw = b[0] << 8 | b[1];
    return TRUE;
}

static BOOLEAN AuxRead(PDEVCTX c, UCHAR request, UCHAR out, LONG *raw)
{
    UCHAR b[2] = { 0, 0 };
    ULONG i;
    if (!NT_SUCCESS(RegWrite(c, MT6375_HK2, HK2_RQST0, request))) return FALSE;
    for (i = 0; i < 6; i++) {
        SleepMs(2);
        if (NT_SUCCESS(RegRead(c, MT6375_HK2, out, b, 2)) && (b[1] & 0x80)) { *raw = (b[0] | b[1] << 8) & 0xFFF; return TRUE; }
    }
    return FALSE;
}

static BOOLEAN BatteryTemp(PDEVCTX c, LONG *degC)
{
    static const struct { LONG t, r; } tab[] = {
        { -20, 68237 }, { -15, 53650 }, { -10, 42506 }, { -5, 33892 }, { 0, 27219 }, { 5, 22021 }, { 10, 17926 },
        { 15, 14674 }, { 20, 12081 }, { 25, 10000 }, { 30, 8315 }, { 35, 6948 }, { 40, 5834 }, { 45, 4917 },
        { 50, 4161 }, { 55, 3535 }, { 60, 3014 }, { 65, 2586 }, { 70, 2228 } };
    LONG  v, ref, r;
    ULONG i;
    if (!AuxRead(c, 0x08, HK2_OUT_BATON, &v) || !AuxRead(c, 0x10, HK2_OUT_VREF, &ref) || v < 40 || ref <= v) return FALSE;
    r = 24000 * v / (ref - v);
    if (r > tab[0].r || r < tab[ARRAYSIZE(tab) - 1].r) return FALSE;
    for (i = 1; i < ARRAYSIZE(tab) - 1 && r < tab[i].r; i++) { }
    *degC = tab[i].t - 5 * (r - tab[i].r) / (tab[i - 1].r - tab[i].r);
    return TRUE;
}

static ULONG Setting(PCWSTR name, ULONG def)
{
    ULONG v = def;
    RTL_QUERY_REGISTRY_TABLE q[2];
    RtlZeroMemory(q, sizeof(q));
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    q[0].Name = (PWSTR)name;
    q[0].EntryContext = &v;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_NONE;
    return NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_SERVICES, CHG_KEY, q, NULL, NULL)) ? v : def;
}

static VOID SetField(PDEVCTX c, UCHAR reg, UCHAR mask, LONG value)
{
    UCHAR v;
    if (NT_SUCCESS(RegRead(c, MT6375_PMU, reg, &v, 1)) && (v & mask) != (UCHAR)value)
        RegWrite(c, MT6375_PMU, reg, (UCHAR)((v & ~mask) | value));
}

static VOID ChargerSet(PDEVCTX c, LONG inMa, LONG chgMa, LONG cvMv)
{
    SetField(c, PMU_CHG_VCHG, 0x7F, (cvMv - 3900) / 10);
    if (chgMa > 0) SetField(c, PMU_CHG_ICHG, 0x3F, (chgMa - 300) / 50 + 6);
    SetField(c, PMU_CHG_EOC, 0xF2, 0x42);
    SetField(c, PMU_CHG_MIVR, 0x7F, (4500 - 3900) / 100);
    SetField(c, PMU_CHG_AICR, 0xFF, (inMa - 100) / 25 + 2);
    SetField(c, PMU_CHG_WDT, 0x08, 0);
    SetField(c, PMU_CHG_TOP1, 0x09, chgMa > 0 ? 1 : 0);
    c->SetInMa = inMa; c->SetChgMa = chgMa; c->SetCvMv = cvMv;
}

static VOID ChargerSlow(PDEVCTX c)
{
    if (c->SetInMa == 0) return;
    ChargerSet(c, 500, 500, 4450);
    c->SetInMa = c->SetChgMa = c->SetCvMv = 0;
}

static LONG HotLimit(PDEVCTX c, LONG tbat, LONG tj, LONG chgMa)
{
    LONG low = max(300, min((LONG)Setting(L"HotChargeMa", 500), 3000));
    BOOLEAN hot = tbat >= 43 || tj >= 64, cool = tbat <= 40 && tj <= 58;
    if (c->LastSocTenths < 150) low = max(low, 1000);
    if (hot && (c->HotMa == 0 || c->Ticks - c->HotTick >= 3)) {
        c->HotMa = c->HotMa == 0 ? max(low, 1000) : low;
        c->HotTick = c->Ticks;
    } else if (!cool && !hot) {
        c->HotTick = c->Ticks;
    } else if (cool && c->HotMa != 0 && c->Ticks - c->HotTick >= 3) {
        c->HotMa = c->HotMa < 1000 ? 1000 : 0;
        c->HotTick = c->Ticks;
    }
    return c->HotMa ? min(chgMa, max(c->HotMa, low)) : chgMa;
}

static VOID ChargeTick(PDEVCTX c)
{
    LONG    vbus = 0, vbat = 0, ibus = 0, tj = 0, tbat = -99, inMa, chgMa = 0, cv = 4450, cap;
    UCHAR   r[16] = { 0 }, cc = 0xFF, role = 0xFF, port = 0, st = 0, hd = 0;
    BOOLEAN haveT, haveV, online;
    ULONG   level = 0, mode;
    WCHAR   line[256], name[8];

    if (c->I2c == NULL || !c->Awake) return;
    mode = Setting(L"Mode", 1);
    haveV = AdcRead(c, ADC_VBAT, &vbat);
    vbat = vbat * 5 / 4;
    if (AdcRead(c, ADC_VBUS, &vbus)) vbus = vbus * 25 / 4;
    if (AdcRead(c, ADC_IBUS, &ibus)) ibus = ibus * 5 / 2;
    if (AdcRead(c, ADC_TJ, &tj)) tj -= 56;
    haveT = BatteryTemp(c, &tbat);
    if (haveV && vbat > 2500 && vbat < 4700) c->Mv = vbat;
    RegRead(c, MT6375_TCPC, TCPC_CC_STATUS, &cc, 1);
    RegRead(c, MT6375_TCPC, TCPC_ROLE_CTRL, &role, 1);
    RegRead(c, MT6375_PMU, PMU_BC12_STAT, &port, 1);
    RegRead(c, MT6375_PMU, PMU_CHG_STAT0, &st, 1);
    RegRead(c, MT6375_PMU, PMU_CHG_STAT, &hd, 1);
    online = (st & 0x01) != 0 && !c->Boost;

    if (cc != 0xFF && (cc & 0x10) && !(cc & 0x20)) level = max(cc & 3, (cc >> 2) & 3);
    inMa = level == 3 ? 3000 : level == 2 ? 1500 : (port & 0x0F) >= 14 ? 1500 : 500;
    if (haveT) {
        if (tbat < 0 || tbat >= 50) chgMa = 0;
        else if (tbat < 15) chgMa = 1000;
        else if (tbat < 45) chgMa = 3000;
        else { chgMa = 1000; cv = 4200; }
        if (tj >= 95 && chgMa > 1000) chgMa = 1000;
        if (chgMa > 0) chgMa = HotLimit(c, tbat, tj, chgMa);
    }
    cap = (LONG)Setting(L"MaxInputMa", 3000);
    inMa = max(100, min(inMa, min(cap, 3000)));
    cap = (LONG)Setting(L"MaxChargeMa", 3000);
    if (chgMa > 0) chgMa = max(300, min(chgMa, min(cap, 3000)));

    if (c->Boost) { }
    else if (mode != 0 && haveT && haveV && online) ChargerSet(c, inMa, chgMa, cv);
    else ChargerSlow(c);

    RegRead(c, MT6375_PMU, PMU_CHG_TOP1, r, 16);
    RtlStringCbPrintfW(line, sizeof(line),
        L"%u m%u on%u soc%d ibat%d vbat%d vbus%d ibus%d tbat%d tj%d cc%02x role%02x port%02x st%02x want %d/%d/%d hot%d regs %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
        c->Ticks, mode, online, c->LastSocTenths, c->LastCurrentMa, vbat, vbus, ibus, haveT ? tbat : -99, tj, cc, role, port, hd,
        inMa, chgMa, cv, c->HotMa, r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12], r[13]);
    if (c->Ticks == 0) RtlCreateRegistryKey(RTL_REGISTRY_SERVICES, CHG_KEY);
    RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, CHG_KEY, L"Now", REG_SZ, line, (ULONG)((wcslen(line) + 1) * sizeof(WCHAR)));
    if (c->Ticks % 3 == 0) {
        RtlStringCbPrintfW(name, sizeof(name), L"Log%02u", c->Ticks / 3 % 64);
        RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, CHG_KEY, name, REG_SZ, line, (ULONG)((wcslen(line) + 1) * sizeof(WCHAR)));
    }
    c->Ticks++;
}

enum { PORT_OFF, PORT_LOOK, PORT_DEVICE, PORT_POWER, PORT_CHARGER, PORT_FAULT };

static VOID PortSay(PDEVCTX c, PCWSTR what)
{
    static const PCWSTR st[] = { L"off", L"looking", L"device", L"5V on", L"charger", L"fault" };
    WCHAR line[128], name[12];
    LARGE_INTEGER t;
    KeQuerySystemTime(&t);
    RtlStringCbPrintfW(line, sizeof(line), L"%u.%03u %s: %s cc%02x vbus%d ibus%d", (ULONG)(t.QuadPart / 10000000 % 86400),
        (ULONG)(t.QuadPart / 10000 % 1000), st[c->Port], what, c->PortCc, c->PortVbus, c->PortIbus);
    RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, CHG_KEY, L"Port", REG_SZ, line, (ULONG)((wcslen(line) + 1) * sizeof(WCHAR)));
    RtlStringCbPrintfW(name, sizeof(name), L"PortLog%02u", c->PortLogs++ % 32);
    RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, CHG_KEY, name, REG_SZ, line, (ULONG)((wcslen(line) + 1) * sizeof(WCHAR)));
}

static VOID PortState(PDEVCTX c, ULONG state, PCWSTR why)
{
    c->Port = state;
    c->PortTicks = c->PortBad = 0;
    PortSay(c, why);
}

#define PATH_I2C_PA   0x11ED4000ull
#define PATH_PART     0x22
#define PATH_CTRL2    0x0F
#define PATH_CTRL3    0x10
#define PATH_CTRL6    0x40

static BOOLEAN Path(PDEVCTX c, BOOLEAN on)
{
    static const UCHAR addrs[2] = { 0x65, 0x6A };
    volatile UCHAR *own = c->I2c, *bus;
    PHYSICAL_ADDRESS pa;
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\KernelObjects\\MwI2cBus9");
    LARGE_INTEGER t;
    HANDLE h = NULL;
    PKEVENT ev;
    UCHAR  a = c->PathAddr, id[2] = { 0, 0 }, r[2] = { 0, 0 };
    ULONG  i, note;
    BOOLEAN ok = FALSE;
    if (!on && !a) return TRUE;
    pa.QuadPart = PATH_I2C_PA;
    bus = (volatile UCHAR *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (!bus) return FALSE;
    ev = IoCreateSynchronizationEvent(&name, &h);
    t.QuadPart = -10000LL * 500;
    if (ev) KeWaitForSingleObject(ev, Executive, KernelMode, FALSE, &t);
    c->I2c = bus;
    if (on) {
        for (i = 0; i < 2 && !a; i++) if (NT_SUCCESS(RegRead(c, addrs[i], PATH_PART, &id[i], 1)) && id[i] == 0x41) a = addrs[i];
        if (a && NT_SUCCESS(RegRead(c, a, PATH_CTRL2, &c->PathSaved[0], 1)) && NT_SUCCESS(RegRead(c, a, PATH_CTRL6, &c->PathSaved[1], 1)) &&
            NT_SUCCESS(RegRead(c, a, PATH_CTRL3, &c->PathSaved[2], 1))) {
            c->PathAddr = a;
            ok = NT_SUCCESS(RegWrite(c, a, PATH_CTRL3, c->PathSaved[2] | 0x04)) &&
                 NT_SUCCESS(RegWrite(c, a, PATH_CTRL2, c->PathSaved[0] | 0x20)) &&
                 NT_SUCCESS(RegWrite(c, a, PATH_CTRL6, c->PathSaved[1] | 0x40));
            SleepMs(5);
            ok = ok && NT_SUCCESS(RegWrite(c, a, PATH_CTRL6, c->PathSaved[1] | 0x60));
        }
    } else {
        ok = TRUE;
        for (i = 0; i < 3; i++) {
            ok = NT_SUCCESS(RegWrite(c, a, PATH_CTRL6, c->PathSaved[1])) && NT_SUCCESS(RegWrite(c, a, PATH_CTRL2, c->PathSaved[0])) &&
                 NT_SUCCESS(RegWrite(c, a, PATH_CTRL3, c->PathSaved[2]));
            if (ok) break;
        }
        c->PathAddr = 0;
    }
    if (a) { RegRead(c, a, PATH_CTRL2, &r[0], 1); RegRead(c, a, PATH_CTRL6, &r[1], 1); }
    if (on && ok) ok = (r[0] & 0x20) && (r[1] & 0x60) == 0x60;
    c->I2c = own;
    if (ev) { KeSetEvent(ev, IO_NO_INCREMENT, FALSE); ZwClose(h); }
    MmUnmapIoSpace((PVOID)bus, PAGE_SIZE);
    note = (ULONG)a << 24 | (ULONG)(a ? 0x41 : id[0]) << 16 | (ULONG)r[0] << 8 | r[1];
    RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, CHG_KEY, on ? L"PathOn" : L"PathOff", REG_DWORD, &note, sizeof(note));
    if (on) {
        note = (ULONG)c->PathSaved[2] << 16 | (ULONG)c->PathSaved[0] << 8 | c->PathSaved[1];
        RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, CHG_KEY, L"PathWas", REG_DWORD, &note, sizeof(note));
    }
    return ok;
}

static BOOLEAN BoostOn(PDEVCTX c)
{
    static const struct { UCHAR reg, mask, val; } set[4] = {
        { PMU_CHG_TOP2, 0xC0, 0x00 }, { PMU_CHG_DUMY0, 0x03, 0x03 }, { PMU_CHG_HD_BUCK5, 0xC0, 0xC0 }, { PMU_CHG_VSYS, 0x80, 0x00 } };
    ULONG   i, done = 0;
    UCHAR   v = 0;
    BOOLEAN ok;
    if (!NT_SUCCESS(RegWrite(c, MT6375_PMU, PMU_PAS_CODE1, 0x69))) return FALSE;
    for (i = 0; i < 4; i++) {
        if (!NT_SUCCESS(RegRead(c, MT6375_PMU, set[i].reg, &c->BoostSaved[i], 1))) break;
        if (!NT_SUCCESS(RegWrite(c, MT6375_PMU, set[i].reg, (UCHAR)((c->BoostSaved[i] & ~set[i].mask) | set[i].val)))) break;
        done++;
    }
    ok = done == 4;
    if (ok) {
        SetField(c, PMU_OTG_V, 0x3F, 20 + (5000 - 4850) / 25);
        SetField(c, PMU_OTG_C, 0x07, 2);
        ok = NT_SUCCESS(RegRead(c, MT6375_PMU, PMU_OTG_V, &v, 1)) && (v & 0x3F) == 26 &&
             NT_SUCCESS(RegRead(c, MT6375_PMU, PMU_OTG_C, &v, 1)) && (v & 0x07) == 2;
    }
    if (ok) {
        SetField(c, PMU_CHG_TOP1, TOP1_OTG_EN, TOP1_OTG_EN);
        ok = NT_SUCCESS(RegRead(c, MT6375_PMU, PMU_CHG_TOP1, &v, 1)) && (v & TOP1_OTG_EN);
    }
    if (ok) c->Boost = TRUE;
    else {
        SetField(c, PMU_CHG_TOP1, TOP1_OTG_EN, 0);
        for (i = 0; i < done; i++) RegWrite(c, MT6375_PMU, set[i].reg, c->BoostSaved[i]);
    }
    RegWrite(c, MT6375_PMU, PMU_PAS_CODE1, 0);
    return ok;
}

static VOID BoostOff(PDEVCTX c)
{
    static const UCHAR reg[4] = { PMU_CHG_TOP2, PMU_CHG_DUMY0, PMU_CHG_HD_BUCK5, PMU_CHG_VSYS };
    ULONG i;
    if (!c->Boost) return;
    Path(c, FALSE);
    for (i = 0; i < 3; i++) {
        UCHAR v;
        SetField(c, PMU_CHG_TOP1, TOP1_OTG_EN, 0);
        if (NT_SUCCESS(RegRead(c, MT6375_PMU, PMU_CHG_TOP1, &v, 1)) && !(v & TOP1_OTG_EN)) break;
    }
    RegWrite(c, MT6375_PMU, PMU_PAS_CODE1, 0x69);
    for (i = 0; i < 4; i++) RegWrite(c, MT6375_PMU, reg[i], c->BoostSaved[i]);
    RegWrite(c, MT6375_PMU, PMU_PAS_CODE1, 0);
    c->Boost = FALSE;
}

static VOID PortRegs(PDEVCTX c, PCWSTR name)
{
    static const UCHAR from[] = { 0x10, 0x20, 0x80, 0x90, 0xA0, 0xB0, 0xC0, 0xD0 };
    UCHAR r[16];
    WCHAR line[8 * 38];
    ULONG i, j, n = 0;
    line[0] = 0;
    for (i = 0; i < ARRAYSIZE(from); i++) {
        if (!NT_SUCCESS(RegRead(c, MT6375_TCPC, from[i], r, 16))) RtlZeroMemory(r, 16);
        RtlStringCchPrintfW(line + n, ARRAYSIZE(line) - n, L"%02x:", from[i]);
        n += 3;
        for (j = 0; j < 16; j++, n += 2) RtlStringCchPrintfW(line + n, ARRAYSIZE(line) - n, L"%02x", r[j]);
        RtlStringCchPrintfW(line + n, ARRAYSIZE(line) - n, L" ");
        n++;
    }
    RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, CHG_KEY, name, REG_SZ, line, (n + 1) * sizeof(WCHAR));
}

static VOID PortInit(PDEVCTX c)
{
    static const UCHAR init[][3] = {
        { 0x8F, 0xFF, 0xA0 },
        { 0x19, 0xDF, 0x00 },
        { 0xB1, 0x00, 0x0A }, { 0xB2, 0x00, 0x04 }, { 0xB3, 0x00, 0x4A }, { 0xB4, 0x00, 0x01 },
        { 0x80, 0x00, 0x74 }, { 0x81, 0x00, 0x3A }, { 0x82, 0x00, 0x82 }, { 0x86, 0x00, 0x36 }, { 0xAC, 0x00, 0x3C },
        { 0x8C, 0x00, 0x11 }, { 0xC8, 0x00, 0x0A }, { 0xCA, 0xFF, 0x10 },
        { 0x1C, 0xF7, 0x00 },
        { TCPC_SYSCTRL2, 0x00, 0x03 },
    };
    ULONG i;
    UCHAR v, r[16];
    PortRegs(c, L"Regs0");
    for (i = 0; i < ARRAYSIZE(init); i++) {
        v = 0;
        if (init[i][1] && !NT_SUCCESS(RegRead(c, MT6375_TCPC, init[i][0], &v, 1))) continue;
        RegWrite(c, MT6375_TCPC, init[i][0], (UCHAR)((v & init[i][1]) | init[i][2]));
    }
    PortRegs(c, L"Regs1");
    if (NT_SUCCESS(RegRead(c, MT6375_PMU, PMU_BC12_FUNC, r, 16))) {
        ULONG a = r[0] | r[1] << 8 | r[2] << 16 | (ULONG)r[3] << 24, b = r[4] | r[5] << 8 | r[6] << 16 | (ULONG)r[7] << 24;
        RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, CHG_KEY, L"Bc12a", REG_DWORD, &a, sizeof(a));
        RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, CHG_KEY, L"Bc12b", REG_DWORD, &b, sizeof(b));
        c->Bc12 = r[0] & 0x80;
        SetField(c, PMU_BC12_FUNC, 0x80, 0);
    }
}

static BOOLEAN PortVolts(PDEVCTX c)
{
    LONG v;
    if (!AdcRead(c, ADC_VBUS, &v)) return FALSE;
    c->PortVbus = v * 25 / 4;
    return TRUE;
}

static BOOLEAN PortFree(PDEVCTX c) { return PortVolts(c) && c->PortVbus < 1000; }

static VOID PortLook(PDEVCTX c, PCWSTR why)
{
    RegWrite(c, MT6375_TCPC, TCPC_SYSCTRL2, 0x03);
    c->PortRp = PortFree(c);
    RegWrite(c, MT6375_TCPC, TCPC_ROLE_CTRL, c->PortRp ? 0x05 : 0x0A);
    PortState(c, PORT_LOOK, why);
}

static VOID PortStop(PDEVCTX c)
{
    BoostOff(c);
    if (!c->PortRuns) return;
    RegWrite(c, MT6375_TCPC, TCPC_ROLE_CTRL, 0x0A);
    if (c->Bc12) SetField(c, PMU_BC12_FUNC, 0x80, 0x80);
    c->PortRuns = FALSE;
    PortState(c, PORT_OFF, L"stopped");
}

static VOID PortTick(PDEVCTX c)
{
    UCHAR   cc = 0xFF, top1 = 0;
    ULONG   c1, c2;
    LONG    v;
    BOOLEAN device;

    c->PortTicks++;
    if (!NT_SUCCESS(RegRead(c, MT6375_TCPC, TCPC_CC_STATUS, &cc, 1))) {
        if (++c->PortBad >= 5) { BoostOff(c); PortState(c, PORT_FAULT, L"no answer from the port chip"); }
        return;
    }
    c->PortCc = cc;
    c1 = cc & 3; c2 = (cc >> 2) & 3;
    device = !(cc & 0x20) && (c1 == 2) != (c2 == 2);
    switch (c->Port) {
    case PORT_LOOK:
        if (c->PortRp && device) PortState(c, PORT_DEVICE, L"found");
        else if (!c->PortRp && (c1 | c2)) PortState(c, PORT_CHARGER, L"found");
        else if (c->PortTicks % 2 == 0) {
            if (!c->PortRp && !PortFree(c)) return;
            c->PortRp = !c->PortRp;
            RegWrite(c, MT6375_TCPC, TCPC_ROLE_CTRL, c->PortRp ? 0x05 : 0x0A);
        }
        return;
    case PORT_DEVICE:
        if (!device) { if (++c->PortBad >= 3) PortLook(c, L"device gone"); return; }
        if (c->PortTicks < 3) return;
        if (!PortVolts(c) || c->PortVbus > 800) {
            if (c->PortTicks > 20) PortState(c, PORT_FAULT, L"there is voltage already");
            return;
        }
        if (!AdcRead(c, ADC_VBAT, &v) || v * 5 / 4 < 3500 || !AdcRead(c, ADC_TJ, &v) || v - 56 >= 85) {
            PortState(c, PORT_FAULT, L"battery low or chip hot");
            return;
        }
        if (BoostOn(c)) {
            SleepMs(20);
            if (Path(c, TRUE)) PortState(c, PORT_POWER, L"switched on");
            else { BoostOff(c); PortState(c, PORT_FAULT, L"the way to the port stays closed"); }
        } else PortState(c, PORT_FAULT, L"5 V can't be switched on");
        return;
    case PORT_POWER:
        if (!device) {
            if (++c->PortBad >= 2) { BoostOff(c); PortLook(c, L"device gone"); }
            return;
        }
        c->PortBad = 0;
        if (c->PortTicks < 5 || c->PortTicks % 5) return;
        if (AdcRead(c, ADC_IBUS, &v)) c->PortIbus = v * 5 / 2;
        if (!NT_SUCCESS(RegRead(c, MT6375_PMU, PMU_CHG_TOP1, &top1, 1)) || !(top1 & TOP1_OTG_EN) || !PortVolts(c) ||
            c->PortVbus < 4300 || c->PortVbus > 5700) {
            PortSay(c, L"5 V broke down");
            BoostOff(c);
            PortState(c, PORT_FAULT, L"switched off");
            return;
        }
        if (c->PortTicks == 5 || c->PortTicks % 100 == 0) PortSay(c, L"running");
        if (c->PortTicks == 100) c->PortFaults = 0;
        if (c->PortTicks % 50 == 0 && ((AdcRead(c, ADC_VBAT, &v) && v * 5 / 4 < 3300) || (AdcRead(c, ADC_TJ, &v) && v - 56 >= 95))) {
            BoostOff(c);
            PortState(c, PORT_FAULT, L"battery low or chip hot");
        }
        return;
    case PORT_CHARGER:
        if (c1 | c2) { c->PortBad = 0; return; }
        if (++c->PortBad >= 5 && PortVolts(c) && c->PortVbus < 1000) PortLook(c, L"charger gone");
        return;
    case PORT_FAULT:
        if (c->PortTicks == 1) { RegWrite(c, MT6375_TCPC, TCPC_ROLE_CTRL, 0x0A); c->PortFaults++; }
        if (c->PortTicks >= (c->PortFaults < 5 ? 50u : 600u)) PortLook(c, L"trying again");
        return;
    }
}

static VOID EvtPortTimer(WDFTIMER Timer)
{
    PDEVCTX c = Ctx(WdfTimerGetParentObject(Timer));
    BOOLEAN again;
    WdfWaitLockAcquire(c->Lock, NULL);
    if (c->I2c && c->Awake && c->PortRuns) PortTick(c);
    again = c->PortRuns && !c->Stopping;
    WdfWaitLockRelease(c->Lock);
    if (again) WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_MS(100));
}

static VOID PortCheck(PDEVCTX c)
{
    BOOLEAN on;
    if (c->I2c == NULL || !c->Awake || c->Stopping) return;
    on = Setting(L"Host", 0) == 1;
    if (on && !c->PortRuns) {
        c->PortRuns = TRUE;
        c->PortFaults = 0;
        PortInit(c);
        PortLook(c, L"started");
        WdfTimerStart(c->PortTimer, WDF_REL_TIMEOUT_IN_MS(100));
    } else if (!on && c->PortRuns) PortStop(c);
}

static NTSTATUS QueryTag(PVOID Context, PULONG BatteryTag)
{
    PDEVCTX c = (PDEVCTX)Context;
    *BatteryTag = c->Tag;
    return c->Tag == BATTERY_TAG_INVALID ? STATUS_NO_SUCH_DEVICE : STATUS_SUCCESS;
}

static NTSTATUS PutString(PCWSTR s, PVOID Buffer, ULONG Len, PULONG Ret)
{
    ULONG n = (ULONG)((wcslen(s) + 1) * sizeof(WCHAR));
    *Ret = n;
    if (Len < n) return STATUS_BUFFER_TOO_SMALL;
    RtlCopyMemory(Buffer, s, n);
    return STATUS_SUCCESS;
}

static NTSTATUS QueryInformation(PVOID Context, ULONG BatteryTag, BATTERY_QUERY_INFORMATION_LEVEL Level, LONG AtRate,
                                 PVOID Buffer, ULONG BufferLength, PULONG ReturnedLength)
{
    PDEVCTX c = (PDEVCTX)Context;
    UNREFERENCED_PARAMETER(AtRate);
    *ReturnedLength = 0;
    if (BatteryTag != c->Tag) return STATUS_NO_SUCH_DEVICE;
    switch (Level) {
    case BatteryInformation: {
        BATTERY_INFORMATION bi;
        RtlZeroMemory(&bi, sizeof(bi));
        bi.Capabilities = BATTERY_SYSTEM_BATTERY;
        bi.Technology = 1;
        RtlCopyMemory(bi.Chemistry, "LION", 4);
        bi.DesignedCapacity = FULL_MWH;
        bi.FullChargedCapacity = FULL_MWH;
        bi.DefaultAlert1 = FULL_MWH * 7 / 100;
        bi.DefaultAlert2 = FULL_MWH * 4 / 100;
        *ReturnedLength = sizeof(bi);
        if (BufferLength < sizeof(bi)) return STATUS_BUFFER_TOO_SMALL;
        RtlCopyMemory(Buffer, &bi, sizeof(bi));
        return STATUS_SUCCESS;
    }
    case BatteryEstimatedTime: {
        ULONG secs = BATTERY_UNKNOWN_TIME;
        if (!c->Online && c->LastCurrentMa < -20) {
            LONGLONG mwh = (LONGLONG)c->LastSocTenths * FULL_MWH / 1000;
            LONGLONG mw = (LONGLONG)(-c->LastCurrentMa) * NOMINAL_MV / 1000;
            secs = (ULONG)(mwh * 3600 / mw);
        }
        *ReturnedLength = sizeof(ULONG);
        if (BufferLength < sizeof(ULONG)) return STATUS_BUFFER_TOO_SMALL;
        *(PULONG)Buffer = secs;
        return STATUS_SUCCESS;
    }
    case BatteryDeviceName:       return PutString(L"MT6375 battery", Buffer, BufferLength, ReturnedLength);
    case BatteryManufactureName:  return PutString(L"Motorola", Buffer, BufferLength, ReturnedLength);
    case BatteryUniqueID:         return PutString(L"cancunn-bat0", Buffer, BufferLength, ReturnedLength);
    default:                      return STATUS_INVALID_DEVICE_REQUEST;
    }
}

static NTSTATUS QueryStatus(PVOID Context, ULONG BatteryTag, PBATTERY_STATUS BatteryStatus)
{
    PDEVCTX  c = (PDEVCTX)Context;
    LONG     soc, cur;
    BOOLEAN  online;
    NTSTATUS s;
    if (BatteryTag != c->Tag) return STATUS_NO_SUCH_DEVICE;
    WdfWaitLockAcquire(c->Lock, NULL);
    s = Measure(c, &soc, &cur, &online);
    if (NT_SUCCESS(s)) { c->LastSocTenths = soc; c->LastCurrentMa = cur; c->Online = online; }
    WdfWaitLockRelease(c->Lock);
    RtlZeroMemory(BatteryStatus, sizeof(*BatteryStatus));
    if (!NT_SUCCESS(s)) {
        BatteryStatus->Capacity = BATTERY_UNKNOWN_CAPACITY;
        BatteryStatus->Voltage = BATTERY_UNKNOWN_VOLTAGE;
        BatteryStatus->Rate = BATTERY_UNKNOWN_RATE;
        return STATUS_SUCCESS;
    }
    if (online) BatteryStatus->PowerState |= BATTERY_POWER_ON_LINE;
    if (cur > 20) BatteryStatus->PowerState |= BATTERY_CHARGING;
    else if (cur < -20 && !online) BatteryStatus->PowerState |= BATTERY_DISCHARGING;
    if (soc <= 40) BatteryStatus->PowerState |= BATTERY_CRITICAL;
    BatteryStatus->Capacity = (ULONG)((LONGLONG)soc * FULL_MWH / 1000);
    BatteryStatus->Voltage = c->Mv ? (ULONG)c->Mv : (ULONG)NOMINAL_MV;
    BatteryStatus->Rate = (LONG)((LONGLONG)cur * (LONG)BatteryStatus->Voltage / 1000);
    return STATUS_SUCCESS;
}

static NTSTATUS SetStatusNotify(PVOID Context, ULONG BatteryTag, PBATTERY_NOTIFY BatteryNotify)
{
    PDEVCTX c = (PDEVCTX)Context;
    UNREFERENCED_PARAMETER(BatteryNotify);
    return BatteryTag == c->Tag ? STATUS_SUCCESS : STATUS_NO_SUCH_DEVICE;
}

static NTSTATUS DisableStatusNotify(PVOID Context) { UNREFERENCED_PARAMETER(Context); return STATUS_SUCCESS; }

static NTSTATUS SetInformation(PVOID Context, ULONG BatteryTag, BATTERY_SET_INFORMATION_LEVEL Level, PVOID Buffer)
{
    UNREFERENCED_PARAMETER(Context); UNREFERENCED_PARAMETER(BatteryTag);
    UNREFERENCED_PARAMETER(Level); UNREFERENCED_PARAMETER(Buffer);
    return STATUS_NOT_SUPPORTED;
}

static VOID EvtTimer(WDFTIMER Timer)
{
    PDEVCTX c = Ctx(WdfTimerGetParentObject(Timer));
    LONG    soc, cur;
    BOOLEAN online;
    WdfWaitLockAcquire(c->Lock, NULL);
    if (c->I2c && NT_SUCCESS(Measure(c, &soc, &cur, &online))) { c->LastSocTenths = soc; c->LastCurrentMa = cur; c->Online = online; }
    ChargeTick(c);
    PortCheck(c);
    WdfWaitLockRelease(c->Lock);
    if (c->Stopping) return;
    if (c->ClassHandle) BatteryClassStatusNotify(c->ClassHandle);
    WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_SEC(10));
}

static NTSTATUS EvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    PDEVCTX c = Ctx(Device);
    ULONG   i;
    UNREFERENCED_PARAMETER(Raw);
    for (i = 0; i < WdfCmResourceListGetCount(Translated); i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
        if (d->Type == CmResourceTypeMemory && c->I2c == NULL) {
            c->I2c = (volatile UCHAR *)MmMapIoSpaceEx(d->u.Memory.Start, d->u.Memory.Length, PAGE_READWRITE | PAGE_NOCACHE);
        }
    }
    return c->I2c ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}

static NTSTATUS EvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Previous)
{
    UNREFERENCED_PARAMETER(Previous);
    Ctx(Device)->Awake = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS EvtD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Target)
{
    PDEVCTX c = Ctx(Device);
    UNREFERENCED_PARAMETER(Target);
    WdfWaitLockAcquire(c->Lock, NULL);
    PortStop(c);
    c->Awake = FALSE;
    ChargerSlow(c);
    WdfWaitLockRelease(c->Lock);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    PDEVCTX c = Ctx(Device);
    UNREFERENCED_PARAMETER(Translated);
    WdfWaitLockAcquire(c->Lock, NULL);
    if (c->I2c) { MmUnmapIoSpace((PVOID)c->I2c, PAGE_SIZE); c->I2c = NULL; }
    WdfWaitLockRelease(c->Lock);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtSelfManagedIoInit(WDFDEVICE Device)
{
    PDEVCTX               c = Ctx(Device);
    BATTERY_MINIPORT_INFO mi;
    NTSTATUS              s;
    RtlZeroMemory(&mi, sizeof(mi));
    mi.MajorVersion = BATTERY_CLASS_MAJOR_VERSION;
    mi.MinorVersion = BATTERY_CLASS_MINOR_VERSION;
    mi.Context = c;
    mi.QueryTag = QueryTag;
    mi.QueryInformation = QueryInformation;
    mi.SetInformation = SetInformation;
    mi.QueryStatus = QueryStatus;
    mi.SetStatusNotify = SetStatusNotify;
    mi.DisableStatusNotify = DisableStatusNotify;
    mi.Pdo = WdfDeviceWdmGetPhysicalDevice(Device);
    mi.DeviceName = NULL;
    c->Tag = 1;
    s = BatteryClassInitializeDevice(&mi, &c->ClassHandle);
    {
        ULONG off = 0;
        RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, CHG_KEY, L"Host", REG_DWORD, &off, sizeof(off));
    }
    if (NT_SUCCESS(s)) WdfTimerStart(c->Timer, WDF_REL_TIMEOUT_IN_SEC(10));
    return s;
}

static VOID EvtSelfManagedIoCleanup(WDFDEVICE Device)
{
    PDEVCTX c = Ctx(Device);
    c->Stopping = TRUE;
    WdfTimerStop(c->Timer, TRUE);
    WdfTimerStop(c->PortTimer, TRUE);
    if (c->ClassHandle) { BatteryClassUnload(c->ClassHandle); c->ClassHandle = NULL; }
}

static NTSTATUS EvtWdmDeviceControl(WDFDEVICE Device, PIRP Irp)
{
    PDEVCTX  c = Ctx(Device);
    NTSTATUS s = STATUS_NOT_SUPPORTED;
    if (c->ClassHandle) s = BatteryClassIoctl(c->ClassHandle, Irp);
    if (s == STATUS_NOT_SUPPORTED) {
        IoSkipCurrentIrpStackLocation(Irp);
        s = WdfDeviceWdmDispatchPreprocessedIrp(Device, Irp);
    }
    return s;
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES        attr;
    WDF_TIMER_CONFIG             tc;
    WDFDEVICE                    dev;
    PDEVCTX                      c;
    NTSTATUS                     s;
    UCHAR                        minor = IRP_MJ_DEVICE_CONTROL;
    UNREFERENCED_PARAMETER(Driver);

    WdfDeviceInitSetPowerPolicyOwnership(Init, TRUE);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = EvtReleaseHardware;
    pnp.EvtDeviceD0Entry = EvtD0Entry;
    pnp.EvtDeviceD0Exit = EvtD0Exit;
    pnp.EvtDeviceSelfManagedIoInit = EvtSelfManagedIoInit;
    pnp.EvtDeviceSelfManagedIoCleanup = EvtSelfManagedIoCleanup;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);
    s = WdfDeviceInitAssignWdmIrpPreprocessCallback(Init, EvtWdmDeviceControl, IRP_MJ_DEVICE_CONTROL, &minor, 0);
    if (!NT_SUCCESS(s)) return s;

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, DEVCTX);
    s = WdfDeviceCreate(&Init, &attr, &dev);
    if (!NT_SUCCESS(s)) return s;
    c = Ctx(dev);
    c->Device = dev;
    c->Tag = BATTERY_TAG_INVALID;
    s = WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &c->Lock);
    if (!NT_SUCCESS(s)) return s;
    WDF_TIMER_CONFIG_INIT(&tc, EvtTimer);
    tc.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ExecutionLevel = WdfExecutionLevelPassive;
    attr.ParentObject = dev;
    s = WdfTimerCreate(&tc, &attr, &c->Timer);
    if (!NT_SUCCESS(s)) return s;
    WDF_TIMER_CONFIG_INIT(&tc, EvtPortTimer);
    tc.AutomaticSerialization = FALSE;
    return WdfTimerCreate(&tc, &attr, &c->PortTimer);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}

