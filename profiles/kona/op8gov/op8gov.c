/* SPDX-License-Identifier: MIT */
/* Embedded EPSS governor for Silver (CPUs 0-3), Gold (4-6) and Prime (7).
 * A fresh Windows PPM demand selects a row subject to the thermal and
 * ownership limits. Without a valid demand, use the maximum busy fraction
 * of any core in the domain. Never exceed the LUT discovered at boot.
 * ThermalZones.inc groups the TSENS inputs and applies independent caps.
 * A firmware restoration trip is global. The two-second statistics ABI
 * reports all three domains, including the pre-write hardware multiplier.
 * EPSS layout follows qcom-cpufreq-hw.c, epss_soc_data.
 */
#ifndef OP8_GOV_HOST_TEST
#include <ntifs.h>
#endif
#include "../op8pep/inc/Op8CpuDemand.h"
#include "../op8pep/inc/Op8CpuLimit.h"   /* v3e */

#include "../op8pep/inc/Op8Thermal.h"
/* All ceilings use this boot's decoded LUT.
 * Initial values are research policy; BootEnvelope=0 preserves v3e. */
/* The packaged and embedded
 * builds use one named kernel event as a lifetime token. No OBJ_OPENIF. */
static HANDLE EpssOwner;
static KMUTEX GovLock;
static volatile BOOLEAN Paused;
#ifdef OP8_EMBED_GOV
/* The adapter's D-state and the platform
 * coordinator independently hold the same park. A timer cannot unpark it. */
static KEVENT PowerChanged;
static volatile LONG OwnerState;
/* Signal the existing governor only for a new
 * upward PPM edge. No EPSS or TSENS accesses in the callback. */
static VOID StoreDemand(ULONG64 packet,ULONG64 stamp);
static ULONG PauseReasons;
static volatile LONG retryWake;
static ULONG retryCount,retryRecovered;
static BOOLEAN CpuPark(ULONG reason,BOOLEAN take);
static ULONG64 ResumeAt;
/* No access to EPSS while the OS
 * coordinated platform state owns it. Applies to the embedded build only. */
BOOLEAN Op8LpiAcquire(VOID);
VOID Op8LpiRelease(VOID);
ULONG64 Op8LpiCheckEpoch(VOID);
VOID Op8ExitAfterLpi(VOID);
static volatile LONG64 floorEpoch,floorPacket,floorAt;
static ULONG64 lastLpi;
static ULONG64 jointToken;
static ULONG jointLow;
static volatile LONG jointTicks,jointDrops;
ULONG64 Op8JointIdleToken(VOID);
static ULONG BootLut[3][32];
VOID Op8ThermalPark(BOOLEAN);
VOID Op8GpuThermalEdge(LONG,BOOLEAN,BOOLEAN);
#endif
static NTSTATUS AcquireEpss(VOID)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    RtlInitUnicodeString(&name,L"\\Callback\\Op8In2010EpssOwnerV1");
    InitializeObjectAttributes(&oa,&name,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,NULL,NULL);
    return ZwCreateEvent(&EpssOwner,SYNCHRONIZE,&oa,NotificationEvent,FALSE);
}
static VOID DropEpss(VOID)
{
    if (EpssOwner) { ZwClose(EpssOwner); EpssOwner=NULL; }
}
static PCALLBACK_OBJECT ThermalBus;
static ULONG BootEnvelope, LiveSensors, ActualCap[3], StableMismatch[3];
static ULONG64 BeginTick;
static ULONG EnvelopeRecord[18];
/* ticks in a row, in all, and the longest run without all 25 sensors. */
static ULONG MissingRun, MissingAll, MissingMost;
/* The embedded build shares op8pep's key, so its records carry op8pep's prefix. */
#ifdef OP8_EMBED_GOV
#define RECORD(name) L"Status_Gov" name
#else
#define RECORD(name) name
#endif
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
#ifdef OP8_THERMAL_ZONES
/* One sample pass and the existing EPSS owner. */
#include "ThermalZones.inc"
static OP8_ZONE_POLICY Zones;
#else
static ULONG64 LastCapDown, LastCapUp;
#endif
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
#ifdef OP8_EMBED_GOV
    StoreDemand(p,(ULONG64)(ULONG_PTR)stamp);
#else
    InterlockedExchange64(&DemandPacket, (LONG64)p);
    InterlockedExchange64(&DemandStamp, (LONG64)(ULONG64)(ULONG_PTR)stamp);
#endif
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
    for (int d = 0; d < 3; d++) cap[d] = (unsigned)(S.Tripped && S.Orig[d] < ActualCap[d] ? S.Orig[d] : ActualCap[d]);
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
        /* An inaccessible all-ones
         * TSENS word also has the valid bit set. Never accept it. */
        if (v==MAXULONG) return INVALID_TEMP;
        if (v & (1u << 21)) { LONG t = (LONG)(v & 0xFFF); if (t & 0x800) t -= 0x1000; return t; }
        KeStallExecutionProcessor(5);
    }
    return INVALID_TEMP;
}
static LONG Hottest(ULONG *where)
{
    LONG max = -1000;
#ifdef OP8_THERMAL_ZONES
    ZoneBegin(&Zones);
#endif
#ifdef OP8_EMBED_GOV
    LONG gpu=-1000;
#endif
    LiveSensors = 0;
    for (int c = 0; c < 2; c++) for (int n = 0; n < NSENS; n++) {
        if (!(S.SensorMask & (1u << (c * 16 + n)))) continue;
        LONG t = SensorDeciC(c, n, 40);
#ifdef OP8_THERMAL_ZONES
        ZoneObserve(&Zones,c,n,t);
#endif
        if (t != INVALID_TEMP && t > -300 && t < 1500) LiveSensors |= 1u << (c * 16 + n);
#ifdef OP8_EMBED_GOV
        /* GPUSS-0 (0:15) and GPUSS-1 (1:8). */
        if (((!c && n==15) || (c==1 && n==8)) && t>gpu && t<1500) gpu=t;
#endif
        if (t != INVALID_TEMP && t > max && t < 1500) { max = t; *where = (c << 8) | n; }
    }
#ifdef OP8_EMBED_GOV
    const ULONG mask=(1u<<15)|(1u<<24);
    Op8GpuThermalEdge(gpu,(LiveSensors&mask)==mask,TRUE);
#endif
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
/* Keep boot policy separate from the thermal trip history. */
#if defined(OP8_EMBED_GOV) && defined(OP8_VCM_RATE_V2)
/* A temperature trip and its later release
 * belong to the same governor. Confirm recovery only during publication
 * of the exact TSENS sample. No changes to thermal decisions, cooldown,
 * PMIC state, clock rows, or the packet seen by the other consumers. */
static volatile LONG64 VcmReleaseStamp;
BOOLEAN Op8VcmOwnerReleased(ULONG64 stamp)
{
    return stamp && OwnerState==2 &&
        (ULONG64)InterlockedCompareExchange64(&VcmReleaseStamp,0,0)==stamp;
}
static BOOLEAN VcmReleaseEligible(LONG hot,ULONG flags)
{
#ifdef OP8_THERMAL_ZONES
    ULONG releaseGuard=(ULONG)SharedGuard(&S);
    if(hot>=SharedCool(&S))return FALSE;
#else
    ULONG releaseGuard=(ULONG)S.GuardDeciC;
#endif
    if (flags || !EpssOwner || OwnerState!=2 || Paused || PauseReasons || retryWake ||
        S.Tripped || !S.Trips || !S.TripTick || S.TripDeciC<releaseGuard ||
        S.Errors || S.Mask!=7 || S.CpuCount!=8 || LiveSensors!=OP8_TSENS_REQUIRED ||
        hot<=-300 || hot>=S.CoolDeciC || hot>=S.HotDeciC || hot>=S.GuardDeciC ||
        lastLpi!=Op8LpiCheckEpoch()) return FALSE;
    for (ULONG i=0;i<3;i++)
        if (!S.Top[i] || S.Cap[i]!=S.Top[i] || ActualCap[i]!=S.Top[i] || StableMismatch[i])
            return FALSE;
    return TRUE;
}
#endif
static void UpdateEnvelope(ULONG64 t, LONG hot)
{
    static const ULONG khz[3][3]={{1500000,1500000,1800000},{1800000,1800000,2000000},{0,2200000,2400000}};
    if (!BeginTick) BeginTick=t;
    ULONG phase=(ULONG)((t-BeginTick)/150000000ULL);
    if (phase>3 || !BootEnvelope) phase=3;
    ULONG flags=(S.Tripped ? Op8Hot : 0) | (S.Errors ? Op8GovFault : 0);
    if (S.Mask!=7) flags|=Op8OwnershipLost;
    for (ULONG d=0; d<3; ++d) {
        ULONG row=S.Cap[d];
        if (row<S.Top[d]) flags|=Op8Limited;
        if (phase<3 && khz[phase][d])
            while (row>S.Floor[d] && S.Khz[d][row]>khz[phase][d]) --row;
        if (BootEnvelope && LiveSensors!=OP8_TSENS_REQUIRED && row>S.Floor[d]) row=S.Floor[d];
#ifdef OP8_EMBED_GOV
        /* A restart ramp is distinct from a
         * thermal trip. Preserve the real thermal cap in S.Cap. */
        if (ResumeAt && t>=ResumeAt) {
            ULONG64 grant=S.Floor[d]+(t-ResumeAt)/500000ULL;
            if (grant<row) row=(ULONG)grant;
        }
#endif
        ActualCap[d]=row;
        EnvelopeRecord[4+d]=row;
    }
    EnvelopeRecord[0]=1; EnvelopeRecord[1]=phase; EnvelopeRecord[2]=flags; EnvelopeRecord[3]=LiveSensors;
    if (ThermalBus) {
#if defined(OP8_EMBED_GOV) && defined(OP8_VCM_RATE_V2)
        InterlockedExchange64(&VcmReleaseStamp,VcmReleaseEligible(hot,flags)?(LONG64)t:0);
#endif
        ExNotifyCallback(ThermalBus,(PVOID)(ULONG_PTR)t,(PVOID)(ULONG_PTR)Op8PackThermal(LiveSensors,hot,S.PeriodMs,flags));
#if defined(OP8_EMBED_GOV) && defined(OP8_VCM_RATE_V2)
        InterlockedExchange64(&VcmReleaseStamp,0);
#endif
    }
}
#ifdef OP8_EMBED_GOV
#include "PpmRise.inc"
#endif
static void Tick(void)
{
    ULONG64 t = KeQueryInterruptTime(), dt = t - PrevTime; PrevTime = t;
    if (dt < S.DtMin) S.DtMin = (ULONG)dt;
    if (dt > S.DtMax) S.DtMax = (ULONG)(dt > 0xFFFFFFFF ? 0xFFFFFFFF : dt);
    ULONG64 sum = ((ULONG64)S.DtSumHi << 32 | S.DtSumLo) + dt; S.DtSumLo = (ULONG)sum; S.DtSumHi = (ULONG)(sum >> 32);
    S.Ticks++;

    ULONG load[NCPU] = {0}, fast[NCPU] = {0}, got = 0;
#ifdef OP8_EMBED_GOV
    BOOLEAN sampled=FALSE;
#endif
    if (NT_SUCCESS(ZwQuerySystemInformation(8, Now, sizeof(PROC_PERF) * S.CpuCount, &got)) && dt) {
#ifdef OP8_EMBED_GOV
        sampled=got>=sizeof(PROC_PERF)*S.CpuCount && S.CpuCount==8;
#endif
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
    /* one late TSENS word is not a lost sensor. Three ticks in a row are;
     * until then the readable sensors still limit, and nothing is raised or released. */
    const BOOLEAN whole=LiveSensors==OP8_TSENS_REQUIRED;
    MissingRun=whole?0:MissingRun+1;
    if (!whole) MissingAll++;
    if (MissingRun>MissingMost) MissingMost=MissingRun;
    EnvelopeRecord[16]=MissingAll;EnvelopeRecord[17]=MissingMost;
    if (MissingRun>=3) {
        if (!S.Tripped) { S.Tripped=1; S.Trips++; }
        for (int d=0;d<3;d++) if (S.Mask&(1u<<d)) {
            S.Cap[d]=S.Floor[d];SetRow(d,S.Floor[d]);
        }
        UpdateEnvelope(t,hot);
        PublishLimit(t,0);
        return;
    }
    /* Shared/failed sensors retain the
     * original firmware restoration guard. Global maximum stays raw. */
#ifdef OP8_THERMAL_ZONES
    BOOLEAN guard=ZoneHard(&Zones,&S,hot,whole);
    BOOLEAN clear=whole && Zones.shared<SharedCool(&S) && hot<S.CoolDeciC;
#else
    BOOLEAN guard=hot>=S.GuardDeciC;
    BOOLEAN clear=whole && hot<S.CoolDeciC;
#endif
    if (guard) { if (!S.Tripped) { S.Tripped = 1; S.Trips++; if (!S.TripTick) { S.TripTick = S.Ticks; S.TripDeciC = hot; } RestoreFirmware(); } }
    else if (clear && S.Tripped) S.Tripped = 0;
#ifdef OP8_THERMAL_ZONES
    /* Only change the soft cap calculation.
     * Missing sensors and the global firmware guard execute above. */
    ZoneApply(&Zones,&S,t,hot,whole);
#else
    if (hot >= S.HotDeciC && t - LastCapDown >= (ULONG64)S.StepMs * 10000) {
        /* v2: the step grows with the excess (1 row at Hot, one more per StepDeciC above it): gov1 saw a 76.0 C
           peak at the start of an 8-thread burn because one row per 100 ms could not keep up. */
        ULONG step = 1 + (ULONG)(hot - S.HotDeciC) / S.StepDeciC;
        LastCapDown = t;
        for (int d = 0; d < 3; d++) {
            S.Cap[d] = S.Cap[d] > S.Floor[d] + step ? S.Cap[d] - step : S.Floor[d];
            if (S.Cap[d] < S.CapMin[d]) S.CapMin[d] = S.Cap[d];
        }
    } else if (whole && hot < S.CoolDeciC && t - LastCapUp >= 5000000) {
        LastCapUp = t;
        for (int d = 0; d < 3; d++) if (S.Cap[d] < S.Top[d]) S.Cap[d]++;
    }
#endif

    UpdateEnvelope(t,hot);
#ifdef OP8_EMBED_GOV
    ULONG64 demandStamp, demand=ReadDemand(&demandStamp), now=KeQueryInterruptTime();
#else
    ULONG64 demandStamp = (ULONG64)InterlockedCompareExchange64(&DemandStamp, 0, 0);
    ULONG64 demand = (ULONG64)InterlockedCompareExchange64(&DemandPacket, 0, 0), now = KeQueryInterruptTime();
#endif
#ifdef OP8_EMBED_GOV
    /* A standby hint never stops TSENS.
     * Drop only after five consecutive light samples. A rising load or
     * a fresh Windows request above the floor wins on the next tick. */
    ULONG64 epoch=Op8JointIdleToken();
    BOOLEAN light=sampled && !S.Tripped && !S.Errors && epoch && S.Mask==7;
    for (ULONG c=0;c<S.CpuCount;c++) if (load[c]>=150 || fast[c]>=300) light=FALSE;
    for (ULONG d=0;d<3;d++) {
        ULONG ask=Op8DemandRow(demand,demandStamp,now,d,S.Rows[d]);
        if (Ppm.Enabled && ask<32 && ask>S.Floor[d]) light=FALSE;
    }
    if (!light || jointToken!=epoch) jointLow=0;
    jointToken=epoch;
    if (light && jointLow<5) jointLow++;
    if (jointLow>=5 && epoch==Op8JointIdleToken()) InterlockedIncrement(&jointTicks);
#endif
    Ppm.LastLo = (ULONG)demand; Ppm.LastHi = (ULONG)(demand >> 32);
    Ppm.AgeMs = !demandStamp ? 0xFFFFFFFF : demandStamp > now ? 0 : (ULONG)((now - demandStamp) / 10000 > 0xFFFFFFFE ? 0xFFFFFFFE : (now - demandStamp) / 10000);
    for (int d = 0; d < 3; d++) {
        if (!(S.Mask & (1u << d))) continue;
        ULONG l = 0;
        for (int c = 0; c < NCPU; c++) if ((DomainCpus[d] >> c) & 1 && load[c] > l) l = load[c];
        S.UtilHist[d][l / 100]++;
        ULONG hw = Rd(Epss[d], R_DOMAIN) & 0xFF; S.DomainL[d] = hw;
        if (!S.Tripped && hw != (S.Khz[d][S.Cur[d]] / 19200) && S.Khz[d][S.Cur[d]] % 19200 == 0) S.Mismatch[d]++;
        /* The observation is from before this tick's write, so compare against the previous request. */
        ULONG before=Rd(Epss[d],R_PERF);
        if (!S.Tripped && before<S.Rows[d] && before==S.Cur[d] && S.Khz[d][before]%19200==0 &&
            hw!=S.Khz[d][before]/19200) {
            if (StableMismatch[d]!=0xffffffffu) ++StableMismatch[d];
        } else StableMismatch[d]=0;
        EnvelopeRecord[7+d]=StableMismatch[d];
        EnvelopeRecord[10+d]=before; EnvelopeRecord[13+d]=hw;
        ULONG asked = Ppm.Enabled ? Op8DemandRow(demand, demandStamp, now, (unsigned)d, S.Rows[d]) : 32;
#ifdef OP8_EMBED_GOV
        if (!S.Tripped && jointLow>=5 && epoch && epoch==Op8JointIdleToken() &&
            demandStamp==(ULONG64)InterlockedCompareExchange64(&DemandStamp,0,0)) {
            if (S.Cur[d]!=S.Floor[d]) InterlockedIncrement(&jointDrops);
            SetRow(d,S.Floor[d]);Down[d]=0;
        } else
#endif
        if (!S.Tripped && asked < 32) {
            /* v3d: Windows decided (its own hysteresis); the cap still wins. */
            ULONG want = asked;
            Ppm.Want[d] = asked;
            if (want > ActualCap[d]) { want = ActualCap[d]; Ppm.Clamped[d]++; }
            SetRow(d, want); Down[d] = 0; Ppm.DemandTicks[d]++;
        } else if (!S.Tripped) {
            ULONG want = l >= 900 ? ActualCap[d] : RowFor(d, (ULONG)((ULONG64)S.Khz[d][S.Top[d]] * l / 1000 * S.MarginPct / 100));
            if (want > ActualCap[d]) want = ActualCap[d];
            if (want > S.Cur[d] || S.Cur[d] > ActualCap[d]) { SetRow(d, want); Down[d] = 0; }
            else if (want < S.Cur[d]) { if (++Down[d] >= S.DownHold) { SetRow(d, want); Down[d] = 0; } }
            else Down[d] = 0;
            Ppm.FallbackTicks[d]++;
        }
        S.Res[d][S.Cur[d]]++;
        S.ReadBack[d] = Rd(Epss[d], R_PERF);
    }
    PublishLimit(t, 0);   /* v3e */
#ifdef OP8_EMBED_GOV
    BOOLEAN floorOk=light && jointLow>=5 && !Paused && epoch &&
#ifdef OP8_THERMAL_ZONES
        hot<SharedCool(&S) &&
#endif
        LiveSensors==OP8_TSENS_REQUIRED && hot<S.CoolDeciC &&
        demandStamp==(ULONG64)InterlockedCompareExchange64(&DemandStamp,0,0);
    for (ULONG i=0;i<3;i++)
        if (S.ReadBack[i]!=S.Floor[i] || StableMismatch[i]) floorOk=FALSE;
    InterlockedExchange64(&floorAt,(LONG64)t);
    InterlockedExchange64(&floorPacket,(LONG64)demand);
    InterlockedExchange64(&floorEpoch,floorOk?(LONG64)epoch:0);
#endif
}
#ifndef OP8_GOV_HOST_TEST   /* v3d: the host test (test-gov3d.c) drives Tick() and OnDemand() only */
#ifdef OP8_EMBED_GOV
/* Run on the existing worker after LPI.
 * No clock writer or new timer runs in the processor callbacks.
 * Reject a changed LUT before applying any of the old row numbers. */
static BOOLEAN ResumeLpi(VOID)
{
    ULONG64 after=Op8LpiCheckEpoch();
    if (after==lastLpi) return TRUE;
    ULONG cur[3];
    if (S.Mask!=7) return FALSE;
    for (ULONG i=0;i<3;i++) {
        ULONG enable=Rd(Epss[i],R_ENABLE);
        cur[i]=Rd(Epss[i],R_PERF);
        if (enable==MAXULONG || !(enable&1) || cur[i]>=S.Rows[i]) return FALSE;
        for (ULONG j=0;j<S.Rows[i];j++)
            if (Rd(Epss[i],R_LUT+j*4)!=BootLut[i][j]) return FALSE;
    }
    for (ULONG i=0;i<3;i++) S.Cur[i]=cur[i];
    RtlZeroMemory(StableMismatch,sizeof(StableMismatch));
    lastLpi=after;
    /* A completed root state
     * invalidates the previous DRV2 idle observation. */
    Op8ExitAfterLpi();
    return TRUE;
}
#endif
static KSTART_ROUTINE Governor;
static VOID Governor(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);   /* an 8-thread burn must not starve the thermal cap */
#ifdef OP8_EMBED_GOV
    PVOID signals[3]={&StopEvent,&PowerChanged,&Rise.event};
    ULONG64 interval=(ULONG64)S.PeriodMs*10000, deadline=KeQueryInterruptTime()+interval;
#else
    LARGE_INTEGER period; period.QuadPart = -(LONGLONG)S.PeriodMs * 10000;
#endif
    ULONG n = 0, every = 2000 / S.PeriodMs;
    for (;;) {
#ifdef OP8_EMBED_GOV
        /* Retry only on an awake device after
         * a real resume. No periodic wake while either owner is parked. */
        LONG retry=InterlockedCompareExchange(&retryWake,0,0);
        LARGE_INTEGER delay;
        /* Do not restart the thermal deadline on an
         * early wake. Stop and power events have priority over PPM. */
        ULONG64 now=KeQueryInterruptTime();
        BOOLEAN parked=Paused;
        delay.QuadPart=retry?-(10000LL<<min((ULONG)retry,10u)):
                         now<deadline?-(LONGLONG)(deadline-now):0;
        NTSTATUS wait=KeWaitForMultipleObjects((retry||parked)?2:3,signals,WaitAny,
                             Executive,KernelMode,FALSE,(!retry&&parked)?NULL:&delay,NULL);
        if (wait==STATUS_WAIT_0) break;
        if (wait==STATUS_WAIT_0+1) {deadline=KeQueryInterruptTime()+interval;continue;}
        if (retry) {if(wait==STATUS_TIMEOUT)(void)CpuPark(0,FALSE);continue;}
        if (wait==STATUS_WAIT_0+2 && KeQueryInterruptTime()<deadline) {
            KeWaitForSingleObject(&GovLock,Executive,KernelMode,FALSE,NULL);
            if (RiseEligible() && Op8LpiAcquire()) {
                RiseService(deadline);
                Op8LpiRelease();
            } else RiseReset(FALSE);
            KeReleaseMutex(&GovLock,FALSE);
            continue;
        }
        if (wait!=STATUS_TIMEOUT && wait!=STATUS_WAIT_0+2) continue;
#else
        if (KeWaitForSingleObject(&StopEvent, Executive, KernelMode, FALSE, &period) == STATUS_SUCCESS) break;
#endif
        KeWaitForSingleObject(&GovLock,Executive,KernelMode,FALSE,NULL);
#ifdef OP8_EMBED_GOV
        RiseReset(FALSE);
        if (!Paused && Op8LpiAcquire()) {
            InterlockedExchange64(&floorEpoch,0);
            if (ResumeLpi()) { Tick();RiseArm(); }
            else {
                /* The owner cannot translate the cached LUT to new hardware. */
                Paused=TRUE;jointLow=0;jointToken=0;
                Op8ThermalPark(TRUE);
                InterlockedExchange(&retryWake,1);
            }
            Op8LpiRelease();
        }
#else
        if (!Paused) Tick();
#endif
        KeReleaseMutex(&GovLock,FALSE);
#ifdef OP8_EMBED_GOV
        deadline=KeQueryInterruptTime()+interval;
#endif
        if (Paused) continue;
#ifdef OP8_EMBED_GOV
        if (n+1>=every) WriteValue(RECORD(L"RiseV1"),REG_BINARY,&Rise.stats,sizeof(Rise.stats));
#endif
        if (++n >= every) { n = 0; S.StatsWrites++; WriteValue(RECORD(L"EnvelopeV1"),REG_BINARY,EnvelopeRecord,sizeof(EnvelopeRecord)); WriteValue(RECORD(L"Stats"), REG_BINARY, &S, sizeof(S)); WriteValue(RECORD(L"Ppm"), REG_BINARY, &Ppm, sizeof(Ppm)); WriteValue(RECORD(L"Lim"), REG_BINARY, &Lim, sizeof(Lim)); }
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
    if (ThermalBus) {
        ExNotifyCallback(ThermalBus,(PVOID)(ULONG_PTR)KeQueryInterruptTime(),
            (PVOID)(ULONG_PTR)Op8PackThermal(0,0,S.PeriodMs,Op8Stopped));
        ObDereferenceObject(ThermalBus); ThermalBus=NULL;
    }
    if (LimitCb) { PublishLimit(KeQueryInterruptTime(), 1); ObDereferenceObject(LimitCb); LimitCb = NULL; }   /* v3e: no limit */
#ifdef OP8_EMBED_GOV
    if (Op8LpiAcquire()) {
        if (!Paused && ResumeLpi()) RestoreFirmware();
        Op8LpiRelease();
    }
#else
    RestoreFirmware();
    for (int d = 0; d < 3; d++) { S.ReadBack[d] = Rd(Epss[d], R_PERF); S.DomainL[d] = Rd(Epss[d], R_DOMAIN) & 0xFF; }
#endif
    S.Stage = 100;
    WriteValue(RECORD(L"Final"), REG_BINARY, &S, sizeof(S));
    WriteValue(RECORD(L"PpmFinal"), REG_BINARY, &Ppm, sizeof(Ppm));
    WriteValue(RECORD(L"Lim"), REG_BINARY, &Lim, sizeof(Lim));
    Unmap();
    ZwClose(ParametersKey);
    DropEpss();
}

static NTSTATUS StartGovernor(PDRIVER_OBJECT driver, PUNICODE_STRING serviceKey)
{
    OBJECT_ATTRIBUTES attrs; HANDLE parent = NULL;
    UNICODE_STRING parameters;
    RtlInitUnicodeString(&parameters,L"Parameters");
    KeInitializeMutex(&GovLock,0);
    InitializeObjectAttributes(&attrs, serviceKey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS status = ZwOpenKey(&parent, KEY_CREATE_SUB_KEY, &attrs);
    if (!NT_SUCCESS(status)) return status;
    InitializeObjectAttributes(&attrs, &parameters, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, parent, NULL);
    status = ZwCreateKey(&ParametersKey, KEY_SET_VALUE | KEY_QUERY_VALUE, &attrs, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    ZwClose(parent);
    if (!NT_SUCCESS(status)) return status;
    KeInitializeEvent(&StopEvent, NotificationEvent, FALSE);
#ifdef OP8_EMBED_GOV
    KeInitializeEvent(&PowerChanged,SynchronizationEvent,FALSE);
    RiseInit();
#endif
    RtlZeroMemory(&S, sizeof(S));
    S.Version = 3; S.MaxDeciC = -1000; S.DtMin = 0xFFFFFFFF;
    S.Mask = ReadDword(L"Mask", 7) & 7;
    S.PeriodMs = ReadDword(L"PeriodMs", 40); if (S.PeriodMs < 10 || S.PeriodMs > 500) S.PeriodMs = 40;
    S.MarginPct = ReadDword(L"MarginPct", 125); if (S.MarginPct < 100 || S.MarginPct > 200) S.MarginPct = 125;
    S.DownHold = ReadDword(L"DownHold", 3); if (S.DownHold < 1 || S.DownHold > 50) S.DownHold = 3;
#ifdef OP8_THERMAL_ZONES
    /* CPU-only limits. If the board
     * supplies stricter valid values, never raise them. No registry edits. */
    S.GuardDeciC=(LONG)ReadDword(L"GuardDeciC",800);
    if (S.GuardDeciC<400 || S.GuardDeciC>800) S.GuardDeciC=750;
    S.HotDeciC=(LONG)ReadDword(L"HotDeciC",750);
    if(S.HotDeciC>750)S.HotDeciC=750;
    if(S.HotDeciC<350 || S.HotDeciC>=S.GuardDeciC)S.HotDeciC=S.GuardDeciC-50;
    S.CoolDeciC=(LONG)ReadDword(L"CoolDeciC",700);
    if(S.CoolDeciC>700)S.CoolDeciC=700;
    if(S.CoolDeciC<300 || S.CoolDeciC>=S.HotDeciC)S.CoolDeciC=S.HotDeciC-50;
#else
    S.GuardDeciC = (LONG)ReadDword(L"GuardDeciC", 750); if (S.GuardDeciC < 400 || S.GuardDeciC > 800) S.GuardDeciC = 750;
    S.HotDeciC = (LONG)ReadDword(L"HotDeciC", 700); if (S.HotDeciC < 350 || S.HotDeciC >= S.GuardDeciC) S.HotDeciC = S.GuardDeciC - 50;
    S.CoolDeciC = (LONG)ReadDword(L"CoolDeciC", 650); if (S.CoolDeciC < 300 || S.CoolDeciC >= S.HotDeciC) S.CoolDeciC = S.HotDeciC - 50;
#endif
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
#ifdef OP8_EMBED_GOV
            BootLut[d][i]=x;
#endif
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
#ifdef OP8_THERMAL_ZONES
    PrevTime=KeQueryInterruptTime();
    ZoneReset(&Zones,PrevTime);
#else
    PrevTime = LastCapDown = LastCapUp = KeQueryInterruptTime();
#endif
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
    WriteValue(RECORD(L"Ppm"), REG_BINARY, &Ppm, sizeof(Ppm));
    /* v3e: publish the cap for op8pep. A failure only stops the publishing. */
    Lim.Version = 1; Lim.Enabled = ReadDword(L"PpmLimit", 1) == 1; Lim.CbStatus = STATUS_PENDING;
    if (Lim.Enabled) {
        UNICODE_STRING ln; OBJECT_ATTRIBUTES la;
        RtlInitUnicodeString(&ln, OP8_LIMIT_NAME);
        InitializeObjectAttributes(&la, &ln, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE | OBJ_PERMANENT, NULL, NULL);
        Lim.CbStatus = ExCreateCallback(&LimitCb, &la, TRUE, TRUE);
        if (!NT_SUCCESS(Lim.CbStatus)) { LimitCb = NULL; Lim.Enabled = 0; }
    }
    WriteValue(RECORD(L"Lim"), REG_BINARY, &Lim, sizeof(Lim));
    WriteValue(RECORD(L"Result"), REG_BINARY, &S, sizeof(S));
    InitializeObjectAttributes(&attrs, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    BootEnvelope=ReadDword(L"BootEnvelope",0)==1;
    {
        UNICODE_STRING name; OBJECT_ATTRIBUTES oa;
        RtlInitUnicodeString(&name,OP8_THERMAL_NAME);
        InitializeObjectAttributes(&oa,&name,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE|OBJ_PERMANENT,NULL,NULL);
        if (!NT_SUCCESS(ExCreateCallback(&ThermalBus,&oa,TRUE,FALSE))) ThermalBus=NULL;
    }
    status = PsCreateSystemThread(&ThreadHandle, SYNCHRONIZE, &attrs, NULL, NULL, Governor, NULL);
    if (!NT_SUCCESS(status)) { if (ThermalBus) { ObDereferenceObject(ThermalBus); ThermalBus=NULL; } ThreadHandle = NULL; S.Status = status; if (DemandReg) { ExUnregisterCallback(DemandReg); DemandReg = NULL; } if (LimitCb) { ObDereferenceObject(LimitCb); LimitCb = NULL; } goto fail_write; }
#if defined(OP8_EMBED_GOV)
    UNREFERENCED_PARAMETER(driver);
#else
    driver->DriverUnload = Unload;
#endif
    return STATUS_SUCCESS;
fail_write:
    WriteValue(RECORD(L"Result"), REG_BINARY, &S, sizeof(S));
fail:
    Unmap(); ZwClose(ParametersKey);
    return status;
}
static NTSTATUS OwnAndStart(PDRIVER_OBJECT driver,PUNICODE_STRING path)
{
    NTSTATUS status=AcquireEpss();
    if (status!=STATUS_SUCCESS) return STATUS_DEVICE_BUSY;
    status=StartGovernor(driver,path);
    if (!NT_SUCCESS(status)) DropEpss();
    return status;
}
#ifndef OP8_EMBED_GOV
DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT driver,PUNICODE_STRING path)
{
    return OwnAndStart(driver,path);
}
#else
static NTSTATUS startStatus=STATUS_NOT_SUPPORTED;
static BOOLEAN LegacyDisabled(VOID)
{
    UNICODE_STRING key,value;
    OBJECT_ATTRIBUTES oa;
    HANDLE h;
    RtlInitUnicodeString(&key,L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\op8gov");
    InitializeObjectAttributes(&oa,&key,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,NULL,NULL);
    NTSTATUS st=ZwOpenKey(&h,KEY_QUERY_VALUE,&oa);
    if (st==STATUS_OBJECT_NAME_NOT_FOUND) return TRUE;
    if (st!=STATUS_SUCCESS) return FALSE;
    ULONG buf[8],size;
    PKEY_VALUE_PARTIAL_INFORMATION v=(PKEY_VALUE_PARTIAL_INFORMATION)buf;
    RtlInitUnicodeString(&value,L"Start");
    st=ZwQueryValueKey(h,&value,KeyValuePartialInformation,buf,sizeof(buf),&size);
    ZwClose(h);
    return st==STATUS_SUCCESS && v->Type==REG_DWORD && v->DataLength==4 && *(PULONG)v->Data==4;
}
NTSTATUS Op8EmbeddedStart(PUNICODE_STRING path)
{
    if (!path || KeGetCurrentIrql()!=PASSIVE_LEVEL || InterlockedCompareExchange(&OwnerState,1,0))
        return STATUS_INVALID_DEVICE_STATE;
    startStatus=LegacyDisabled()?OwnAndStart(NULL,path):STATUS_DEVICE_BUSY;
    InterlockedExchange(&OwnerState,NT_SUCCESS(startStatus)?2:3);
    return startStatus;
}
/* A pause drains Tick under GovLock.
 * Validate all domains before resuming writes. Never reapply a PPM
 * packet or a CPU delta that spans a sleep interval. */
static BOOLEAN CpuPark(ULONG reason,BOOLEAN take)
{
    if (OwnerState!=2 || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    KeWaitForSingleObject(&GovLock,Executive,KernelMode,FALSE,NULL);
    BOOLEAN ok=FALSE,access=FALSE;
    if (OwnerState!=2) goto leave;
    ULONG previous=PauseReasons;
    ULONG next=take?(previous|reason):(previous&~reason);
    LONG retry=InterlockedCompareExchange(&retryWake,0,0);
    if (!reason && (!retry || previous || !Paused)) goto leave;
    /* Keep actual D0Exit intent even if the floor readback fails.
     * A failed resume must not leave us waiting on a nonexistent
     * future D0Entry. Each caller retires only its own reason. */
    PauseReasons=next;
    if (next) {
        InterlockedExchange(&retryWake,0);
        if (!Paused) {
            Paused=TRUE;jointLow=0;jointToken=0;
            RiseReset(TRUE);
            Op8ThermalPark(TRUE);
        }
        KeSetEvent(&PowerChanged,IO_NO_INCREMENT,FALSE);
        if (previous) {ok=TRUE;goto leave;}
    } else if (!Paused && !retry) {ok=TRUE;goto leave;}
    access=Op8LpiAcquire();
    if (!access || S.Mask!=7) goto fail;
    ULONG before[3];
    for (int i=0;i<3;i++) {
        ULONG enable=Rd(Epss[i],R_ENABLE);
        before[i]=Rd(Epss[i],R_PERF);
        if (!(enable&1) || enable==MAXULONG || before[i]>=S.Rows[i]) goto fail;
        for (ULONG j=0;j<S.Rows[i];j++)
            if (Rd(Epss[i],R_LUT+j*4)!=BootLut[i][j]) goto fail;
    }
    for (int i=0;i<3;i++) {
        S.Cur[i]=before[i];SetRow(i,S.Floor[i]);
        if (Rd(Epss[i],R_PERF)!=S.Floor[i]) goto fail;
        ActualCap[i]=S.Floor[i];
    }
    if (!next) {
        ULONG got=0,bytes=sizeof(PROC_PERF)*S.CpuCount;
        if (!NT_SUCCESS(ZwQuerySystemInformation(8,Prev,bytes,&got)) || got<bytes) goto fail;
        RtlZeroMemory(RingBusy,sizeof(RingBusy));RtlZeroMemory(RingWall,sizeof(RingWall));
        RtlZeroMemory(StableMismatch,sizeof(StableMismatch));
        RtlZeroMemory(Down,sizeof(Down));
        RiseReset(TRUE);
        RingPos=0;BeginTick=0;
#ifdef OP8_THERMAL_ZONES
        PrevTime=ResumeAt=KeQueryInterruptTime();
        ZoneReset(&Zones,PrevTime);
#else
        PrevTime=LastCapUp=LastCapDown=ResumeAt=KeQueryInterruptTime();
#endif
        lastLpi=Op8LpiCheckEpoch();
        if (retry) retryRecovered++;
        InterlockedExchange(&retryWake,0);
        Op8ThermalPark(FALSE);
        Paused=FALSE;
        KeSetEvent(&PowerChanged,IO_NO_INCREMENT,FALSE);
    }
    ok=TRUE;goto leave;
fail:
    if (!next) {
        retryCount++;
        InterlockedExchange(&retryWake,retry<10?retry+1:10);
        KeSetEvent(&PowerChanged,IO_NO_INCREMENT,FALSE);
    }
leave:
    InterlockedExchange64(&floorEpoch,0);
    if (access) Op8LpiRelease();
    KeReleaseMutex(&GovLock,FALSE);
    return ok;
}
BOOLEAN Op8EmbeddedLpiReady(ULONG64 epoch)
{
    /* A parked or stalled sampling thread
     * must not leave a thermal and minimum-rate grant valid forever. */
    ULONG64 stamp=(ULONG64)InterlockedCompareExchange64(&floorAt,0,0);
    ULONG64 now=KeQueryInterruptTime();
    return epoch && OwnerState==2 && !Paused && stamp && now>=stamp &&
        now-stamp<=(ULONG64)S.PeriodMs*30000ULL &&
        epoch==(ULONG64)InterlockedCompareExchange64(&floorEpoch,0,0) &&
        lastLpi==Op8LpiCheckEpoch() &&
        InterlockedCompareExchange64(&DemandPacket,0,0)==InterlockedCompareExchange64(&floorPacket,0,0);
}
BOOLEAN Op8EmbeddedRetention(BOOLEAN pause)
{
    return CpuPark(2,pause);
}
VOID Op8EmbeddedPause(BOOLEAN pause)
{
    (void)CpuPark(1,pause);
}
VOID Op8EmbeddedStop(VOID)
{
    if (InterlockedCompareExchange(&OwnerState,4,2)==2) Unload(NULL);
}
BOOLEAN Op8EmbeddedRunning(VOID)
{
    return InterlockedCompareExchange(&OwnerState,0,0)==2;
}
VOID Op8EmbeddedRetry(ULONG *v)
{
    v[0]=1;v[1]=PauseReasons;v[2]=(ULONG)retryWake;v[3]=retryCount;v[4]=retryRecovered;
}
VOID Op8EmbeddedJoint(ULONG *v)
{
    v[0]=1;v[1]=!!Op8JointIdleToken();v[2]=(ULONG)jointTicks;v[3]=(ULONG)jointDrops;
}
VOID Op8EmbeddedStatus(ULONG *v)
{
    v[0]=(ULONG)OwnerState;v[1]=(ULONG)startStatus;v[2]=Paused;
}
#endif
#endif
