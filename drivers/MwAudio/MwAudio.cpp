#define INITGUID
#include <portcls.h>
#include <ntstrsafe.h>

#define AFE_PA        0x11050000ull
#define AFE_LEN       0x2000
#define TOP_PA        0x10000000ull
#define APMIX_PA      0x1000C000ull
#define SPM_PA        0x1C001000ull
#define PERI_PA       0x11036000ull
#define GPIO_PA       0x10005000ull
#define I2C_PA        0x11ED4000ull
#define I2CCLK_PA     0x11ED5000ull

#define AUDIO_TOP0    0x0000
#define AUDIO_TOP3    0x000C
#define AFE_ON        0x0010
#define CONN0         0x0020
#define CONN1         0x0024
#define I2S3_CON      0x0040
#define CONN_24BIT    0x0048
#define DL1_CON       0x004C
#define DL1_BASE_MSB  0x0050
#define DL1_BASE      0x0054
#define DL1_CUR       0x005C
#define DL1_END_MSB   0x0060
#define DL1_END       0x0064
#define TUNER2        0x03F4
#define CONN_24BIT_1  0x0994
#define ENGEN         0x0DD0
#define AGENT_SET     0x1B04
#define AGENT_CLR     0x1B08
#define AGENT_DL1     (1u << 4)
#define DL1_48K_S16   0x0A313020
#define I2S3_48K_32   0x00001A0A

#define SPM_AUDIO     0x0E14
#define AMP_COUNT     2
#define BYPASS_DB     12

#define RATE          48000u
#define FRAME         4u
#define BUF_MIN       (RATE * FRAME * 40 / 1000)
#define BUF_MAX       (RATE * FRAME * 2)
#define BUF_ALIGN     128u
#define PREFETCH      512u
#define TAG           'uAwM'
#define SVC_KEY       L"MwAudio"

typedef struct { USHORT Reg, Value; } AMPREG;
typedef struct {
    ULONG  Address, Count, ProgramAt, ProgramWords, SettingsAt, SettingsWords;
    AMPREG Regs[96];
    USHORT Program[2048], Settings[1024];
} AMPSET;
typedef struct { UCHAR Magic[8]; ULONG Amps, Reserved; AMPSET Amp[AMP_COUNT]; } AMPFILE;

static struct {
    volatile UCHAR *Afe, *Top, *Apmix, *Spm, *Peri, *Gpio, *I2c, *I2cClk;
    AMPFILE         Amps;
    BOOLEAN         AmpsRead, On, Dsp[AMP_COUNT];
    UCHAR           Loads[AMP_COUNT];
    USHORT          I2cLast;
    PKEVENT         I2cFree;
    UCHAR           Dump[AFE_LEN];
} g;

static ULONG R32(volatile UCHAR *b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static VOID  W32(volatile UCHAR *b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }
static VOID  Rmw(volatile UCHAR *b, ULONG o, ULONG mask, ULONG v) { W32(b, o, (R32(b, o) & ~mask) | (v & mask)); }
static VOID  SleepMs(LONG ms) { LARGE_INTEGER t; t.QuadPart = -10000LL * ms; KeDelayExecutionThread(KernelMode, FALSE, &t); }

static VOID Note(PCWSTR name, PCWSTR fmt, ...)
{
    WCHAR   s[200];
    va_list a;
    va_start(a, fmt);
    RtlStringCbVPrintfW(s, sizeof(s), fmt, a);
    va_end(a);
    RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, SVC_KEY, name, REG_SZ, s, (ULONG)((wcslen(s) + 1) * sizeof(WCHAR)));
}

#define AMP_STATUS    0x01
#define AMP_CTRL      0x04
#define AMP_CTRL2     0x05
#define AMP_VSENSE    0x12
#define AMP_CLOCKS    0x13
#define AMP_MEM_AT    0x40
#define AMP_MEM       0x41
#define AMP_WDT       0x42
#define AMP_FUSE_V    0x78
#define AMP_FUSE_I    0x79
#define DSP_SETTINGS  0x9C80
#define DSP_VCAL      0x9CF7
#define DSP_RE        0x9D00
#define AMP_PWDN      (1u << 0)
#define AMP_AMPPD     (1u << 1)
#define AMP_DSPBY     (1u << 2)
#define AMP_I2SEN     (1u << 6)
#define AMP_HMUTE     (1u << 8)

static USHORT I2cR(ULONG o) { return READ_REGISTER_USHORT((volatile USHORT *)(g.I2c + o)); }
static VOID   I2cW(ULONG o, USHORT v) { WRITE_REGISTER_USHORT((volatile USHORT *)(g.I2c + o), v); }

static VOID AmpsRelease(VOID)
{
    const ULONG d1 = R32(g.Gpio, 0x010), d2 = R32(g.Gpio, 0x020), o1 = R32(g.Gpio, 0x110), o2 = R32(g.Gpio, 0x120);
    if ((d1 & o1 & (1u << 5)) && (d2 & o2 & (1u << 15))) return;
    Note(L"Pins", L"found: direction %08x %08x, output %08x %08x, mode %08x %08x %08x", d1, d2, o1, o2, R32(g.Gpio, 0x340),
         R32(g.Gpio, 0x390), R32(g.Gpio, 0x430));
    W32(g.Gpio, 0x118, 1u << 5);
    W32(g.Gpio, 0x128, 1u << 15);
    Rmw(g.Gpio, 0x340, 0x00F00000, 0);
    Rmw(g.Gpio, 0x390, 0xF0000000, 0);
    W32(g.Gpio, 0x014, 1u << 5);
    W32(g.Gpio, 0x024, 1u << 15);
    SleepMs(2);
    W32(g.Gpio, 0x114, 1u << 5);
    W32(g.Gpio, 0x124, 1u << 15);
    SleepMs(5);
}
static VOID I2cTake(VOID)
{
    LARGE_INTEGER t;
    t.QuadPart = -10000LL * 500;
    if (g.I2cFree) KeWaitForSingleObject(g.I2cFree, Executive, KernelMode, FALSE, &t);
}
static VOID I2cGive(VOID) { if (g.I2cFree) KeSetEvent(g.I2cFree, IO_NO_INCREMENT, FALSE); }
static VOID I2cInit(VOID)
{
    I2cTake();
    Rmw(g.Gpio, 0x430, 0x000FF000, 0x00011000);
    W32(g.I2cClk, 0xE04, 1u << 4);
    I2cW(0x50, 1);
    KeStallExecutionProcessor(50);
    I2cW(0x08, 0);
    I2cW(0x0C, 0x1F);
    I2cW(0x34, 0x3);
    I2cW(0x48, 0x0404);
    I2cW(0x20, 0x001F);
    I2cW(0x2C, 0x001F);
    I2cW(0x30, 0);
    I2cW(0x28, 0x1800);
    I2cW(0x90, 0);
    I2cW(0x1C, 0x0002);
    I2cW(0x10, 0x0028);
    I2cW(0x38, 1);
    I2cGive();
}
static BOOLEAN I2cMove(UCHAR addr, const UCHAR *w, ULONG wlen, UCHAR *r, ULONG rlen)
{
    USHORT st = 0, ctl = I2cR(0x10) & (USHORT)~((1u << 1) | (1u << 2) | (1u << 4));
    if (rlen) ctl |= (1u << 1) | (1u << 4);
    I2cW(0x10, ctl);
    I2cW(0x94, (USHORT)(addr << 1));
    I2cW(0x0C, 0x1F);
    I2cW(0x38, 1);
    I2cW(0x08, 0x1F);
    I2cW(0x14, (USHORT)wlen);
    I2cW(0x44, (USHORT)rlen);
    I2cW(0x18, rlen ? 2 : 1);
    for (ULONG i = 0; i < wlen; i++) WRITE_REGISTER_UCHAR(g.I2c, w[i]);
    I2cW(0x24, (1u << 0) | (1u << 14));
    for (ULONG t = 0; t < 1000; t++) {
        st = I2cR(0x0C);
        if (st & 0x0F) break;
        KeStallExecutionProcessor(5);
    }
    I2cW(0x0C, st);
    I2cW(0x08, 0);
    g.I2cLast = st;
    if ((st & 0x0F) != 1) { I2cW(0x38, 1); return FALSE; }
    for (ULONG i = 0; i < rlen; i++) r[i] = READ_REGISTER_UCHAR(g.I2c);
    return TRUE;
}
static BOOLEAN I2cXfer(UCHAR addr, const UCHAR *w, ULONG wlen, UCHAR *r, ULONG rlen)
{
    I2cTake();
    const BOOLEAN ok = I2cMove(addr, w, wlen, r, rlen);
    I2cGive();
    return ok;
}
static LONG AmpRead(UCHAR addr, UCHAR reg)
{
    UCHAR b[2];
    return I2cXfer(addr, &reg, 1, b, 2) ? (b[0] << 8) | b[1] : -1;
}
static BOOLEAN AmpWrite(UCHAR addr, UCHAR reg, USHORT v)
{
    UCHAR b[3] = { reg, (UCHAR)(v >> 8), (UCHAR)v };
    return I2cXfer(addr, b, 3, NULL, 0);
}
static BOOLEAN AmpSet(UCHAR addr, UCHAR reg, USHORT mask, USHORT v)
{
    LONG o = AmpRead(addr, reg);
    return o >= 0 && AmpWrite(addr, reg, (USHORT)((o & ~mask) | (v & mask)));
}
static VOID ReadAmpFile(VOID)
{
    UNICODE_STRING    n = RTL_CONSTANT_STRING(L"\\SystemRoot\\System32\\drivers\\MwAudio.bin");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK   io;
    HANDLE            h;
    if (g.AmpsRead) return;
    InitializeObjectAttributes(&oa, &n, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS st = ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, 0, FILE_SHARE_READ, FILE_OPEN,
                               FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (NT_SUCCESS(st)) {
        LARGE_INTEGER off = { 0 };
        st = ZwReadFile(h, NULL, NULL, NULL, &io, &g.Amps, sizeof(g.Amps), &off, NULL);
        ZwClose(h);
        g.AmpsRead = NT_SUCCESS(st) && io.Information == sizeof(g.Amps) && !memcmp(g.Amps.Magic, "MWAMP002", 8) &&
                     g.Amps.Amps == AMP_COUNT;
        for (ULONG i = 0; g.AmpsRead && i < AMP_COUNT; i++) {
            const AMPSET *a = &g.Amps.Amp[i];
            if (a->Count > ARRAYSIZE(a->Regs) || a->ProgramWords > ARRAYSIZE(a->Program) || a->ProgramWords < 2 ||
                a->SettingsAt != DSP_SETTINGS || a->SettingsWords > ARRAYSIZE(a->Settings) || a->SettingsWords < DSP_RE + 2 - DSP_SETTINGS || (a->Address != 0x34 && a->Address != 0x37)) g.AmpsRead = FALSE;
        }
    }
    if (!g.AmpsRead) Note(L"Amps", L"MwAudio.bin missing or bad (%08x)", st);
}
static LONG DspRead(UCHAR d, USHORT at) { return AmpWrite(d, AMP_MEM_AT, at) ? AmpRead(d, AMP_MEM) : -1; }
static BOOLEAN DspWrite(UCHAR d, ULONG at, const USHORT *w, ULONG n)
{
    BOOLEAN ok = AmpWrite(d, AMP_MEM_AT, (USHORT)at);
    for (ULONG i = 0; ok && i < n; i++) ok = AmpWrite(d, AMP_MEM, w[i]);
    return ok;
}
static ULONG DspDiffers(UCHAR d, ULONG at, const USHORT *w, ULONG n, ULONG *first)
{
    ULONG bad = 0;
    if (!AmpWrite(d, AMP_MEM_AT, (USHORT)at)) return n;
    for (ULONG i = 0; i < n; i++) {
        const LONG v = AmpRead(d, AMP_MEM);
        if (v == (LONG)w[i]) continue;
        if (!bad++ && !*first) *first = (at + i) << 16 | (v & 0xFFFF);
    }
    return bad;
}
static LONG Signed(LONG v, ULONG bits) { return v & (1L << (bits - 1)) ? v - (1L << bits) : v; }
static USHORT DspCalibration(UCHAR d)
{
    LONG v = AmpRead(d, AMP_FUSE_V), i = AmpRead(d, AMP_FUSE_I), sel = AmpRead(d, AMP_VSENSE);
    if (v < 0 || i < 0 || sel < 0) return 0;
    const LONG ik = 1000 + Signed(i & 0x3FF, 10);
    const LONG vk = 1000 + (sel & 1 ? Signed(v & 0x3FF, 10) : 2 * Signed(i >> 10, 6));
    return vk > 0 && ik > 0 ? (USHORT)(4096 * (sel & 1 ? 16500 : 11790) / 3667 * ik / vk) : 0;
}
static VOID DspLoad(ULONG i)
{
    AMPSET       *a = &g.Amps.Amp[i];
    const UCHAR   d = (UCHAR)a->Address;
    const ULONG64 t0 = KeQueryInterruptTime();
    ULONG         bad = 0xFFFF, first = 0;
    g.Dsp[i] = FALSE;
    g.Loads[i]++;
    if (AmpRead(d, 0) != 0x2049) { Note(i ? L"Dsp1" : L"Dsp0", L"no answer"); return; }
    AmpSet(d, AMP_CTRL, AMP_HMUTE | AMP_AMPPD | AMP_PWDN | AMP_DSPBY, AMP_HMUTE | AMP_AMPPD | AMP_PWDN | AMP_DSPBY);
    for (ULONG k = 0; k < a->Count; k++) if (a->Regs[k].Reg == AMP_VSENSE) AmpWrite(d, AMP_VSENSE, a->Regs[k].Value);
    const USHORT cal = DspCalibration(d);
    if (cal) a->Settings[DSP_VCAL - DSP_SETTINGS] = cal;
    AmpSet(d, AMP_CTRL, AMP_PWDN, 0);
    SleepMs(3);
    if (cal && AmpSet(d, AMP_CLOCKS, 1u << 3, 0) && DspWrite(d, a->ProgramAt, a->Program, a->ProgramWords) &&
        DspWrite(d, a->SettingsAt, a->Settings, a->SettingsWords))
    {
        bad = DspDiffers(d, a->ProgramAt, a->Program, a->ProgramWords, &first);
        bad += DspDiffers(d, a->SettingsAt, a->Settings, a->SettingsWords, &first);
    }
    AmpSet(d, AMP_CLOCKS, 1u << 3, 1u << 3);
    AmpSet(d, AMP_CTRL, AMP_PWDN, AMP_PWDN);
    g.Dsp[i] = bad == 0;
    Note(i ? L"Dsp1" : L"Dsp0", L"%s, %u words differ (first %08x), calibration %x, resistance %x, %u ms", bad ? L"NOT LOADED" : L"loaded", bad, first, cal,
         a->Settings[DSP_RE - DSP_SETTINGS], (ULONG)((KeQueryInterruptTime() - t0) / 10000));
}
static BOOLEAN DspRuns(UCHAR d)
{
    for (ULONG t = 0; t < 10; t++) {
        LONG w = AmpRead(d, AMP_WDT);
        if (w > 0 && (w & 0xFF)) return TRUE;
        SleepMs(1);
    }
    return FALSE;
}
static VOID AmpsOff(VOID)
{
    for (ULONG i = 0; g.AmpsRead && i < AMP_COUNT; i++) AmpSet((UCHAR)g.Amps.Amp[i].Address, AMP_CTRL, AMP_HMUTE, AMP_HMUTE);
    SleepMs(5);
    for (ULONG i = 0; g.AmpsRead && i < AMP_COUNT; i++)
        AmpSet((UCHAR)g.Amps.Amp[i].Address, AMP_CTRL, AMP_DSPBY | AMP_AMPPD | AMP_PWDN, AMP_DSPBY | AMP_AMPPD | AMP_PWDN);
}
static BOOLEAN AmpsOn(VOID)
{
    BOOLEAN ok = g.AmpsRead;
    LONG    id[AMP_COUNT] = { 0 }, was[AMP_COUNT] = { 0 }, st[AMP_COUNT] = { 0 };
    BOOLEAN dsp[AMP_COUNT] = { 0 };
    USHORT  level[AMP_COUNT] = { 0 };
    for (ULONG i = 0; ok && i < AMP_COUNT; i++) {
        const AMPSET *a = &g.Amps.Amp[i];
        const UCHAR   d = (UCHAR)a->Address;
        id[i] = AmpRead(d, 0);
        was[i] = AmpRead(d, AMP_CTRL);
        if (id[i] != 0x2049) { ok = FALSE; break; }
        ok = AmpSet(d, AMP_CTRL, AMP_HMUTE | AMP_AMPPD | AMP_PWDN | AMP_DSPBY, AMP_HMUTE | AMP_AMPPD | AMP_PWDN | AMP_DSPBY);
        for (ULONG k = 0; ok && k < a->Count; k++) {
            USHORT v = a->Regs[k].Value;
            if (a->Regs[k].Reg == AMP_CTRL) v = (USHORT)((v & ~0x0007) | AMP_HMUTE | AMP_AMPPD | AMP_PWDN | AMP_DSPBY | AMP_I2SEN);
            if (a->Regs[k].Reg == AMP_CTRL2) {
                level[i] = v;
                ULONG att = (v >> 6) + BYPASS_DB * 64 / 6;
                v = (USHORT)((v & 0x3F) | (min(att, 0x3FFu) << 6));
            }
            ok = AmpWrite(d, (UCHAR)a->Regs[k].Reg, v);
        }
        if (ok) ok = AmpSet(d, AMP_CTRL, AMP_PWDN, 0);
    }
    SleepMs(3);
    for (ULONG i = 0; ok && i < AMP_COUNT; i++) {
        const UCHAR d = (UCHAR)g.Amps.Amp[i].Address;
        for (ULONG t = 0; t < 20; t++) {
            st[i] = AmpRead(d, AMP_STATUS);
            if (st[i] >= 0 && (st[i] & 0x11) == 0x11) break;
            SleepMs(2);
        }
        ok = st[i] >= 0 && (st[i] & 0x11) == 0x11 && AmpSet(d, AMP_CTRL, AMP_AMPPD, 0);
    }
    SleepMs(2);
    for (ULONG i = 0; ok && i < AMP_COUNT; i++) {
        const UCHAR d = (UCHAR)g.Amps.Amp[i].Address;
        const AMPSET *a = &g.Amps.Amp[i];
        if (g.Dsp[i] && (DspRead(d, DSP_RE) != a->Settings[DSP_RE - DSP_SETTINGS] ||
                         DspRead(d, (USHORT)a->ProgramAt) != a->Program[0])) g.Dsp[i] = FALSE;
        if (g.Dsp[i] && AmpSet(d, AMP_CTRL, AMP_DSPBY, 0)) {
            SleepMs(1);
            dsp[i] = DspRuns(d) && AmpWrite(d, AMP_CTRL2, level[i]);
            if (!dsp[i]) AmpSet(d, AMP_CTRL, AMP_DSPBY, AMP_DSPBY);
        }
        ok = AmpSet(d, AMP_CTRL, AMP_HMUTE, 0);
        SleepMs(1);
        st[i] = AmpRead(d, AMP_STATUS);
    }
    Note(L"Amps", L"%s, protection %u %u, id %x %x, was %x %x, status %x %x, ctrl %x %x", ok ? L"on" : L"FAILED", dsp[0], dsp[1], id[0], id[1], was[0], was[1],
         st[0], st[1], AmpRead(0x34, AMP_CTRL), AmpRead(0x37, AMP_CTRL));
    if (!ok) {
        AmpRead(0x34, 0);
        Note(L"Bus", L"interrupt %04x, lines %04x, control %04x, clock gates %08x, pins %08x", g.I2cLast, I2cR(0xE4), I2cR(0x10),
             R32(g.I2cClk, 0xE00), R32(g.Gpio, 0x430));
        AmpsOff();
    }
    return ok;
}

static BOOLEAN WaitBits(volatile UCHAR *b, ULONG o, ULONG mask, ULONG v)
{
    for (ULONG i = 0; i < 2000; i++) {
        if ((R32(b, o) & mask) == v) return TRUE;
        KeStallExecutionProcessor(2);
    }
    return FALSE;
}
static BOOLEAN PowerOn(VOID)
{
    W32(g.Top, 0x068, (1u << 23) | (1u << 31));
    Rmw(g.Peri, 0x014, 7u << 29, 0);
    if ((R32(g.Spm, SPM_AUDIO) & 0xC0000000) != 0xC0000000) {
        Rmw(g.Spm, SPM_AUDIO, 1u << 2, 1u << 2);
        Rmw(g.Spm, SPM_AUDIO, 1u << 3, 1u << 3);
        if (!WaitBits(g.Spm, SPM_AUDIO, 0xC0000000, 0xC0000000)) return FALSE;
        Rmw(g.Spm, SPM_AUDIO, 1u << 4, 0);
        Rmw(g.Spm, SPM_AUDIO, 1u << 1, 0);
        Rmw(g.Spm, SPM_AUDIO, 1u << 0, 1u << 0);
    }
    Rmw(g.Spm, SPM_AUDIO, 1u << 8, 0);
    if (!WaitBits(g.Spm, SPM_AUDIO, 1u << 12, 0)) return FALSE;

    if (!(R32(g.Apmix, 0x33C) & 1)) {
        Rmw(g.Apmix, 0x34C, 1u << 0, 1u << 0);
        KeStallExecutionProcessor(5);
        Rmw(g.Apmix, 0x34C, 1u << 1, 0);
        KeStallExecutionProcessor(5);
        W32(g.Apmix, 0x344, 0x78FD5264);
        W32(g.Apmix, 0x348, 0x78FD5264);
        W32(g.Apmix, 0x340, 0x84000000);
        Rmw(g.Apmix, 0x33C, 1u, 1u);
        Rmw(g.Apmix, 0x00C, 1u << 5, 1u << 5);
        KeStallExecutionProcessor(30);
    }
    W32(g.Top, 0x0B8, 0x81);
    W32(g.Top, 0x0B4, 0x01);
    W32(g.Top, 0x098, 0x83000000);
    W32(g.Top, 0x094, 0x02000000);
    W32(g.Top, 0x008, (1u << 9) | (1u << 4));
    Rmw(g.Top, 0x328, 0xFF000000, 0x1F000000);
    Rmw(g.Top, 0x320, (1u << 19) | (1u << 3), 1u << 19);
    return TRUE;
}
static VOID Stop(VOID)
{
    if (!g.On) return;
    AmpsOff();
    W32(g.Afe, AGENT_CLR, AGENT_DL1);
    Rmw(g.Afe, I2S3_CON, 1u, 0);
    Rmw(g.Afe, I2S3_CON, 1u << 12, 0);
    Rmw(g.Afe, CONN0, 1u << 5, 0);
    Rmw(g.Afe, CONN1, 1u << 6, 0);
    Rmw(g.Afe, ENGEN, 1u << 1, 0);
    Rmw(g.Afe, TUNER2, 1u, 0);
    Rmw(g.Afe, AFE_ON, 1u, 0);
    Rmw(g.Afe, AUDIO_TOP0, (1u << 18) | (1u << 9) | (1u << 2), (1u << 18) | (1u << 9) | (1u << 2));
    Rmw(g.Top, 0x320, 1u << 3, 1u << 3);
    W32(g.Top, 0x0B4, 1u << 7);
    W32(g.Top, 0x094, 1u << 31);
    Rmw(g.Apmix, 0x00C, 1u << 5, 0);
    Rmw(g.Apmix, 0x33C, 1u, 0);
    Rmw(g.Apmix, 0x34C, 1u << 1, 1u << 1);
    Rmw(g.Apmix, 0x34C, 1u << 0, 0);
    g.On = FALSE;
}
static BOOLEAN Start(ULONG pa, ULONG len)
{
    if (g.On) Stop();
    if (!PowerOn()) { Note(L"Last", L"no power: spm %08x", R32(g.Spm, SPM_AUDIO)); return FALSE; }
    g.On = TRUE;
    Rmw(g.Afe, AUDIO_TOP0, (1u << 2) | (1u << 9) | (1u << 18), 0);
    Rmw(g.Afe, AUDIO_TOP0, 1u << 29, 1u << 29);
    W32(g.Afe, CONN_24BIT, 0xFFFFFFFF);
    W32(g.Afe, CONN_24BIT_1, 0xFFFFFFFF);
    Rmw(g.Afe, AFE_ON, 1u, 1u);
    Rmw(g.Afe, TUNER2, 0xFFF7, 0x0374);
    Rmw(g.Afe, TUNER2, 1u, 1u);
    Rmw(g.Afe, ENGEN, 1u << 1, 1u << 1);
    W32(g.Afe, AGENT_CLR, AGENT_DL1);
    W32(g.Afe, DL1_CON, DL1_48K_S16);
    W32(g.Afe, DL1_BASE_MSB, 0);
    W32(g.Afe, DL1_BASE, pa);
    W32(g.Afe, DL1_END_MSB, 0);
    W32(g.Afe, DL1_END, pa + len - 1);
    Rmw(g.Afe, CONN0, 1u << 5, 1u << 5);
    Rmw(g.Afe, CONN1, 1u << 6, 1u << 6);
    Rmw(g.Gpio, 0x350, 0xF0000000, 0x10000000);
    Rmw(g.Gpio, 0x360, 0x000000FF, 0x00000011);
    W32(g.Afe, I2S3_CON, I2S3_48K_32);
    W32(g.Afe, I2S3_CON, I2S3_48K_32 | 1u);
    W32(g.Afe, AGENT_SET, AGENT_DL1);
    ReadAmpFile();
    AmpsRelease();
    I2cInit();
    if (g.AmpsRead) for (ULONG i = 0; i < AMP_COUNT; i++) if (!g.Dsp[i] && g.Loads[i] < 4) DspLoad(i);
    const BOOLEAN amps = AmpsOn();
    for (ULONG i = 0; i < AFE_LEN; i += 4) *(ULONG *)(g.Dump + i) = R32(g.Afe, i);
    RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, SVC_KEY, L"Afe", REG_BINARY, g.Dump, AFE_LEN);
    Note(L"Last", L"playing %08x + %x at %08x, amplifiers %s, spm %08x, pll %08x %08x", pa, len, R32(g.Afe, DL1_CUR),
         amps ? L"on" : L"off", R32(g.Spm, SPM_AUDIO), R32(g.Apmix, 0x33C), R32(g.Apmix, 0x34C));
    return TRUE;
}

struct NewTag {};
void *operator new(size_t n, NewTag) { return ExAllocatePool2(POOL_FLAG_NON_PAGED, n, TAG); }

#define IMP_UNKNOWN(Main, Cls)                                                                         \
    LONG m_Ref = 1;                                                                                    \
    STDMETHODIMP_(ULONG) AddRef() { return (ULONG)InterlockedIncrement(&m_Ref); }                      \
    STDMETHODIMP_(ULONG) Release()                                                                     \
    {                                                                                                  \
        LONG r = InterlockedDecrement(&m_Ref);                                                         \
        if (!r) { Clean(); ExFreePoolWithTag(this, TAG); }                                             \
        return (ULONG)r;                                                                               \
    }                                                                                                  \
    STDMETHODIMP_(NTSTATUS) QueryInterface(REFIID iid, PVOID *out)                                     \
    {                                                                                                  \
        if (Known(iid)) { *out = static_cast<Main *>(this); AddRef(); return STATUS_SUCCESS; }         \
        *out = NULL;                                                                                   \
        return STATUS_INVALID_PARAMETER;                                                               \
    }

class Stream final : public IMiniportWaveRTStream {
public:
    PPORTWAVERTSTREAM m_Port = NULL;
    PMDL    m_Mdl = NULL;
    PVOID   m_Va = NULL;
    ULONG   m_Pa = 0, m_Len = 0, m_Pos = 0;
    KSSTATE m_State = KSSTATE_STOP;
    volatile LONG *m_Busy = NULL;

    static BOOLEAN Known(REFIID i) { return IsEqualGUIDAligned(i, IID_IUnknown) || IsEqualGUIDAligned(i, IID_IMiniportWaveRTStream); }
    VOID Clean()
    {
        SetState(KSSTATE_STOP);
        if (m_Port) m_Port->Release();
        if (m_Busy) InterlockedExchange(m_Busy, 0);
    }
    IMP_UNKNOWN(IMiniportWaveRTStream, Stream)
    IMP_IMiniportWaveRTStream;
};

STDMETHODIMP_(NTSTATUS) Stream::SetFormat(PKSDATAFORMAT) { return m_State == KSSTATE_RUN ? STATUS_INVALID_DEVICE_STATE : STATUS_SUCCESS; }
STDMETHODIMP_(NTSTATUS) Stream::SetState(KSSTATE State)
{
    NTSTATUS st = STATUS_SUCCESS;
    if (State == KSSTATE_RUN && m_State != KSSTATE_RUN) {
        if (!m_Len || !Start(m_Pa, m_Len)) st = STATUS_IO_DEVICE_ERROR;
    } else if (State != KSSTATE_RUN && m_State == KSSTATE_RUN) {
        KSAUDIO_POSITION p;
        GetPosition(&p);
        Stop();
        m_Pos = (ULONG)p.PlayOffset;
    }
    if (State == KSSTATE_STOP) m_Pos = 0;
    if (NT_SUCCESS(st)) m_State = State;
    return st;
}
STDMETHODIMP_(NTSTATUS) Stream::GetPosition(PKSAUDIO_POSITION Position)
{
    ULONG pos = m_Pos;
    if (m_State == KSSTATE_RUN && m_Len) {
        ULONG cur = R32(g.Afe, DL1_CUR);
        if (cur >= m_Pa && cur < m_Pa + m_Len) pos = m_Pos = (cur - m_Pa) & ~(FRAME - 1);
    }
    Position->PlayOffset = pos;
    Position->WriteOffset = m_Len ? (pos + (m_State == KSSTATE_RUN ? PREFETCH : 0)) % m_Len : 0;
    return STATUS_SUCCESS;
}
STDMETHODIMP_(NTSTATUS) Stream::AllocateAudioBuffer(ULONG Size, PMDL *Mdl, ULONG *Actual, ULONG *Offset, MEMORY_CACHING_TYPE *Cache)
{
    PHYSICAL_ADDRESS low, high;
    low.QuadPart = 0;
    high.QuadPart = 0xFFFFFFFF;
    if (m_Mdl) return STATUS_INVALID_DEVICE_STATE;
    if (Size > BUF_MAX) return STATUS_INVALID_PARAMETER;
    Size = max(Size, BUF_MIN);
    Size = (Size + BUF_ALIGN - 1) / BUF_ALIGN * BUF_ALIGN;
    PMDL m = m_Port->AllocateContiguousPagesForMdl(low, high, ROUND_TO_PAGES(Size));
    if (!m) return STATUS_INSUFFICIENT_RESOURCES;
    PVOID va = m_Port->MapAllocatedPages(m, MmWriteCombined);
    if (!va) { m_Port->FreePagesFromMdl(m); return STATUS_INSUFFICIENT_RESOURCES; }
    RtlZeroMemory(va, ROUND_TO_PAGES(Size));
    m_Mdl = m; m_Va = va; m_Len = Size;
    m_Pa = m_Port->GetPhysicalPageAddress(m, 0).LowPart;
    *Mdl = m; *Actual = Size; *Offset = 0; *Cache = MmWriteCombined;
    return STATUS_SUCCESS;
}
STDMETHODIMP_(VOID) Stream::FreeAudioBuffer(PMDL Mdl, ULONG)
{
    if (!Mdl || Mdl != m_Mdl) return;
    if (m_State == KSSTATE_RUN) SetState(KSSTATE_STOP);
    m_Port->UnmapAllocatedPages(m_Va, m_Mdl);
    m_Port->FreePagesFromMdl(m_Mdl);
    m_Mdl = NULL; m_Va = NULL; m_Len = m_Pa = 0;
}
STDMETHODIMP_(VOID) Stream::GetHWLatency(PKSRTAUDIO_HWLATENCY L) { L->FifoSize = PREFETCH; L->ChipsetDelay = 0; L->CodecDelay = 0; }
STDMETHODIMP_(NTSTATUS) Stream::GetPositionRegister(PKSRTAUDIO_HWREGISTER) { return STATUS_NOT_IMPLEMENTED; }
STDMETHODIMP_(NTSTATUS) Stream::GetClockRegister(PKSRTAUDIO_HWREGISTER) { return STATUS_NOT_IMPLEMENTED; }

static KSDATARANGE_AUDIO g_Pcm = {
    { sizeof(KSDATARANGE_AUDIO), 0, 0, 0, STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO), STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
      STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX) }, 2, 16, 16, RATE, RATE };
static PKSDATARANGE g_PcmRanges[] = { PKSDATARANGE(&g_Pcm) };
static KSDATARANGE g_Analog = { sizeof(KSDATARANGE), 0, 0, 0, STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
                                STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG), STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE) };
static PKSDATARANGE g_AnalogRanges[] = { &g_Analog };

static PCPIN_DESCRIPTOR g_WavePins[] = {
    { 1, 1, 0, NULL, { 0, NULL, 0, NULL, ARRAYSIZE(g_PcmRanges), g_PcmRanges, KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_SINK,
                       &KSCATEGORY_AUDIO, NULL, 0 } },
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, ARRAYSIZE(g_AnalogRanges), g_AnalogRanges, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE,
                       &KSCATEGORY_AUDIO, NULL, 0 } } };
static PCNODE_DESCRIPTOR g_WaveNodes[] = { { 0, NULL, &KSNODETYPE_DAC, NULL } };
static PCCONNECTION_DESCRIPTOR g_WaveConn[] = { { PCFILTER_NODE, 0, 0, 1 }, { 0, 0, PCFILTER_NODE, 1 } };
static PCFILTER_DESCRIPTOR g_WaveFilter = { 0, NULL, sizeof(PCPIN_DESCRIPTOR), ARRAYSIZE(g_WavePins), g_WavePins,
    sizeof(PCNODE_DESCRIPTOR), ARRAYSIZE(g_WaveNodes), g_WaveNodes, ARRAYSIZE(g_WaveConn), g_WaveConn, 0, NULL };

class Wave final : public IMiniportWaveRT {
public:
    volatile LONG m_Open = 0;
    static BOOLEAN Known(REFIID i)
    {
        return IsEqualGUIDAligned(i, IID_IUnknown) || IsEqualGUIDAligned(i, IID_IMiniport) || IsEqualGUIDAligned(i, IID_IMiniportWaveRT);
    }
    VOID Clean() {}
    IMP_UNKNOWN(IMiniportWaveRT, Wave)
    IMP_IMiniportWaveRT;
};
STDMETHODIMP_(NTSTATUS) Wave::Init(PUNKNOWN, PRESOURCELIST, PPORTWAVERT) { return STATUS_SUCCESS; }
STDMETHODIMP_(NTSTATUS) Wave::GetDescription(PPCFILTER_DESCRIPTOR *D) { *D = &g_WaveFilter; return STATUS_SUCCESS; }
STDMETHODIMP_(NTSTATUS) Wave::DataRangeIntersection(ULONG, PKSDATARANGE, PKSDATARANGE, ULONG, PVOID, PULONG) { return STATUS_NOT_IMPLEMENTED; }
STDMETHODIMP_(NTSTATUS) Wave::GetDeviceDescription(PDEVICE_DESCRIPTION D)
{
    RtlZeroMemory(D, sizeof(*D));
    D->Version = DEVICE_DESCRIPTION_VERSION;
    D->Master = TRUE;
    D->ScatterGather = TRUE;
    D->Dma32BitAddresses = TRUE;
    D->InterfaceType = PNPBus;
    D->MaximumLength = 0xFFFFFFFF;
    return STATUS_SUCCESS;
}
STDMETHODIMP_(NTSTATUS) Wave::NewStream(PMINIPORTWAVERTSTREAM *Out, PPORTWAVERTSTREAM Port, ULONG Pin, BOOLEAN Capture, PKSDATAFORMAT F)
{
    *Out = NULL;
    if (Pin != 0 || Capture) return STATUS_INVALID_PARAMETER;
    if (F->FormatSize < sizeof(KSDATAFORMAT) + sizeof(WAVEFORMATEX) || !IsEqualGUIDAligned(F->Specifier, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX))
        return STATUS_INVALID_PARAMETER;
    const WAVEFORMATEX *w = (const WAVEFORMATEX *)(F + 1);
    if (w->nChannels != 2 || w->nSamplesPerSec != RATE || w->wBitsPerSample != 16) return STATUS_INVALID_PARAMETER;
    if (InterlockedCompareExchange(&m_Open, 1, 0)) return STATUS_DEVICE_BUSY;
    Stream *s = new (NewTag{}) Stream;
    if (!s) { InterlockedExchange(&m_Open, 0); return STATUS_INSUFFICIENT_RESOURCES; }
    s->m_Busy = &m_Open;
    s->m_Port = Port;
    Port->AddRef();
    *Out = s;
    return STATUS_SUCCESS;
}

static PCPIN_DESCRIPTOR g_TopoPins[] = {
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, ARRAYSIZE(g_AnalogRanges), g_AnalogRanges, KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE,
                       &KSCATEGORY_AUDIO, NULL, 0 } },
    { 0, 0, 0, NULL, { 0, NULL, 0, NULL, ARRAYSIZE(g_AnalogRanges), g_AnalogRanges, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE,
                       &KSNODETYPE_SPEAKER, NULL, 0 } } };
static PCCONNECTION_DESCRIPTOR g_TopoConn[] = { { PCFILTER_NODE, 0, PCFILTER_NODE, 1 } };
static PCFILTER_DESCRIPTOR g_TopoFilter = { 0, NULL, sizeof(PCPIN_DESCRIPTOR), ARRAYSIZE(g_TopoPins), g_TopoPins,
    sizeof(PCNODE_DESCRIPTOR), 0, NULL, ARRAYSIZE(g_TopoConn), g_TopoConn, 0, NULL };

class Topology final : public IMiniportTopology {
public:
    static BOOLEAN Known(REFIID i)
    {
        return IsEqualGUIDAligned(i, IID_IUnknown) || IsEqualGUIDAligned(i, IID_IMiniport) || IsEqualGUIDAligned(i, IID_IMiniportTopology);
    }
    VOID Clean() {}
    IMP_UNKNOWN(IMiniportTopology, Topology)
    IMP_IMiniportTopology;
};
STDMETHODIMP_(NTSTATUS) Topology::Init(PUNKNOWN, PRESOURCELIST, PPORTTOPOLOGY) { return STATUS_SUCCESS; }
STDMETHODIMP_(NTSTATUS) Topology::GetDescription(PPCFILTER_DESCRIPTOR *D) { *D = &g_TopoFilter; return STATUS_SUCCESS; }
STDMETHODIMP_(NTSTATUS) Topology::DataRangeIntersection(ULONG, PKSDATARANGE, PKSDATARANGE, ULONG, PVOID, PULONG) { return STATUS_NOT_IMPLEMENTED; }

static volatile UCHAR *Map(ULONGLONG pa, SIZE_T len)
{
    PHYSICAL_ADDRESS p;
    p.QuadPart = (LONGLONG)pa;
    return (volatile UCHAR *)MmMapIoSpaceEx(p, len, PAGE_READWRITE | PAGE_NOCACHE);
}
static NTSTATUS MapAll(VOID)
{
    if (!g.I2cFree) {
        UNICODE_STRING name;
        HANDLE         h;
        RtlInitUnicodeString(&name, L"\\KernelObjects\\MwI2cBus9");
        g.I2cFree = IoCreateSynchronizationEvent(&name, &h);
    }
    if (!g.Afe) g.Afe = Map(AFE_PA, AFE_LEN);
    if (!g.Top) g.Top = Map(TOP_PA, PAGE_SIZE);
    if (!g.Apmix) g.Apmix = Map(APMIX_PA, PAGE_SIZE);
    if (!g.Spm) g.Spm = Map(SPM_PA, PAGE_SIZE);
    if (!g.Peri) g.Peri = Map(PERI_PA, PAGE_SIZE);
    if (!g.Gpio) g.Gpio = Map(GPIO_PA, PAGE_SIZE);
    if (!g.I2c) g.I2c = Map(I2C_PA, PAGE_SIZE);
    if (!g.I2cClk) g.I2cClk = Map(I2CCLK_PA, PAGE_SIZE);
    return g.Afe && g.Top && g.Apmix && g.Spm && g.Peri && g.Gpio && g.I2c && g.I2cClk ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}
static VOID UnmapAll(VOID)
{
    volatile UCHAR **p[] = { &g.Top, &g.Apmix, &g.Spm, &g.Peri, &g.Gpio, &g.I2c, &g.I2cClk };
    if (g.Afe) MmUnmapIoSpace((PVOID)g.Afe, AFE_LEN);
    g.Afe = NULL;
    for (ULONG i = 0; i < ARRAYSIZE(p); i++) {
        if (*p[i]) MmUnmapIoSpace((PVOID)*p[i], PAGE_SIZE);
        *p[i] = NULL;
    }
}

static NTSTATUS Install(PDEVICE_OBJECT Dev, PIRP Irp, PRESOURCELIST Res, PWSTR Name, REFGUID PortClass, PMINIPORT Mini, PUNKNOWN *Out)
{
    PPORT    port;
    NTSTATUS st = PcNewPort(&port, PortClass);
    if (!NT_SUCCESS(st)) return st;
    st = port->Init(Dev, Irp, Mini, NULL, Res);
    if (NT_SUCCESS(st)) st = PcRegisterSubdevice(Dev, Name, port);
    if (NT_SUCCESS(st)) st = port->QueryInterface(IID_IUnknown, (PVOID *)Out);
    port->Release();
    return st;
}
static NTSTATUS StartDevice(PDEVICE_OBJECT Dev, PIRP Irp, PRESOURCELIST Res)
{
    PUNKNOWN  wave = NULL, topo = NULL;
    NTSTATUS  st = MapAll();
    Wave     *w = NT_SUCCESS(st) ? new (NewTag{}) Wave : NULL;
    Topology *t = NT_SUCCESS(st) ? new (NewTag{}) Topology : NULL;
    if (NT_SUCCESS(st) && (!w || !t)) st = STATUS_INSUFFICIENT_RESOURCES;
    if (NT_SUCCESS(st)) {
        ReadAmpFile();
        AmpsRelease();
        I2cInit();
        for (ULONG i = 0; g.AmpsRead && i < AMP_COUNT; i++) { g.Loads[i] = 0; DspLoad(i); }
    }
    if (NT_SUCCESS(st)) st = Install(Dev, Irp, Res, (PWSTR)L"Topology", CLSID_PortTopology, t, &topo);
    if (NT_SUCCESS(st)) st = Install(Dev, Irp, Res, (PWSTR)L"Wave", CLSID_PortWaveRT, w, &wave);
    if (NT_SUCCESS(st)) st = PcRegisterPhysicalConnection(Dev, wave, 1, topo, 0);
    if (wave) wave->Release();
    if (topo) topo->Release();
    if (w) w->Release();
    if (t) t->Release();
    Note(L"Last", L"device start %08x", st);
    return st;
}
extern "C" DRIVER_ADD_DEVICE AddDevice;
extern "C" NTSTATUS AddDevice(PDRIVER_OBJECT Driver, PDEVICE_OBJECT Pdo)
{
    return PcAddAdapterDevice(Driver, Pdo, PCPFNSTARTDEVICE(StartDevice), 2, 0);
}
static PDRIVER_UNLOAD g_PcUnload;
static VOID Unload(PDRIVER_OBJECT Driver)
{
    if (g_PcUnload) g_PcUnload(Driver);
    UnmapAll();
}
extern "C" DRIVER_INITIALIZE DriverEntry;
extern "C" NTSTATUS DriverEntry(PDRIVER_OBJECT Driver, PUNICODE_STRING Path)
{
    NTSTATUS st = PcInitializeAdapterDriver(Driver, Path, AddDevice);
    if (NT_SUCCESS(st)) {
        g_PcUnload = Driver->DriverUnload;
        Driver->DriverUnload = Unload;
    }
    return st;
}
