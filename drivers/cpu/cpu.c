#include <ntddk.h>
#include <pepfx.h>
#include <intrin.h>

#define CSRAM_PA     0x0011B000ULL
#define MCUSYS_PA    0x1000C000ULL
#define LVTS_PA      0x10316000ULL
#define LUT_MAX      32
#define REG_ENABLE   0x84
#define REG_PERF     0x88
#define REG_HW       0x8C
#define REG_LATENCY  0x114
#define NCPU         8
#define NDOM         2
#define TAG          'peWM'

typedef struct _DOM {
    const char *Name;
    ULONG       Off;
    ULONG       Pll;
    ULONG       FirstCpu, Members;
    ULONG       Count;
    ULONG       Mhz[LUT_MAX];
    ULONG       Latency;
    volatile LONG Index;
    volatile LONG64 Sets, Changes;
} DOM;

typedef struct _CPU {
    ULONG   Dom;
    BOOLEAN Registered;
    volatile LONG64 IdleSum, IdleSince;
    volatile LONG64 BusySince, Longest;
} CPU;

static DOM gDom[NDOM] = {
    { "L", 0xC10, 0x20C, 0, 6 },
    { "B", 0xD30, 0x21C, 6, 2 },
};
static CPU gCpu[NCPU];
static volatile PUCHAR gCsram, gMcu;
static PEP_KERNEL_INFORMATION gKernel;
static volatile LONG gRegistered;
static volatile LONG64 gIdle;
static NTSTATUS gPluginStatus = STATUS_PENDING;
static ULONG gStage = 5;
static volatile LONG gDpm[16], gPpm[64];
static ULONG gFlags;
#define F_NOWRITE 1
#define F_NOPLL   2
#define F_NOSCHED 4
#define F_NOIDLED 8
static volatile LONG gWant[NDOM], gLo[NDOM], gHi[NDOM];
static volatile LONG gLowWant[NDOM] = { 0x7fffffff, 0x7fffffff }, gLowLo[NDOM] = { 0x7fffffff, 0x7fffffff };
static ULONG gGovernor = 1, gGovMs = 50, gHeadroom = 125, gDownSamples = 4;
static ULONG gOwn = 1, gOwnMs = 20, gOwnRoom = 125, gOwnDown = 2;
static ULONG gWarm = 58, gCool = 54, gWarmMhz = 1500;
static ULONG gHot = 75, gHeatSec = 15;
static volatile LONG gSlowC;
static volatile PUCHAR gHeat;
static volatile LONG gCpuC;
static volatile LONG gCapIx[NDOM];
static ULONG gStretch = 4000, gStretchMhz = 1500, gStretchBig = 700;
static ULONG gBoostMhz = 1550;
static volatile LONG64 gBoostUntil;
static volatile LONG gBoosts;
static volatile LONG gOwnRuns;
static volatile LONG gUtil[NDOM];
static volatile LONG64 gSamples;
static UNICODE_STRING gStatusKey, gParamKey;
static VOID ReadOwn(HANDLE K);

static ULONG Rd(volatile PUCHAR B, ULONG Off) { return READ_REGISTER_ULONG((volatile ULONG *)(B + Off)); }
static VOID  Wr(volatile PUCHAR B, ULONG Off, ULONG V) { WRITE_REGISTER_ULONG((volatile ULONG *)(B + Off), V); }

static ULONG PllMhz(const DOM *D)
{
    ULONG Con = Rd(gMcu, D->Pll);
    return (ULONG)(((26ULL * (Con & 0x3FFFFF) + 8192) >> 14) >> ((Con >> 24) & 7));
}

static ULONG CurMhz(DOM *D)
{
    ULONG M = (gFlags & F_NOPLL) ? 0 : PllMhz(D);
    if (M < D->Mhz[D->Count - 1] / 2 || M > D->Mhz[0] * 2) {
        M = D->Mhz[D->Index];
    }
    return M;
}

static BOOLEAN ReadTable(DOM *D)
{
    ULONG Prev = 0xFFFFFFFF;
    D->Count = 0;
    for (ULONG i = 0; i < LUT_MAX; i++) {
        ULONG F = Rd(gCsram, D->Off + 4 * i) & 0xFFF;
        if (F == Prev || F == 0) {
            break;
        }
        if (D->Count && F > Prev) {
            return FALSE;
        }
        D->Mhz[D->Count++] = F;
        Prev = F;
    }
    if (D->Count < 2 || D->Mhz[0] < 1000 || D->Mhz[0] > 3500) {
        return FALSE;
    }
    D->Latency = Rd(gCsram, D->Off + REG_LATENCY);
    if (D->Latency == 0 || D->Latency > 10000) {
        D->Latency = 1000;
    }
    D->Index = (LONG)Rd(gCsram, D->Off + REG_PERF);
    if ((ULONG)D->Index >= D->Count) {
        D->Index = 0;
    }
    return TRUE;
}

static ULONG PickIndex(const DOM *D, ULONG Lo, ULONG Hi, ULONG Want)
{
    ULONG i;
    if (Want < Lo) Want = Lo;
    if (Want > Hi) Want = Hi;
    for (i = D->Count - 1; i > 0 && D->Mhz[i] < Want; i--) {
    }
    while (i + 1 < D->Count && D->Mhz[i] > Hi) {
        i++;
    }
    return i;
}

static VOID SetIndex(DOM *D, ULONG Index)
{
    InterlockedIncrement64(&D->Sets);
    if ((ULONG)InterlockedExchange(&D->Index, (LONG)Index) != Index) {
        if (!(gFlags & F_NOWRITE)) {
            Wr(gCsram, D->Off + REG_PERF, Index);
        }
        InterlockedIncrement64(&D->Changes);
    }
}

static BOOLEAN CpuFromId(PCUNICODE_STRING Id, ULONG *Uid)
{
    static const WCHAR P1[] = L"\\_SB.CPU", P2[] = L"\\_SB_.CPU";
    const WCHAR *S;
    USHORT N, L;
    if (Id == NULL || Id->Buffer == NULL) {
        return FALSE;
    }
    S = Id->Buffer;
    N = Id->Length / sizeof(WCHAR);
    while (N && S[N - 1] == 0) N--;
    for (int k = 0; k < 2; k++) {
        const WCHAR *P = k ? P2 : P1;
        L = (USHORT)(k ? ARRAYSIZE(P2) - 1 : ARRAYSIZE(P1) - 1);
        if (N == L + 1 && RtlCompareMemory(S, P, L * sizeof(WCHAR)) == L * sizeof(WCHAR) &&
            S[L] >= L'0' && S[L] < L'0' + NCPU) {
            *Uid = S[L] - L'0';
            return TRUE;
        }
    }
    return FALSE;
}

static ULONG DomOfCpu(ULONG Uid) { return Uid >= gDom[1].FirstCpu ? 1 : 0; }

static BOOLEAN DeviceNotify(ULONG Notification, PVOID Data)
{
    ULONG Uid;
    if (Notification < ARRAYSIZE(gDpm)) {
        InterlockedIncrement(&gDpm[Notification]);
    }
    if (Data == NULL) {
        return FALSE;
    }
    switch (Notification) {
    case PEP_DPM_PREPARE_DEVICE: {
        PPEP_PREPARE_DEVICE P = Data;
        P->DeviceAccepted = gStage >= 3 && CpuFromId(P->DeviceId, &Uid);
        return TRUE;
    }
    case PEP_DPM_ABANDON_DEVICE: {
        PPEP_ABANDON_DEVICE P = Data;
        P->DeviceAccepted = CpuFromId(P->DeviceId, &Uid);
        return TRUE;
    }
    case PEP_DPM_REGISTER_DEVICE: {
        PPEP_REGISTER_DEVICE_V2 P = Data;
        P->DeviceAccepted = PepDeviceNotAccepted;
        P->DeviceHandle = NULL;
        if (gStage < 3 || !CpuFromId(P->DeviceId, &Uid)) {
            return TRUE;
        }
        gCpu[Uid].Dom = DomOfCpu(Uid);
        if (!gCpu[Uid].Registered) {
            gCpu[Uid].Registered = TRUE;
            InterlockedIncrement(&gRegistered);
        }
        P->DeviceHandle = (PEPHANDLE)&gCpu[Uid];
        P->DeviceAccepted = PepDeviceAccepted;
        return TRUE;
    }
    case PEP_DPM_UNREGISTER_DEVICE: {
        PPEP_UNREGISTER_DEVICE P = Data;
        CPU *C = (CPU *)P->DeviceHandle;
        if (C >= &gCpu[0] && C < &gCpu[NCPU] && C->Registered) {
            C->Registered = FALSE;
            InterlockedDecrement(&gRegistered);
        }
        return TRUE;
    }
    case PEP_DPM_WORK:
        ((PPEP_WORK)Data)->NeedWork = FALSE;
        return TRUE;
    }
    return FALSE;
}

static BOOLEAN ProcessorNotify(PEPHANDLE Handle, ULONG Notification, PVOID Data)
{
    CPU *C = (CPU *)Handle;
    DOM *D;

    if (Notification < ARRAYSIZE(gPpm)) {
        InterlockedIncrement(&gPpm[Notification]);
    }
    if (Data == NULL) {
        return FALSE;
    }
    switch (Notification) {
    case PEP_NOTIFY_PPM_QUERY_PLATFORM_STATES:
        ((PPEP_PPM_QUERY_PLATFORM_STATES)Data)->PlatformStateCount = 0;
        return TRUE;
    case PEP_NOTIFY_PPM_QUERY_VETO_REASONS:
        ((PPEP_PPM_QUERY_VETO_REASONS)Data)->VetoReasonCount = 0;
        return TRUE;
    case PEP_NOTIFY_PPM_QUERY_COORDINATED_STATES:
        ((PPEP_PPM_QUERY_COORDINATED_STATES)Data)->Count = 0;
        return TRUE;
    case PEP_NOTIFY_PPM_QUERY_DOMAIN_INFO: {
        PPEP_PPM_QUERY_DOMAIN_INFO P = Data;
        if (P->DomainId >= NDOM) {
            return FALSE;
        }
        P->CoordinationType = PROCESSOR_DOMAIN_COORDINATION_SW_ANY;
        P->IdleProcessorsDiscounted = (gFlags & F_NOIDLED) ? FALSE : TRUE;
        P->SchedulerDirectedTransitionsSupported = (gFlags & F_NOSCHED) ? FALSE : TRUE;
        P->AffinitizePerfSet = FALSE;
        P->WorstCaseTransitionLatency = gDom[P->DomainId].Latency;
        P->WorstCaseTransitionOverhead = 10;
        return TRUE;
    }
    }

    if (C < &gCpu[0] || C >= &gCpu[NCPU] || ((ULONG_PTR)C - (ULONG_PTR)gCpu) % sizeof(CPU) || !C->Registered) {
        return FALSE;
    }
    D = &gDom[C->Dom];

    switch (Notification) {
    case PEP_NOTIFY_PPM_QUERY_CAPABILITIES: {
        PPEP_PPM_QUERY_CAPABILITIES P = Data;
        RtlZeroMemory(P, sizeof(*P));
        P->FeedbackCounterCount = gStage >= 5 ? 2 : 0;
        P->IdleStateCount = 1;
        P->PerformanceStatesSupported = gStage >= 4;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_IDLE_STATES_V2: {
        PPEP_PPM_QUERY_IDLE_STATES_V2 P = Data;
        if (P->Count < 1) {
            return FALSE;
        }
        RtlZeroMemory(&P->IdleStates[0], sizeof(P->IdleStates[0]));
        P->IdleStates[0].Interruptible = 1;
        P->IdleStates[0].CacheCoherent = 1;
        P->IdleStates[0].ThreadContextRetained = 1;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_PROCESSOR_STATE_NAME: {
        static const WCHAR Name[] = L"WFI";
        PPEP_PPM_QUERY_STATE_NAME P = Data;
        if (P->StateIndex != 0) {
            return FALSE;
        }
        if (P->Name != NULL && P->NameSize >= ARRAYSIZE(Name)) {
            RtlCopyMemory(P->Name, Name, sizeof(Name));
        }
        P->NameSize = ARRAYSIZE(Name);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_TEST_IDLE_STATE: {
        PPEP_PPM_TEST_IDLE_STATE P = Data;
        if (P->ProcessorState != 0 || P->PlatformState != PEP_PLATFORM_IDLE_STATE_NONE) {
            return FALSE;
        }
        P->VetoReason = PEP_IDLE_VETO_NONE;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_IDLE_PRE_EXECUTE: {
        PPEP_PPM_IDLE_EXECUTE P = Data;
        if (P->ProcessorState != 0 || P->PlatformState != PEP_PLATFORM_IDLE_STATE_NONE) {
            return FALSE;
        }
        P->Status = STATUS_SUCCESS;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_IDLE_EXECUTE: {
        PPEP_PPM_IDLE_EXECUTE P = Data;
        if (P->ProcessorState != 0 || P->PlatformState != PEP_PLATFORM_IDLE_STATE_NONE) {
            P->Status = STATUS_NOT_SUPPORTED;
            return TRUE;
        }
        C->IdleSince = KeQueryPerformanceCounter(NULL).QuadPart;
        if (C->BusySince && C->IdleSince - C->BusySince > C->Longest) C->Longest = C->IdleSince - C->BusySince;
        __dsb(_ARM64_BARRIER_SY);
        __wfi();
        {
            LONG64 Since = C->IdleSince;
            C->IdleSince = 0;
            C->BusySince = KeQueryPerformanceCounter(NULL).QuadPart;
            C->IdleSum += C->BusySince - Since;
        }
        InterlockedIncrement64(&gIdle);
        P->Status = STATUS_SUCCESS;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_IDLE_COMPLETE:
    case PEP_NOTIFY_PPM_PERF_CHECK_COMPLETE:
        return TRUE;
    case PEP_NOTIFY_PPM_IS_PROCESSOR_HALTED:
        ((PPEP_PPM_IS_PROCESSOR_HALTED)Data)->Halted = FALSE;
        return TRUE;
    case PEP_NOTIFY_PPM_INITIATE_WAKE:
        ((PPEP_PPM_INITIATE_WAKE)Data)->NeedInterruptForCompletion = FALSE;
        return TRUE;
    case PEP_NOTIFY_PPM_QUERY_FEEDBACK_COUNTERS: {
        PPEP_PPM_QUERY_FEEDBACK_COUNTERS P = Data;
        if (P->Count != 2) {
            return FALSE;
        }
        RtlZeroMemory(P->Counters, 2 * sizeof(P->Counters[0]));
        P->Counters[0].Type = PROCESSOR_FEEDBACK_TYPE_INSTANTANEOUS;
        P->Counters[0].Counter = PROCESSOR_FEEDBACK_COUNTER_FREQUENCY;
        P->Counters[0].NominalRate = D->Mhz[0];
        P->Counters[1].Type = PROCESSOR_FEEDBACK_TYPE_INSTANTANEOUS;
        P->Counters[1].Counter = PROCESSOR_FEEDBACK_COUNTER_PERFORMANCE;
        P->Counters[1].NominalRate = D->Mhz[0];
        return TRUE;
    }
    case PEP_NOTIFY_PPM_FEEDBACK_READ: {
        PPEP_PPM_FEEDBACK_READ P = Data;
        if (P->CounterIndex > 1) {
            return FALSE;
        }
        P->InstantaneousValue = CurMhz(D);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_PERF_CONSTRAINTS: {
        PPEP_PPM_PERF_CONSTRAINTS P = Data;
        P->GuaranteedPerformanceLimit = D->Mhz[0];
        P->LimitReasons = 0;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_PERF_CAPABILITIES: {
        PPEP_PPM_QUERY_PERF_CAPABILITIES P = Data;
        P->HighestPerformance = D->Mhz[0];
        P->NominalPerformance = D->Mhz[0];
        P->LowestNonlinearPerformance = D->Mhz[D->Count - 1];
        P->LowestPerformance = D->Mhz[D->Count - 1];
        P->DomainId = C->Dom;
        P->DomainMembers = D->Members;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_PERF_SET: {
        PPEP_PPM_PERF_SET P = Data;
        ULONG Lo = P->MinimumPerformance, Hi = P->MaximumPerformance;
        ULONG I;
        if (Hi == 0 || Hi > D->Mhz[0]) Hi = D->Mhz[0];
        if (Lo > Hi) Lo = Hi;
        gWant[C->Dom] = (LONG)P->DesiredPerformance;
        gLo[C->Dom] = (LONG)P->MinimumPerformance;
        gHi[C->Dom] = (LONG)P->MaximumPerformance;
        if ((LONG)P->DesiredPerformance < gLowWant[C->Dom]) gLowWant[C->Dom] = (LONG)P->DesiredPerformance;
        if ((LONG)P->MinimumPerformance < gLowLo[C->Dom]) gLowLo[C->Dom] = (LONG)P->MinimumPerformance;
        if (gOwnRuns) {
            P->DesiredPerformance = D->Mhz[D->Index];
            return TRUE;
        }
        I = PickIndex(D, Lo, Hi, P->DesiredPerformance);
        SetIndex(D, I);
        P->DesiredPerformance = D->Mhz[I];
        return TRUE;
    }
    case 0x2C:
        *(PBOOLEAN)Data = FALSE;
        return TRUE;
    case 0x2F:
        *(PUCHAR)Data = 0;
        return TRUE;
    }
    return FALSE;
}

static VOID PutDword(HANDLE K, PCWSTR Name, ULONG V)
{
    UNICODE_STRING N;
    RtlInitUnicodeString(&N, Name);
    ZwSetValueKey(K, &N, 0, REG_DWORD, &V, sizeof(V));
}

static VOID WriteStatus(VOID)
{
    OBJECT_ATTRIBUTES Oa;
    HANDLE K;
    InitializeObjectAttributes(&Oa, &gStatusKey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateKey(&K, KEY_SET_VALUE, &Oa, 0, NULL, REG_OPTION_NON_VOLATILE, NULL))) {
        return;
    }
    PutDword(K, L"Plugin", (ULONG)gPluginStatus);
    PutDword(K, L"Processors", (ULONG)gRegistered);
    PutDword(K, L"IdleCount", (ULONG)gIdle);
    PutDword(K, L"LMhz", CurMhz(&gDom[0]));
    PutDword(K, L"BMhz", CurMhz(&gDom[1]));
    PutDword(K, L"LIndex", (ULONG)gDom[0].Index);
    PutDword(K, L"BIndex", (ULONG)gDom[1].Index);
    PutDword(K, L"LSets", (ULONG)gDom[0].Sets);
    PutDword(K, L"BSets", (ULONG)gDom[1].Sets);
    PutDword(K, L"LChanges", (ULONG)gDom[0].Changes);
    PutDword(K, L"BChanges", (ULONG)gDom[1].Changes);
    PutDword(K, L"Governor", gGovernor);
    PutDword(K, L"OwnRuns", (ULONG)gOwnRuns);
    PutDword(K, L"HeatC", (ULONG)gCpuC);
    PutDword(K, L"SlowC", (ULONG)(gSlowC + 128) / 256);
    PutDword(K, L"LCap", gDom[0].Mhz[gCapIx[0]]);
    PutDword(K, L"Boosts", (ULONG)gBoosts);
    PutDword(K, L"BCap", gDom[1].Mhz[gCapIx[1]]);
    PutDword(K, L"LUtil", (ULONG)gUtil[0]);
    PutDword(K, L"BUtil", (ULONG)gUtil[1]);
    PutDword(K, L"Samples", (ULONG)gSamples);
    PutDword(K, L"LLowWant", (ULONG)gLowWant[0]);
    PutDword(K, L"BLowWant", (ULONG)gLowWant[1]);
    PutDword(K, L"LLowMin", (ULONG)gLowLo[0]);
    PutDword(K, L"BLowMin", (ULONG)gLowLo[1]);
    PutDword(K, L"LWant", (ULONG)gWant[0]);
    PutDword(K, L"BWant", (ULONG)gWant[1]);
    PutDword(K, L"LRange", ((ULONG)gLo[0] << 16) | (ULONG)gHi[0]);
    PutDword(K, L"BRange", ((ULONG)gLo[1] << 16) | (ULONG)gHi[1]);
    {
        UNICODE_STRING N;
        RtlInitUnicodeString(&N, L"Dpm");
        ZwSetValueKey(K, &N, 0, REG_BINARY, (PVOID)gDpm, sizeof(gDpm));
        RtlInitUnicodeString(&N, L"Ppm");
        ZwSetValueKey(K, &N, 0, REG_BINARY, (PVOID)gPpm, sizeof(gPpm));
    }
    ZwFlushKey(K);
    ZwClose(K);
}

static VOID StatusThread(PVOID Ctx)
{
    LARGE_INTEGER Wait;
    UNREFERENCED_PARAMETER(Ctx);
    for (ULONG n = 0;; n++) {
        OBJECT_ATTRIBUTES Oa;
        HANDLE K;
        InitializeObjectAttributes(&Oa, &gParamKey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
        if (NT_SUCCESS(ZwOpenKey(&K, KEY_QUERY_VALUE, &Oa))) {
            ReadOwn(K);
            ZwClose(K);
        }
        WriteStatus();
        Wait.QuadPart = n < 120 ? -10000000LL : -50000000LL;
        KeDelayExecutionThread(KernelMode, FALSE, &Wait);
    }
}

typedef struct _CPU_TIMES {
    LARGE_INTEGER IdleTime, KernelTime, UserTime, DpcTime, InterruptTime;
    ULONG InterruptCount;
} CPU_TIMES;
NTSYSAPI NTSTATUS NTAPI ZwQuerySystemInformation(ULONG Class, PVOID Info, ULONG Length, PULONG Returned);
#define SystemProcessorPerformanceInformation 8

static ULONG BusyPct(const CPU_TIMES *Now, const CPU_TIMES *Was)
{
    LONGLONG Total = (Now->KernelTime.QuadPart - Was->KernelTime.QuadPart) + (Now->UserTime.QuadPart - Was->UserTime.QuadPart);
    LONGLONG Idle = Now->IdleTime.QuadPart - Was->IdleTime.QuadPart;
    if (Total <= 0 || Idle >= Total) {
        return 0;
    }
    if (Idle < 0) {
        Idle = 0;
    }
    return (ULONG)(100 - Idle * 100 / Total);
}

static VOID GovernorThread(PVOID Ctx)
{
    static CPU_TIMES Was[NCPU], Now[NCPU];
    ULONG Low[NDOM] = { 0 }, Got = 0, n = 0;
    LARGE_INTEGER Wait;
    UNREFERENCED_PARAMETER(Ctx);

    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    Wait.QuadPart = -(LONGLONG)gGovMs * 10000;
    ZwQuerySystemInformation(SystemProcessorPerformanceInformation, Was, sizeof(Was), &Got);
    for (;; n++) {
        ULONG Ncpu;
        KeDelayExecutionThread(KernelMode, FALSE, &Wait);
        if (!NT_SUCCESS(ZwQuerySystemInformation(SystemProcessorPerformanceInformation, Now, sizeof(Now), &Got))) {
            continue;
        }
        Ncpu = Got / sizeof(CPU_TIMES);
        for (ULONG d = 0; d < NDOM; d++) {
            DOM *D = &gDom[d];
            ULONG Max = 0, I, Want;
            for (ULONG c = D->FirstCpu; c < D->FirstCpu + D->Members && c < Ncpu; c++) {
                ULONG B = BusyPct(&Now[c], &Was[c]);
                if (B > Max) Max = B;
            }
            gUtil[d] = (LONG)Max;
            Want = (ULONG)((ULONGLONG)D->Mhz[0] * Max * gHeadroom / 10000);
            I = PickIndex(D, D->Mhz[D->Count - 1], D->Mhz[0], Want);
            if (I < (ULONG)D->Index) {
                SetIndex(D, I);
                Low[d] = 0;
            } else if (I > (ULONG)D->Index) {
                if (++Low[d] >= gDownSamples) {
                    SetIndex(D, I);
                    Low[d] = 0;
                }
            } else {
                Low[d] = 0;
            }
        }
        RtlCopyMemory(Was, Now, sizeof(Now));
        gSamples++;
        if (n % (5000 / gGovMs) == 0) {
            WriteStatus();
        }
    }
}

static LONG64 IdleOf(const CPU *C, LONG64 Now)
{
    LONG64 Sum = C->IdleSum, Since = C->IdleSince;
    if (Since && Now > Since) Sum += Now - Since;
    return Sum;
}

static LONG HottestCore(VOID)
{
    LONG Best = 0;
    if (gHeat == NULL) return 0;
    for (ULONG Ctrl = 0; Ctrl < 3; Ctrl++) {
        for (ULONG i = 0; i < 4; i++) {
            ULONG Raw = Rd(gHeat, Ctrl * 0x100 + 0x90 + 4 * i);
            LONG C = (280460 - (LONG)(((LONG64)(Raw & 0xFFFF) * 250460) >> 14)) / 1000;
            if (!(Raw & 0x10000)) continue;
            if (C > Best && C < 130) Best = C;
        }
    }
    return Best;
}

static VOID HeatCap(VOID)
{
    LONG C = HottestCore();
    LONG Slow = gSlowC, Now = C;
    gCpuC = C;
    if (C == 0) ;
    else if (Slow == 0 || gHeatSec == 0) Slow = C * 256;
    else Slow += (C * 256 - Slow) / (LONG)(gHeatSec * 2);
    gSlowC = Slow;
    C = C ? (Slow + 128) / 256 : 0;
    for (ULONG d = 0; d < NDOM; d++) {
        DOM *D = &gDom[d];
        LONG Ix = gCapIx[d];
        if (gWarm == 0 || C == 0) Ix = 0;
        else if ((C >= (LONG)gWarm || Now >= (LONG)gHot) && (ULONG)Ix + 1 < D->Count && D->Mhz[Ix + 1] >= gWarmMhz) Ix++;
        else if (C <= (LONG)gCool && Ix > 0) Ix--;
        gCapIx[d] = Ix;
    }
}

static VOID NTAPI BoostCb(PVOID Ctx, PVOID Ms, PVOID Unused)
{
    LONG64 Until = (LONG64)KeQueryInterruptTime() + (LONG64)min((ULONG_PTR)Ms, 1000) * 10000, Was;
    UNREFERENCED_PARAMETER(Ctx);
    UNREFERENCED_PARAMETER(Unused);
    if (!gOwnRuns || !gBoostMhz) return;
    do {
        Was = gBoostUntil;
        if (Was >= Until) break;
    } while (InterlockedCompareExchange64(&gBoostUntil, Until, Was) != Was);
    InterlockedIncrement(&gBoosts);
    for (ULONG d = 0; d < NDOM; d++) {
        DOM *D = &gDom[d];
        ULONG I = PickIndex(D, D->Mhz[D->Count - 1], D->Mhz[gCapIx[d]], gBoostMhz);
        if (I < (ULONG)D->Index) SetIndex(D, I);
    }
}

static VOID BoostInit(VOID)
{
    UNICODE_STRING N = RTL_CONSTANT_STRING(L"\\Callback\\MwBoost");
    OBJECT_ATTRIBUTES Oa;
    PCALLBACK_OBJECT Cb;
    InitializeObjectAttributes(&Oa, &N, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ExCreateCallback(&Cb, &Oa, TRUE, TRUE))) ExRegisterCallback(Cb, BoostCb, NULL);
}

static VOID OwnThread(PVOID Ctx)
{
    LONG64 HeatAt = 0, Freq = 0;
    LONG64 Was[NCPU] = { 0 }, T0, T;
    ULONG Low[NDOM] = { 0 }, Peak[NDOM] = { 0 }, Avg[NDOM] = { 0 };
    LARGE_INTEGER Wait;
    UNREFERENCED_PARAMETER(Ctx);

    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    BoostInit();
    Wait.QuadPart = -(LONGLONG)gOwnMs * 10000;
    for (;;) {
        ULONG n = 0;
        KeDelayExecutionThread(KernelMode, FALSE, &Wait);
        for (ULONG c = 0; c < NCPU; c++) n += gCpu[c].Registered && gCpu[c].IdleSum != 0;
        if (n == NCPU) break;
    }
    {
        LARGE_INTEGER F;
        T0 = KeQueryPerformanceCounter(&F).QuadPart;
        Freq = F.QuadPart;
    }
    for (ULONG c = 0; c < NCPU; c++) Was[c] = IdleOf(&gCpu[c], T0);
    for (;;) {
        InterlockedExchange(&gOwnRuns, gOwn != 0);
        Wait.QuadPart = -(LONGLONG)gOwnMs * 10000;
        KeDelayExecutionThread(KernelMode, FALSE, &Wait);
        T = KeQueryPerformanceCounter(NULL).QuadPart;
        if (T <= T0) continue;
        if (gOwn == 0) {
            for (ULONG c = 0; c < NCPU; c++) Was[c] = IdleOf(&gCpu[c], T);
            for (ULONG d = 0; d < NDOM; d++) {
                if (gWant[d]) SetIndex(&gDom[d], PickIndex(&gDom[d], gLo[d], gHi[d], gWant[d]));
            }
            T0 = T;
            continue;
        }
        if (T - HeatAt >= Freq / 2) {
            HeatAt = T;
            HeatCap();
        }
        for (ULONG d = 0; d < NDOM; d++) {
            DOM *D = &gDom[d];
            ULONG Max = 0, I, Want, Hi = (ULONG)gHi[d];
            LONG64 Long = 0;
            for (ULONG c = D->FirstCpu; c < D->FirstCpu + D->Members; c++) {
                LONG64 Now = IdleOf(&gCpu[c], T), Idle = Now - Was[c];
                ULONG B;
                Was[c] = Now;
                if (Idle < 0) Idle = 0;
                B = Idle >= T - T0 ? 0 : (ULONG)(100 - Idle * 100 / (T - T0));
                if (B > Max) Max = B;
                Now = InterlockedExchange64(&gCpu[c].Longest, 0);
                if (gCpu[c].IdleSince == 0 && gCpu[c].BusySince && T - gCpu[c].BusySince > Now) Now = T - gCpu[c].BusySince;
                if (Now > Long) Long = Now;
            }
            gUtil[d] = (LONG)Max;
            if (Hi < D->Mhz[D->Count - 1] || Hi > D->Mhz[0]) Hi = D->Mhz[0];
            if (Hi > D->Mhz[gCapIx[d]]) Hi = D->Mhz[gCapIx[d]];
            {
                ULONG Ms = (ULONG)((T - T0) * 1000 / Freq), Used = D->Mhz[D->Index] * Max * 16 / 100;
                ULONG Part = Ms >= 64 ? 1024 : Ms * 1024 / (Ms + 37);
                Avg[d] = (ULONG)((LONG)Avg[d] + ((LONG)Used - (LONG)Avg[d]) * (LONG)Part / 1024);
            }
            Want = Avg[d] * gOwnRoom / 1600;
            if (Max >= 95 && Want < D->Mhz[D->Index] * 3 / 2) Want = D->Mhz[D->Index] * 3 / 2;
            {
                ULONG Goal = gStretch, Us = (ULONG)(Long * 1000000 / Freq), M;
                if (Goal == 0) Us = 0, Goal = 1;
                if (Us > 100000) Us = 100000;
                M = (ULONG)((ULONGLONG)D->Mhz[D->Index] * Us / Goal);
                if (M > (d ? gStretchBig : gStretchMhz)) M = d ? gStretchBig : gStretchMhz;
                if (Want < M) Want = M;
            }
            if (Want < gBoostMhz && (LONG64)KeQueryInterruptTime() < gBoostUntil) Want = gBoostMhz;
            I = PickIndex(D, D->Mhz[D->Count - 1], Hi, Want);
            if (I < (ULONG)D->Index || D->Mhz[D->Index] > Hi) {
                SetIndex(D, I);
                Low[d] = Peak[d] = 0;
            } else if (I > (ULONG)D->Index) {
                if (Want > Peak[d]) Peak[d] = Want;
                if (++Low[d] >= gOwnDown) {
                    SetIndex(D, PickIndex(D, D->Mhz[D->Count - 1], Hi, Peak[d]));
                    Low[d] = Peak[d] = 0;
                }
            } else {
                Low[d] = Peak[d] = 0;
            }
        }
        T0 = T;
        gSamples++;
    }
}

static VOID ReadParam(HANDLE K, PCWSTR Name, ULONG *Out)
{
    UNICODE_STRING N;
    UCHAR Buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 4];
    ULONG Got;
    RtlInitUnicodeString(&N, Name);
    if (NT_SUCCESS(ZwQueryValueKey(K, &N, KeyValuePartialInformation, Buf, sizeof(Buf), &Got)) &&
        ((PKEY_VALUE_PARTIAL_INFORMATION)Buf)->Type == REG_DWORD) {
        *Out = *(ULONG *)((PKEY_VALUE_PARTIAL_INFORMATION)Buf)->Data;
    }
}

static VOID ReadOwn(HANDLE K)
{
    ULONG Ms = gOwnMs, Room = gOwnRoom, Down = gOwnDown;
    ReadParam(K, L"Own", &gOwn);
    ReadParam(K, L"OwnMs", &Ms);
    ReadParam(K, L"OwnRoomPct", &Room);
    ReadParam(K, L"OwnDownSamples", &Down);
    ReadParam(K, L"WarmC", &gWarm);
    ReadParam(K, L"CoolC", &gCool);
    ReadParam(K, L"WarmMhz", &gWarmMhz);
    ReadParam(K, L"HotC", &gHot);
    ReadParam(K, L"HeatSec", &gHeatSec);
    if (gHeatSec > 120) gHeatSec = 120;
    ReadParam(K, L"StretchUs", &gStretch);
    ReadParam(K, L"StretchMhz", &gStretchMhz);
    ReadParam(K, L"StretchBigMhz", &gStretchBig);
    ReadParam(K, L"BoostMhz", &gBoostMhz);
    if (Ms >= 5 && Ms <= 1000) gOwnMs = Ms;
    if (Room >= 100 && Room <= 300) gOwnRoom = Room;
    if (Down >= 1 && Down <= 100) gOwnDown = Down;
}

static NTSTATUS Done(PUNICODE_STRING RegPath, ULONG Step, NTSTATUS St)
{
    OBJECT_ATTRIBUTES Oa;
    HANDLE K;
    InitializeObjectAttributes(&Oa, RegPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&K, KEY_SET_VALUE, &Oa))) {
        PutDword(K, L"LastStep", Step);
        PutDword(K, L"LastStatus", (ULONG)St);
        PutDword(K, L"TableL", (gDom[0].Count << 16) | gDom[0].Mhz[0]);
        PutDword(K, L"TableB", (gDom[1].Count << 16) | gDom[1].Mhz[0]);
        PutDword(K, L"Stage", gStage);
        PutDword(K, L"Flags", gFlags);
        ZwFlushKey(K);
        ZwClose(K);
    }
    return St;
}

DRIVER_INITIALIZE DriverEntry;

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    PHYSICAL_ADDRESS Pa;
    PEP_INFORMATION Info;
    OBJECT_ATTRIBUTES Oa;
    HANDLE Thread;
    ULONG d;

    UNREFERENCED_PARAMETER(DriverObject);
    ExInitializeDriverRuntime(DrvRtPoolNxOptIn);

    gStatusKey.MaximumLength = RegistryPath->Length + sizeof(L"\\Status");
    gStatusKey.Buffer = ExAllocatePoolWithTag(NonPagedPoolNx, gStatusKey.MaximumLength, TAG);
    if (gStatusKey.Buffer == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlCopyUnicodeString(&gStatusKey, RegistryPath);
    RtlAppendUnicodeToString(&gStatusKey, L"\\Status");
    gParamKey.MaximumLength = RegistryPath->Length + sizeof(L"\\Parameters");
    gParamKey.Buffer = ExAllocatePoolWithTag(NonPagedPoolNx, gParamKey.MaximumLength, TAG);
    if (gParamKey.Buffer == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlCopyUnicodeString(&gParamKey, RegistryPath);
    RtlAppendUnicodeToString(&gParamKey, L"\\Parameters");

    Pa.QuadPart = CSRAM_PA;
    gCsram = MmMapIoSpaceEx(Pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    Pa.QuadPart = MCUSYS_PA;
    gMcu = MmMapIoSpaceEx(Pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    Pa.QuadPart = LVTS_PA;
    gHeat = MmMapIoSpaceEx(Pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (gCsram == NULL || gMcu == NULL) {
        return Done(RegistryPath, 1, STATUS_INSUFFICIENT_RESOURCES);
    }

    {
        OBJECT_ATTRIBUTES Po;
        UNICODE_STRING Pk, Pn;
        HANDLE K;
        UCHAR Buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 4];
        ULONG Got;
        WCHAR Path[256];
        RtlInitEmptyUnicodeString(&Pk, Path, sizeof(Path));
        RtlCopyUnicodeString(&Pk, RegistryPath);
        RtlAppendUnicodeToString(&Pk, L"\\Parameters");
        InitializeObjectAttributes(&Po, &Pk, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
        if (NT_SUCCESS(ZwOpenKey(&K, KEY_QUERY_VALUE, &Po))) {
            RtlInitUnicodeString(&Pn, L"Stage");
            if (NT_SUCCESS(ZwQueryValueKey(K, &Pn, KeyValuePartialInformation, Buf, sizeof(Buf), &Got)) &&
                ((PKEY_VALUE_PARTIAL_INFORMATION)Buf)->Type == REG_DWORD) {
                gStage = *(ULONG *)((PKEY_VALUE_PARTIAL_INFORMATION)Buf)->Data;
            }
            ReadParam(K, L"Governor", &gGovernor);
            ReadParam(K, L"IntervalMs", &gGovMs);
            ReadParam(K, L"HeadroomPct", &gHeadroom);
            ReadParam(K, L"DownSamples", &gDownSamples);
            ReadOwn(K);
            if (gGovMs < 10 || gGovMs > 1000) gGovMs = 50;
            if (gHeadroom < 100 || gHeadroom > 300) gHeadroom = 125;
            if (gDownSamples == 0 || gDownSamples > 100) gDownSamples = 4;
            RtlInitUnicodeString(&Pn, L"Flags");
            if (NT_SUCCESS(ZwQueryValueKey(K, &Pn, KeyValuePartialInformation, Buf, sizeof(Buf), &Got)) &&
                ((PKEY_VALUE_PARTIAL_INFORMATION)Buf)->Type == REG_DWORD) {
                gFlags = *(ULONG *)((PKEY_VALUE_PARTIAL_INFORMATION)Buf)->Data;
            }
            ZwClose(K);
        }
    }
    Done(RegistryPath, 1, STATUS_PENDING);

    for (d = 0; d < NDOM; d++) {
        if (!ReadTable(&gDom[d]) || (Rd(gCsram, gDom[d].Off + REG_HW) & 3) != 3) {
            return Done(RegistryPath, 2 + d, STATUS_DEVICE_NOT_READY);
        }
    }

    RtlZeroMemory(&Info, sizeof(Info));
    Info.Version = PEP_INFORMATION_VERSION;
    Info.Size = sizeof(Info);
    Info.AcceptDeviceNotification = DeviceNotify;
    Info.AcceptProcessorNotification = ProcessorNotify;
    RtlZeroMemory(&gKernel, sizeof(gKernel));
    gKernel.Version = PEP_KERNEL_INFORMATION_VERSION;
    gKernel.Size = sizeof(gKernel);
    if (gGovernor) {
        InitializeObjectAttributes(&Oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
        if (!NT_SUCCESS(PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, &Oa, NULL, NULL, GovernorThread, NULL))) {
            return Done(RegistryPath, 8, STATUS_UNSUCCESSFUL);
        }
        ZwClose(Thread);
        return Done(RegistryPath, 7, STATUS_SUCCESS);
    }
    if (gStage < 2) {
        return Done(RegistryPath, 6, STATUS_SUCCESS);
    }
    Done(RegistryPath, 4, STATUS_PENDING);
    gPluginStatus = PoFxRegisterPlugin(&Info, &gKernel);
    if (!NT_SUCCESS(gPluginStatus)) {
        return Done(RegistryPath, 4, gPluginStatus);
    }

    InitializeObjectAttributes(&Oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, &Oa, NULL, NULL, StatusThread, NULL))) {
        ZwClose(Thread);
    }
    if (gOwn && gStage >= 4 && NT_SUCCESS(PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, &Oa, NULL, NULL, OwnThread, NULL))) {
        ZwClose(Thread);
    }
    return Done(RegistryPath, 5, STATUS_SUCCESS);
}
