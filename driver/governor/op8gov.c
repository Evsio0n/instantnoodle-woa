/* SPDX-License-Identifier: MIT */
/* 2026-12-08: load + thermal governor for the three EPSS CPU domains, no Windows PPM involved.
   op8dvfs (boot of 12-08 01:43) proved that writing EPSS PERF_STATE (+0x320) moves the domain clock at once
   (gold 710 -> 2419 MHz, prime 845 -> 2842 MHz, single-core bench x3.3), and that a static top row reaches a 75 C
   sensor peak within seconds of an 8-thread burn. This driver picks the row every PeriodMs from the CPU load and caps
   it from the hottest TSENS sensor:
     load:    per-CPU busy time from ZwQuerySystemInformation(SystemProcessorPerformanceInformation) over wall time;
              domain load = busiest CPU of the domain (silver CPU0-3, gold CPU4-6, prime CPU7). Target frequency =
              fmax * load * MarginPct/100 (schedutil shape); load >= 90% goes straight to the cap row. Up at once,
              down after DownHold quiet periods.
     thermal: hottest valid sensor >= HotDeciC lowers every domain cap by one row each 100 ms (down to Floor);
              below CoolDeciC raises it by one row each 500 ms; >= GuardDeciC writes the firmware rows and holds them
              until the hottest sensor is below CoolDeciC again.
   v3 (12-11, EL2 daily): Windows charges CPU time per 15.6 ms clock tick, so a 40 ms window reads 0, 39, 78 or 117 %
   busy. On the idle daily system (Task Manager open, 9-17 % real load) many windows read 78-117 % and v2 sat at the top
   rows. v3 keeps the 40 ms period but uses the busy time over the last AvgWin periods (default 5 = 200 ms, ~8 % steps);
   a window whose busy time is the whole window still goes straight to the cap row.
   Unload writes the firmware rows back. Stats (every 2 s) and Final (at unload) go to the service Parameters key.
   Register layout: upstream Linux qcom-cpufreq-hw.c epss_soc_data.
   v3d (2026-12-15, PEP stage 4b): Windows PPM now hands the CPUs
   to op8pep and asks rows per cluster (#52/#53). op8pep 1.2.13.0 publishes those rows on \Callback\Op8In2010CpuDemandV1
   (../op8pep/inc/Op8CpuDemand.h). While a fresh packet (<= 1 s) names a domain, that row replaces the load estimate for
   the domain, still below Cap and never while Tripped; SetRow, the cap steps, the guard and RestoreFirmware are v3's.
   Without packets (gate off: every daily image) this is v3. PpmDemand=0 in Parameters turns the input off.
   Stats keep v3's layout (Version 3) for the existing readers; the demand counters go to a separate value "Ppm".
   v3e (2026-12-15, PEP stage 5a): Windows does not know when the cap below
   holds its rows down. op8gov now publishes its cap rows and the guard state on \Callback\Op8In2010CpuLimitV1
   (../op8pep/inc/Op8CpuLimit.h): at the end of a tick when the packet changed, and every 2 s; "no limit" (valid 0) at
   unload; a change waits until 250 ms after the previous packet. op8pep 1.2.14.0 reports it to Windows as a
   PERFORMANCE_LIMIT_THERMAL constraint. Tick, the cap, the guard
   and every EPSS write are v3d's; counters go to "Lim". PpmLimit=0 in Parameters turns the publishing off. */
#ifndef OP8_GOV_HOST_TEST
#include <ntifs.h>
#endif
#include "../op8pep/inc/Op8CpuDemand.h"
#include "../op8pep/inc/Op8CpuLimit.h"   /* v3e */

#define EPSS_SILVER 0x18591000ULL
#define EPSS_GOLD   0x18592000ULL
#define EPSS_PRIME  0x18593000ULL
#define TSENS0 0x0C263000ULL
#define TSENS1 0x0C265000ULL
#define R_ENABLE 0x000
#define R_DOMAIN 0x020
#define R_LUT    0x100
#define R_PERF   0x320
#define NSENS 16
#define NCPU 8
#define INVALID_TEMP 0x7FFFFFFF

typedef struct { LARGE_INTEGER IdleTime, KernelTime, UserTime, DpcTime, InterruptTime; ULONG InterruptCount; } PROC_PERF;
NTSYSAPI NTSTATUS NTAPI ZwQuerySystemInformation(ULONG cls, PVOID buf, ULONG len, PULONG ret);

typedef struct {
    ULONG Version, Stage;
    NTSTATUS Status;
    ULONG Mask, PeriodMs, MarginPct, DownHold;
    LONG HotDeciC, CoolDeciC, GuardDeciC;
    ULONG Enable[3], Orig[3], Rows[3], Top[3], Floor[3];
    ULONG Cur[3], Cap[3], CapMin[3], Changes[3];
    ULONG Ticks, Trips, Tripped, Errors;
    LONG CurDeciC, MaxDeciC;
    ULONG MaxSensor, SensorMask;
    ULONG DtMin, DtMax, DtSumLo, DtSumHi;        /* 100 ns */
    ULONG Res[3][32];                            /* ticks spent at each row */
    ULONG UtilHist[3][11];                       /* domain load in 10% buckets */
    ULONG Khz[3][32];
    ULONG ReadBack[3], DomainL[3], Mismatch[3];
    ULONG StatsWrites, CpuCount;
    ULONG StepMs, StepDeciC, TripTick, TripDeciC;
} GOV_STATS;
C_ASSERT(sizeof(GOV_STATS) == 4*(3+4+3+15+12+4+2+2+4+96+33+96+9+2+4));   /* 1156 bytes */

static HANDLE ParametersKey, ThreadHandle;
static KEVENT StopEvent;
static volatile ULONG *Epss[3];
static volatile ULONG *Tsens[2];
static GOV_STATS S;
static PROC_PERF Prev[NCPU], Now[NCPU];
static ULONG64 PrevTime;
static ULONG Down[3];
static ULONG64 RingBusy[8][NCPU], RingWall[8];   /* v3: last AvgWin periods, 100 ns */
static ULONG RingPos, AvgWin;
static ULONG64 LastCapDown, LastCapUp;
static const ULONG DomainCpus[3] = {0x0F, 0x70, 0x80};
/* v3d: Windows' rows from op8pep. */
typedef struct {
    ULONG Version, Enabled;
    NTSTATUS CbStatus;
    ULONG Packets, BadPackets, LastLo, LastHi, AgeMs;
    ULONG DemandTicks[3], FallbackTicks[3], Clamped[3], Want[3];
} GOV_PPM;
C_ASSERT(sizeof(GOV_PPM) == 4*(8+12));
static GOV_PPM Ppm;
static volatile LONG64 DemandPacket, DemandStamp;
static PVOID DemandReg;
static CALLBACK_FUNCTION OnDemand;
static VOID OnDemand(PVOID ctx, PVOID stamp, PVOID packet)
{
    /* op8pep's PPM notification, up to DISPATCH_LEVEL: two stores and a counter, nothing else. */
    ULONG64 p = (ULONG64)(ULONG_PTR)packet;
    UNREFERENCED_PARAMETER(ctx);
    if (!Op8DemandWellFormed(p)) { InterlockedIncrement((volatile LONG *)&Ppm.BadPackets); return; }
    InterlockedExchange64(&DemandPacket, (LONG64)p);
    InterlockedExchange64(&DemandStamp, (LONG64)(ULONG64)(ULONG_PTR)stamp);
    InterlockedIncrement((volatile LONG *)&Ppm.Packets);
}
/* v3e: the cap -> op8pep. Only the governor thread (Tick) and Unload (after the thread ended) publish. */
typedef struct {
    ULONG Version, Enabled;
    NTSTATUS CbStatus;
    ULONG Sent, Changes, Heartbeats, LastLo, LastHi;
} GOV_LIM;
C_ASSERT(sizeof(GOV_LIM) == 4*8);
static GOV_LIM Lim;
static PCALLBACK_OBJECT LimitCb;
static ULONG64 LimitLast, LimitSentAt;
static void PublishLimit(ULONG64 now, int final)
{
    /* Tripped: RestoreFirmware left the firmware rows (Orig) and nothing is written until below Cool, so the domain is
       held there; report the lower of that and the cap. */
    unsigned cap[3];
    for (int d = 0; d < 3; d++) cap[d] = (unsigned)(S.Tripped && S.Orig[d] < S.Cap[d] ? S.Orig[d] : S.Cap[d]);
    ULONG64 p = Op8PackLimit(final ? 0u : (unsigned)S.Mask, cap, final ? 0u : (unsigned)S.Tripped);
    if (!LimitCb || !Lim.Enabled) return;
    /* unchanged: heartbeat every 2 s; changed: at most every 250 ms (the cap steps every StepMs while hot; each packet
       costs op8pep a PoFx request per processor), so the newest cap goes out within one tick after that. */
    if (!final && now - LimitSentAt < (p == LimitLast ? 20000000ull : 2500000ull)) return;
    if (p != LimitLast) Lim.Changes++; else Lim.Heartbeats++;
    ExNotifyCallback(LimitCb, (PVOID)(ULONG_PTR)now, (PVOID)(ULONG_PTR)p);
    LimitLast = p; LimitSentAt = now; Lim.Sent++; Lim.LastLo = (ULONG)p; Lim.LastHi = (ULONG)(p >> 32);
}

static NTSTATUS WriteValue(PCWSTR name, ULONG type, const VOID *data, ULONG bytes)
{
    UNICODE_STRING value; RtlInitUnicodeString(&value, name);
    return ZwSetValueKey(ParametersKey, &value, 0, type, (PVOID)data, bytes);
}
static ULONG ReadDword(PCWSTR name, ULONG fallback)
{
    UNICODE_STRING value; RtlInitUnicodeString(&value, name);
    UCHAR buf[FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION v = (PVOID)buf; ULONG got;
    NTSTATUS s = ZwQueryValueKey(ParametersKey, &value, KeyValuePartialInformation, v, sizeof(buf), &got);
    if (!NT_SUCCESS(s) || v->Type != REG_DWORD || v->DataLength != sizeof(ULONG)) return fallback;
    return *(ULONG *)v->Data;
}
static ULONG Rd(volatile ULONG *base, ULONG off) { return READ_REGISTER_ULONG((PULONG)((PUCHAR)base + off)); }
static void Wr(volatile ULONG *base, ULONG off, ULONG v) { WRITE_REGISTER_ULONG((PULONG)((PUCHAR)base + off), v); }

static LONG SensorDeciC(int ctl, int n, int tries)
{
    for (int i = 0; i < tries; i++) {
        ULONG v = Rd(Tsens[ctl], 0xA0 + 4 * n);
        if (v & (1u << 21)) { LONG t = (LONG)(v & 0xFFF); if (t & 0x800) t -= 0x1000; return t; }
        KeStallExecutionProcessor(5);
    }
    return INVALID_TEMP;
}
static LONG Hottest(ULONG *where)
{
    LONG max = -1000;
    for (int c = 0; c < 2; c++) for (int n = 0; n < NSENS; n++) {
        if (!(S.SensorMask & (1u << (c * 16 + n)))) continue;
        LONG t = SensorDeciC(c, n, 40);
        if (t != INVALID_TEMP && t > max && t < 1500) { max = t; *where = (c << 8) | n; }
    }
    return max;
}
static void SetRow(int d, ULONG row)
{
    if (row == S.Cur[d]) return;
    Wr(Epss[d], R_PERF, row); S.Cur[d] = row; S.Changes[d]++;
}
static void RestoreFirmware(void)
{
    for (int d = 0; d < 3; d++) if (Epss[d] && (S.Mask & (1u << d))) { Wr(Epss[d], R_PERF, S.Orig[d]); S.Cur[d] = S.Orig[d]; }
}
static ULONG RowFor(int d, ULONG khz)
{
    for (ULONG r = 0; r <= S.Top[d]; r++) if (S.Khz[d][r] >= khz) return r;
    return S.Top[d];
}
static void Tick(void)
{
    ULONG64 t = KeQueryInterruptTime(), dt = t - PrevTime; PrevTime = t;
    if (dt < S.DtMin) S.DtMin = (ULONG)dt;
    if (dt > S.DtMax) S.DtMax = (ULONG)(dt > 0xFFFFFFFF ? 0xFFFFFFFF : dt);
    ULONG64 sum = ((ULONG64)S.DtSumHi << 32 | S.DtSumLo) + dt; S.DtSumLo = (ULONG)sum; S.DtSumHi = (ULONG)(sum >> 32);
    S.Ticks++;

    ULONG load[NCPU] = {0}, fast[NCPU] = {0}, got = 0;
    if (NT_SUCCESS(ZwQuerySystemInformation(8, Now, sizeof(PROC_PERF) * S.CpuCount, &got)) && dt) {
        ULONG slot = RingPos++ % AvgWin; ULONG64 wall = 0;
        RingWall[slot] = dt;
        for (ULONG k = 0; k < AvgWin; k++) wall += RingWall[k];
        for (ULONG c = 0; c < S.CpuCount; c++) {
            LONG64 total = (Now[c].KernelTime.QuadPart + Now[c].UserTime.QuadPart) - (Prev[c].KernelTime.QuadPart + Prev[c].UserTime.QuadPart);
            LONG64 idle = Now[c].IdleTime.QuadPart - Prev[c].IdleTime.QuadPart, busy = total - idle;
            if (busy < 0) busy = 0;
            ULONG64 pm = (ULONG64)busy * 1000 / dt; fast[c] = pm > 1000 ? 1000 : (ULONG)pm;
            /* v3: average over the ring; before it is full, the empty slots count as idle time of 0 length */
            RingBusy[slot][c] = (ULONG64)busy; ULONG64 sum = 0;
            for (ULONG k = 0; k < AvgWin; k++) sum += RingBusy[k][c];
            pm = wall ? sum * 1000 / wall : 0; load[c] = pm > 1000 ? 1000 : (ULONG)pm;
            if (fast[c] >= 1000) load[c] = 1000;   /* the whole last period was busy: treat as saturated now */
            Prev[c] = Now[c];
        }
    } else S.Errors++;

    ULONG where = 0; LONG hot = Hottest(&where); S.CurDeciC = hot;
    if (hot > S.MaxDeciC) { S.MaxDeciC = hot; S.MaxSensor = where; }
    if (hot >= S.GuardDeciC) { if (!S.Tripped) { S.Tripped = 1; S.Trips++; if (!S.TripTick) { S.TripTick = S.Ticks; S.TripDeciC = hot; } RestoreFirmware(); } }
    else if (S.Tripped && hot < S.CoolDeciC) S.Tripped = 0;
    if (hot >= S.HotDeciC && t - LastCapDown >= (ULONG64)S.StepMs * 10000) {
        /* v2: the step grows with the excess (1 row at Hot, one more per StepDeciC above it): gov1 saw a 76.0 C
           peak at the start of an 8-thread burn because one row per 100 ms could not keep up. */
        ULONG step = 1 + (ULONG)(hot - S.HotDeciC) / S.StepDeciC;
        LastCapDown = t;
        for (int d = 0; d < 3; d++) {
            S.Cap[d] = S.Cap[d] > S.Floor[d] + step ? S.Cap[d] - step : S.Floor[d];
            if (S.Cap[d] < S.CapMin[d]) S.CapMin[d] = S.Cap[d];
        }
    } else if (hot < S.CoolDeciC && t - LastCapUp >= 5000000) {
        LastCapUp = t;
        for (int d = 0; d < 3; d++) if (S.Cap[d] < S.Top[d]) S.Cap[d]++;
    }

    ULONG64 demandStamp = (ULONG64)InterlockedCompareExchange64(&DemandStamp, 0, 0);
    ULONG64 demand = (ULONG64)InterlockedCompareExchange64(&DemandPacket, 0, 0), now = KeQueryInterruptTime();
    Ppm.LastLo = (ULONG)demand; Ppm.LastHi = (ULONG)(demand >> 32);
    Ppm.AgeMs = !demandStamp ? 0xFFFFFFFF : demandStamp > now ? 0 : (ULONG)((now - demandStamp) / 10000 > 0xFFFFFFFE ? 0xFFFFFFFE : (now - demandStamp) / 10000);
    for (int d = 0; d < 3; d++) {
        if (!(S.Mask & (1u << d))) continue;
        ULONG l = 0;
        for (int c = 0; c < NCPU; c++) if ((DomainCpus[d] >> c) & 1 && load[c] > l) l = load[c];
        S.UtilHist[d][l / 100]++;
        ULONG hw = Rd(Epss[d], R_DOMAIN) & 0xFF; S.DomainL[d] = hw;
        if (!S.Tripped && hw != (S.Khz[d][S.Cur[d]] / 19200) && S.Khz[d][S.Cur[d]] % 19200 == 0) S.Mismatch[d]++;
        ULONG asked = Ppm.Enabled ? Op8DemandRow(demand, demandStamp, now, (unsigned)d, S.Rows[d]) : 32;
        if (!S.Tripped && asked < 32) {
            /* v3d: Windows decided (its own hysteresis); the cap still wins. */
            ULONG want = asked;
            Ppm.Want[d] = asked;
            if (want > S.Cap[d]) { want = S.Cap[d]; Ppm.Clamped[d]++; }
            SetRow(d, want); Down[d] = 0; Ppm.DemandTicks[d]++;
        } else if (!S.Tripped) {
            ULONG want = l >= 900 ? S.Cap[d] : RowFor(d, (ULONG)((ULONG64)S.Khz[d][S.Top[d]] * l / 1000 * S.MarginPct / 100));
            if (want > S.Cap[d]) want = S.Cap[d];
            if (want > S.Cur[d] || S.Cur[d] > S.Cap[d]) { SetRow(d, want); Down[d] = 0; }
            else if (want < S.Cur[d]) { if (++Down[d] >= S.DownHold) { SetRow(d, want); Down[d] = 0; } }
            else Down[d] = 0;
            Ppm.FallbackTicks[d]++;
        }
        S.Res[d][S.Cur[d]]++;
        S.ReadBack[d] = Rd(Epss[d], R_PERF);
    }
    PublishLimit(t, 0);   /* v3e */
}
#ifndef OP8_GOV_HOST_TEST   /* v3d: the host test (test-gov3d.c) drives Tick() and OnDemand() only */
static KSTART_ROUTINE Governor;
static VOID Governor(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);   /* an 8-thread burn must not starve the thermal cap */
    LARGE_INTEGER period; period.QuadPart = -(LONGLONG)S.PeriodMs * 10000;
    ULONG n = 0, every = 2000 / S.PeriodMs;
    for (;;) {
        if (KeWaitForSingleObject(&StopEvent, Executive, KernelMode, FALSE, &period) == STATUS_SUCCESS) break;
        Tick();
        if (++n >= every) { n = 0; S.StatsWrites++; WriteValue(L"Stats", REG_BINARY, &S, sizeof(S)); WriteValue(L"Ppm", REG_BINARY, &Ppm, sizeof(Ppm)); WriteValue(L"Lim", REG_BINARY, &Lim, sizeof(Lim)); }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}
static void Unmap(void)
{
    for (int d = 0; d < 3; d++) if (Epss[d]) { MmUnmapIoSpace((PVOID)Epss[d], PAGE_SIZE); Epss[d] = NULL; }
    for (int c = 0; c < 2; c++) if (Tsens[c]) { MmUnmapIoSpace((PVOID)Tsens[c], PAGE_SIZE); Tsens[c] = NULL; }
}
static DRIVER_UNLOAD Unload;
static VOID Unload(PDRIVER_OBJECT driver)
{
    UNREFERENCED_PARAMETER(driver);
    KeSetEvent(&StopEvent, IO_NO_INCREMENT, FALSE);
    if (ThreadHandle) { ZwWaitForSingleObject(ThreadHandle, FALSE, NULL); ZwClose(ThreadHandle); }
    if (DemandReg) { ExUnregisterCallback(DemandReg); DemandReg = NULL; }   /* v3d */
    if (LimitCb) { PublishLimit(KeQueryInterruptTime(), 1); ObDereferenceObject(LimitCb); LimitCb = NULL; }   /* v3e: no limit */
    RestoreFirmware();
    for (int d = 0; d < 3; d++) { S.ReadBack[d] = Rd(Epss[d], R_PERF); S.DomainL[d] = Rd(Epss[d], R_DOMAIN) & 0xFF; }
    S.Stage = 100;
    WriteValue(L"Final", REG_BINARY, &S, sizeof(S));
    WriteValue(L"PpmFinal", REG_BINARY, &Ppm, sizeof(Ppm));
    WriteValue(L"Lim", REG_BINARY, &Lim, sizeof(Lim));
    Unmap();
    ZwClose(ParametersKey);
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING serviceKey)
{
    OBJECT_ATTRIBUTES attrs; HANDLE parent = NULL;
    UNICODE_STRING parameters = RTL_CONSTANT_STRING(L"Parameters");
    InitializeObjectAttributes(&attrs, serviceKey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS status = ZwOpenKey(&parent, KEY_CREATE_SUB_KEY, &attrs);
    if (!NT_SUCCESS(status)) return status;
    InitializeObjectAttributes(&attrs, &parameters, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, parent, NULL);
    status = ZwCreateKey(&ParametersKey, KEY_SET_VALUE | KEY_QUERY_VALUE, &attrs, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    ZwClose(parent);
    if (!NT_SUCCESS(status)) return status;
    KeInitializeEvent(&StopEvent, NotificationEvent, FALSE);
    RtlZeroMemory(&S, sizeof(S));
    S.Version = 3; S.MaxDeciC = -1000; S.DtMin = 0xFFFFFFFF;
    S.Mask = ReadDword(L"Mask", 7) & 7;
    S.PeriodMs = ReadDword(L"PeriodMs", 40); if (S.PeriodMs < 10 || S.PeriodMs > 500) S.PeriodMs = 40;
    S.MarginPct = ReadDword(L"MarginPct", 125); if (S.MarginPct < 100 || S.MarginPct > 200) S.MarginPct = 125;
    S.DownHold = ReadDword(L"DownHold", 3); if (S.DownHold < 1 || S.DownHold > 50) S.DownHold = 3;
    S.GuardDeciC = (LONG)ReadDword(L"GuardDeciC", 750); if (S.GuardDeciC < 400 || S.GuardDeciC > 800) S.GuardDeciC = 750;
    S.HotDeciC = (LONG)ReadDword(L"HotDeciC", 700); if (S.HotDeciC < 350 || S.HotDeciC >= S.GuardDeciC) S.HotDeciC = S.GuardDeciC - 50;
    S.CoolDeciC = (LONG)ReadDword(L"CoolDeciC", 650); if (S.CoolDeciC < 300 || S.CoolDeciC >= S.HotDeciC) S.CoolDeciC = S.HotDeciC - 50;
    S.StepMs = ReadDword(L"StepMs", 50); if (S.StepMs < 20 || S.StepMs > 500) S.StepMs = 50;
    S.StepDeciC = ReadDword(L"StepDeciC", 15); if (S.StepDeciC < 5 || S.StepDeciC > 100) S.StepDeciC = 15;
    AvgWin = ReadDword(L"AvgWin", 5); if (AvgWin < 1 || AvgWin > 8) AvgWin = 5;   /* v3; 1 = the v2 behaviour */
    S.CpuCount = KeQueryActiveProcessorCount(NULL); if (S.CpuCount > NCPU) S.CpuCount = NCPU;
    const ULONG64 bases[3] = {EPSS_SILVER, EPSS_GOLD, EPSS_PRIME}, tb[2] = {TSENS0, TSENS1};
    const ULONG floors[3] = {4, 0, 0};
    for (int d = 0; d < 3; d++) {
        PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)bases[d];
        Epss[d] = MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        if (!Epss[d]) { status = STATUS_INSUFFICIENT_RESOURCES; goto fail; }
    }
    for (int c = 0; c < 2; c++) {
        PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)tb[c];
        Tsens[c] = MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        if (!Tsens[c]) { status = STATUS_INSUFFICIENT_RESOURCES; goto fail; }
    }
    S.Stage = 1;
    for (int c = 0; c < 2; c++) for (int n = 0; n < NSENS; n++) {
        LONG t = SensorDeciC(c, n, 200);
        if (t != INVALID_TEMP && t > -300 && t < 1500) S.SensorMask |= 1u << (c * 16 + n);
    }
    for (int d = 0; d < 3; d++) {
        S.Enable[d] = Rd(Epss[d], R_ENABLE); S.Orig[d] = Rd(Epss[d], R_PERF);
        S.Rows[d] = 32;
        for (int i = 0; i < 32; i++) {
            ULONG x = Rd(Epss[d], R_LUT + 4 * i);
            if (i > 0 && x == Rd(Epss[d], R_LUT + 4 * (i - 1))) { S.Rows[d] = i; break; }
            S.Khz[d][i] = (x >> 30) ? (x & 0xFF) * 19200 : 300000;
        }
        S.Top[d] = S.Rows[d] - 1; S.Floor[d] = floors[d] < S.Top[d] ? floors[d] : 0;
        S.Cap[d] = S.CapMin[d] = S.Top[d]; S.Cur[d] = S.Orig[d];
        if (!(S.Enable[d] & 1) || S.Rows[d] < 2 || S.Orig[d] >= S.Rows[d]) S.Mask &= ~(1u << d);
    }
    ULONG got = 0;
    status = ZwQuerySystemInformation(8, Prev, sizeof(PROC_PERF) * S.CpuCount, &got);
    if (!NT_SUCCESS(status) || S.Mask == 0 || S.SensorMask == 0) { if (NT_SUCCESS(status)) status = STATUS_NOT_SUPPORTED; S.Status = status; goto fail_write; }
    PrevTime = LastCapDown = LastCapUp = KeQueryInterruptTime();
    S.Stage = 2; S.Status = STATUS_SUCCESS;
    /* v3d: listen for op8pep's rows. A failure leaves v3's load path; it never stops the governor. */
    Ppm.Version = 1; Ppm.Enabled = ReadDword(L"PpmDemand", 1) == 1; Ppm.CbStatus = STATUS_PENDING;
    if (Ppm.Enabled) {
        UNICODE_STRING dn; OBJECT_ATTRIBUTES da; PCALLBACK_OBJECT cb = NULL;
        RtlInitUnicodeString(&dn, OP8_DEMAND_NAME);
        InitializeObjectAttributes(&da, &dn, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE | OBJ_PERMANENT, NULL, NULL);
        Ppm.CbStatus = ExCreateCallback(&cb, &da, TRUE, TRUE);
        if (NT_SUCCESS(Ppm.CbStatus)) {
            DemandReg = ExRegisterCallback(cb, OnDemand, NULL);
            ObDereferenceObject(cb);
            if (!DemandReg) Ppm.CbStatus = STATUS_UNSUCCESSFUL;
        }
        if (!NT_SUCCESS(Ppm.CbStatus)) Ppm.Enabled = 0;
    }
    WriteValue(L"Ppm", REG_BINARY, &Ppm, sizeof(Ppm));
    /* v3e: publish the cap for op8pep. A failure only stops the publishing. */
    Lim.Version = 1; Lim.Enabled = ReadDword(L"PpmLimit", 1) == 1; Lim.CbStatus = STATUS_PENDING;
    if (Lim.Enabled) {
        UNICODE_STRING ln; OBJECT_ATTRIBUTES la;
        RtlInitUnicodeString(&ln, OP8_LIMIT_NAME);
        InitializeObjectAttributes(&la, &ln, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE | OBJ_PERMANENT, NULL, NULL);
        Lim.CbStatus = ExCreateCallback(&LimitCb, &la, TRUE, TRUE);
        if (!NT_SUCCESS(Lim.CbStatus)) { LimitCb = NULL; Lim.Enabled = 0; }
    }
    WriteValue(L"Lim", REG_BINARY, &Lim, sizeof(Lim));
    WriteValue(L"Result", REG_BINARY, &S, sizeof(S));
    InitializeObjectAttributes(&attrs, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    status = PsCreateSystemThread(&ThreadHandle, SYNCHRONIZE, &attrs, NULL, NULL, Governor, NULL);
    if (!NT_SUCCESS(status)) { ThreadHandle = NULL; S.Status = status; if (DemandReg) { ExUnregisterCallback(DemandReg); DemandReg = NULL; } if (LimitCb) { ObDereferenceObject(LimitCb); LimitCb = NULL; } goto fail_write; }
    driver->DriverUnload = Unload;
    return STATUS_SUCCESS;
fail_write:
    WriteValue(L"Result", REG_BINARY, &S, sizeof(S));
fail:
    Unmap(); ZwClose(ParametersKey);
    return status;
}
#endif
