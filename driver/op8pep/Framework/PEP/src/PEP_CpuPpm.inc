/* 2026-12-15: PEP stage 4a: CPU performance states go to Windows PPM (observe only).
 *
 * Why: FxPPM (the processor driver of the eight ACPI0007 devices \_SB.SYSM.CLUS.CPU0..7) registers each processor with
 * PoFx and asks the PEP that accepted it for performance states (learn.microsoft.com/windows-hardware/drivers/kernel/
 * ppm-notifications). No PEP accepts them today: System event 55 says "Performance state type: None" and Windows never
 * changes a CPU clock; op8gov does that outside Windows. The earlier PEP_Ppm.inc waits for a provider that nothing binds,
 * and its CpuId() matches "\_SB.CPUn", a name this DSDT does not have (stage-1 PoFx rundown: \_SB.SYSM.CLUS.CPUn).
 *
 * Gate: \_SB.PEP0.OPPM, read in PrepareHardware before PoFx registration (Op8CpuGate). Absent (every daily image) or
 * any value other than 1: no processor callback and nothing below runs, the same as 1.2.10.0. 1 = observe: accept
 * CPU0-7, offer the EPSS rows as discrete performance states, record what Windows asks for. Nothing is written: the
 * EPSS pages are mapped read-only; op8gov keeps the clocks and the thermal cap.
 *
 * Rows: this phone's own EPSS LUT (+0x100, one word per row until a row repeats, as op8gov and Linux
 * qcom-cpufreq-hw.c epss_soc_data read it). A row is offered when its source is the PLL (bits 31:30 != 0):
 * kHz = (word & 0xff) * 19200. Leading XO rows are not offered (silver row 0: its parent rate is not known).
 * Performance value = MHz (fastest first, strictly decreasing, checked).
 * Domains (DSDT): CPU0-3 silver 0x18591000, CPU4-6 gold 0x18592000, CPU7 prime 0x18593000. SW_ANY: one PERF_STATE
 * register per domain, so Windows resolves the domain and sends one request (PEP_PPM_QUERY_DOMAIN_INFO). Each
 * PERF_SET_STATE records MPIDR_EL1 Aff1 of the processor it runs on: with SW_ANY that is a processor of the domain,
 * which checks the name -> domain map on the phone.
 * LPI notifications are not handled (FALSE), as QualcommPEP ppm.c with LPI off: idle stays on the ACPI _LPI states.
 *
 * Status_CpuPpmV1 (OP8_CPU_STATUS_WORDS):
 *   0 version 1, 1 mode, 2 OPPM evaluation status, 3 OPPM value (~0 not read), 4 table check (0 ok | reason | domain << 8),
 *   5 hardware rows s | g << 8 | p << 16, 6 first offered row s | g << 8 | p << 16,
 *   7 PREPARE seen | accepted << 8 | registered << 16 | unregistered << 24 (CPU bit masks),
 *   8 QUERY_CAPABILITIES, 9 QUERY_PERF_CAPABILITIES, 10 QUERY_DISCRETE_PERF_STATES, 11 QUERY_DOMAIN_INFO,
 *   12 PERF_CONSTRAINTS, 13 PERF_CHECK_COMPLETE, 14 PERF_SET, 15 EPP + AUTONOMOUS queries, 16 LPI_*, 17 other,
 *   18 last other code | 0x10000 when it named one of our processors, 19 VETO_REASONS + ENTER/RESUME_SYSTEM_STATE,
 *   20..22 PERF_SET_STATE per domain, 23..25 last request: desired row | Minimum state << 8 | Maximum state << 16 |
 *   Aff1 << 24 (states as Windows sent them, 0 = fastest; 0xff for PERF_SET),
 *   26..28 PERF_STATE readback at that request, 29 Aff1 outside the domain | out-of-range requests << 16,
 *   30 ms of the first processor notification, 31 ms of the last PERF_SET_STATE,
 *   32 + 32 * domain + row: ms that Windows wanted the row (hardware row index), the current one included.
 *
 * 2026-12-15, 1.2.12.0. #50 (r134d, PEP0 stack all boot-start): CPU0-7 were prepared,
 * accepted and registered (0xff) and QUERY_CAPABILITIES came 8 times, yet Windows never asked QUERY_PERF_CAPABILITIES
 * and event 55 kept PerformanceImplementation 0 (None). The 4a answer had FeedbackCounterCount = 0. Both references
 * report feedback counters: stock qcpep8250 0x80AE0 answers 2 (project notes A.2) and QualcommPEP
 * ppm.c answers 1 (its commit e8aa9ec "restore processor performance control" added it with QUERY_FEEDBACK_COUNTERS
 * and FEEDBACK_READ). Now: one counter, instantaneous, frequency in MHz, not affinitized (one EPSS page per domain).
 * Value = EPSS DOMAIN_STATE (+0x20) low byte * 19.2 MHz: the delivered clock, LMh throttling included, as Linux
 * qcom-cpufreq-hw.c qcom_lmh_get_throttle_freq and op8gov v3 (R_DOMAIN & 0xFF) read it. Still read-only.
 * Status_CpuPpmV1 word 0 = 2; words 128.. (OP8_CPU_STATUS_WORDS = 136):
 *   128, 129 bit n = PPM notification code n (128: 0..31, 129: 32..63) was seen, any handle,
 *   130 QUERY_FEEDBACK_COUNTERS answered, 131 FEEDBACK_READ answered, 132..134 last FEEDBACK_READ MHz per domain,
 *   135 FEEDBACK_READ refused (counter index not 0, or DOMAIN_STATE low byte 0).
 *
 * 2026-12-15, 1.2.13.0, stage 4b. #52 and #53 (OPPM=1 RAM image): event 55 "Power Engine
 * Plugin", 1805/2419/2842 MHz; PERF_SET_STATE rows follow the load (CPU0 load -> silver row 16, CPU4 -> gold 17,
 * CPU7 -> prime 19). Now the rows reach the clock, still without an EPSS write here: op8gov v3 owns PERF_STATE and the
 * thermal protection, so the row Windows asked for is published to it (inc/Op8CpuDemand.h) on every PERF_SET_STATE
 * and again on every PERF_CHECK_COMPLETE (heartbeat). op8gov v3d uses it below its cap; without fresh packets it keeps
 * its own load estimate. The EPSS pages here stay read-only. Status_CpuPpmV1 word 0 = 3, OP8_CPU_STATUS_WORDS = 140:
 *   136 packets published, 137 ExCreateCallback status (0x103 = not tried), 138 low 32 bits of the last packet,
 *   139 publishes skipped (no callback object, or IRQL above DISPATCH_LEVEL).
 *
 * 2026-12-15, 1.2.14.0, stage 5a. Windows did not know when op8gov's thermal
 * cap holds its rows down: PERF_CONSTRAINTS always answered "top row, no reason" and Windows kept asking for rows above
 * the cap (op8gov Clamped). op8gov v3e publishes its cap (inc/Op8CpuLimit.h, \Callback\Op8In2010CpuLimitV1, PASSIVE,
 * on change and every 2 s). When the answer of a domain changes, its started processors are marked and the PoFx worker
 * is requested; each PEP_DPM_WORK hands one of them to PoFx as PepWorkRequestPowerControl with
 * GUID_PPM_PERF_CONSTRAINT_CHANGE (learn.microsoft.com ppm-power-control-codes: POHANDLE of the processor, no buffers,
 * only after PEP_DPM_DEVICE_STARTED) and asks for the worker again while more is left (QualcommPEP work.c does the
 * same; requests may be coalesced). Windows then asks PERF_CONSTRAINTS, which now answers the cap row's MHz and
 * PERFORMANCE_LIMIT_THERMAL while limited ("out-of-band thermal condition"). Still no hardware write here.
 * Status_CpuPpmV1 word 0 = 4, OP8_CPU_STATUS_WORDS = 156:
 *   140 limit callback status (0x103 = not tried), 141 limit packets taken, 142 malformed packets,
 *   143, 144 last packet low / high 32 bits, 145 changes of any domain's answer,
 *   146 DEVICE_STARTED mask | kernel handle mask << 8 | pending mask << 16 (read at save time),
 *   147 constraint-change requests handed to PoFx, 148 requests dropped (processor not registered / started / no handle)
 *   | worker not available << 16, 149 POWER_CONTROL_COMPLETE for our processors, 150 last completion status,
 *   151 PERF_CONSTRAINTS answered limited (word 12 counts all), 152..154 last answer MHz per domain,
 *   155 ms of the last change. */

#include "Op8CpuDemand.h"                               /* 1.2.13.0 */
#include "Op8CpuLimit.h"                                /* 1.2.14.0 */
#define CPU_DOMAINS 3
#define CPU_ROWS 32
enum { CpuOff = 0, CpuObserve = 1 };
enum { CpuDevNone, CpuDevPrepared, CpuDevRegistered, CpuDevGone };

typedef struct {
    ULONG Index;
    volatile LONG State;
    POHANDLE KernelHandle;                                /* 1.2.14.0: from REGISTER_DEVICE, for the constraint request */
    volatile LONG Started;                                /* 1.2.14.0: PEP_DPM_DEVICE_STARTED seen */
} OP8_CPU_DEV;

static OP8_CPU_DEV g_CpuDev[8];
static volatile ULONG *g_CpuEpss[CPU_DOMAINS];
static ULONG g_CpuRows[CPU_DOMAINS], g_CpuLow[CPU_DOMAINS], g_CpuMhz[CPU_DOMAINS][CPU_ROWS];
static ULONG g_CpuMode;                                   /* written once, before PoFx registration */
static volatile LONG g_CpuRec[OP8_CPU_STATUS_WORDS];
static KSPIN_LOCK g_CpuLock[CPU_DOMAINS];
static ULONG64 g_CpuSince[CPU_DOMAINS];
static ULONG g_CpuWant[CPU_DOMAINS];                      /* row Windows asked for last; CPU_ROWS = none yet */
static ULONG g_CpuResMs[CPU_DOMAINS][CPU_ROWS];
static PCALLBACK_OBJECT g_CpuDemandCb;                    /* 1.2.13.0: \Callback\Op8In2010CpuDemandV1 */
static volatile LONG g_CpuWantValid;                      /* bit d: Windows asked domain d at least once */
/* 1.2.14.0 */
static PCALLBACK_OBJECT g_CpuLimitCb;                     /* \Callback\Op8In2010CpuLimitV1, kept referenced */
static PVOID g_CpuLimitReg;
static volatile LONG64 g_CpuLimitPacket;                  /* last well-formed packet from op8gov; 0 = none (no limit) */
static volatile LONG g_CpuLimitKey[CPU_DOMAINS];          /* answer last announced: row | limited << 8 */
static volatile LONG g_CpuPending;                        /* bit n: CPUn owes Windows a constraint-change request */
/* {29181FA1-4BF3-4c2e-B314-A6D226322B00} GUID_PPM_PERF_CONSTRAINT_CHANGE (pepfx.h); our own copy, compared by value. */
static const GUID g_CpuConstraintChange = { 0x29181fa1, 0x4bf3, 0x4c2e, { 0xb3, 0x14, 0xa6, 0xd2, 0x26, 0x32, 0x2b, 0x00 } };

static ULONG CpuDomain(ULONG cpu) { return cpu < 4 ? 0 : cpu < 7 ? 1 : 2; }
static ULONG CpuMembers(ULONG d) { return d == 0 ? 4 : d == 1 ? 3 : 1; }
static ULONG CpuOffered(ULONG d) { return g_CpuRows[d] - g_CpuLow[d]; }
static ULONG CpuTop(ULONG d) { return g_CpuRows[d] - 1; }
static VOID CpuCount(ULONG w) { InterlockedIncrement(&g_CpuRec[w]); }
static ULONG CpuNowMs(VOID) { return (ULONG)(KeQueryInterruptTime() / 10000); }

/* "\_SB.SYSM.CLUS.CPUn", n = 0..7, exact length; anything else is not a processor of ours. */
static ULONG CpuFromId(PCUNICODE_STRING id)
{
    static const WCHAR prefix[] = L"\\_SB.SYSM.CLUS.CPU";
    const ULONG n = RTL_NUMBER_OF(prefix) - 1;
    ULONG i;
    if (!id || !id->Buffer || id->Length != (n + 1) * sizeof(WCHAR) || id->MaximumLength < id->Length)
        return 8;
    for (i = 0; i < n; i++)
        if (RtlUpcaseUnicodeChar(id->Buffer[i]) != prefix[i])
            return 8;
    return id->Buffer[n] >= L'0' && id->Buffer[n] <= L'7' ? (ULONG)(id->Buffer[n] - L'0') : 8;
}

static OP8_CPU_DEV *CpuFromHandle(PEPHANDLE h)
{
    ULONG i;
    for (i = 0; i < 8; i++)
        if (h == (PEPHANDLE)&g_CpuDev[i])
            return &g_CpuDev[i];
    return NULL;
}

/* Read-only map of the three EPSS pages and their LUTs. 0 = usable; else reason | domain << 8. */
static ULONG CpuReadTable(VOID)
{
    static const ULONG64 base[CPU_DOMAINS] = { 0x18591000, 0x18592000, 0x18593000 };
    ULONG d, i;
    for (d = 0; d < CPU_DOMAINS; d++) {
        PHYSICAL_ADDRESS pa;
        ULONG raw[CPU_ROWS], rows = CPU_ROWS, low;
        pa.QuadPart = (LONGLONG)base[d];
        g_CpuEpss[d] = (volatile ULONG *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READONLY | PAGE_NOCACHE);
        if (!g_CpuEpss[d])
            return 1 | d << 8;
        if (!(READ_REGISTER_ULONG(&g_CpuEpss[d][0]) & 1))
            return 2 | d << 8;
        for (i = 0; i < CPU_ROWS; i++) {
            raw[i] = READ_REGISTER_ULONG(&g_CpuEpss[d][(0x100 >> 2) + i]);
            if (i && raw[i] == raw[i - 1]) { rows = i; break; }
        }
        for (low = 0; low < rows && !(raw[low] >> 30); low++)
            ;
        if (rows < 2 || rows - low < 2)
            return 3 | d << 8;
        for (i = low; i < rows; i++) {
            ULONG khz = (raw[i] & 0xff) * 19200;
            if (!(raw[i] >> 30) || !khz)
                return 4 | d << 8;
            g_CpuMhz[d][i] = (khz + 500) / 1000;
            if (i > low && g_CpuMhz[d][i] <= g_CpuMhz[d][i - 1])
                return 5 | d << 8;
        }
        g_CpuRows[d] = rows;
        g_CpuLow[d] = low;
        g_CpuWant[d] = CPU_ROWS;
        KeInitializeSpinLock(&g_CpuLock[d]);
    }
    return 0;
}

/* 1.2.14.0: ask PoFx for a worker; PEP_DPM_WORK then hands the pending processors over (Op8CpuPpmWork). */
static VOID CpuWake(VOID)
{
    if (!g_Op8Registered || g_Op8KernelMissing || !g_Op8Kernel.Plugin || !g_Op8Kernel.RequestWorker) {
        InterlockedAdd(&g_CpuRec[148], 0x10000);
        return;
    }
    g_Op8Kernel.RequestWorker(g_Op8Kernel.Plugin);
}

/* 1.2.14.0: processors in `mask` owe Windows a constraint change. Only registered and started ones are marked; the
 * worker is requested when the pending set was empty (otherwise a request is already out, and Op8CpuPpmWork asks again
 * while anything is left). */
static VOID CpuMarkPending(ULONG mask)
{
    ULONG cpu, m = 0;
    for (cpu = 0; cpu < 8; cpu++)
        if ((mask >> cpu & 1) && InterlockedCompareExchange(&g_CpuDev[cpu].State, 0, 0) == CpuDevRegistered &&
            InterlockedCompareExchange(&g_CpuDev[cpu].Started, 0, 0) && g_CpuDev[cpu].KernelHandle)
            m |= 1u << cpu;
    if (m && !InterlockedOr(&g_CpuPending, (LONG)m))
        CpuWake();
}

/* 1.2.14.0: answer of domain d under packet p: highest row allowed, and whether it is a limit. */
static ULONG CpuLimitKey(ULONG64 p, ULONG d)
{
    ULONG row = Op8LimitRow(p, d, CpuTop(d));
    if (row < g_CpuLow[d])
        row = g_CpuLow[d];                         /* GuaranteedPerformanceLimit stays within [Lowest, Nominal] */
    return row | (Op8LimitThermal(p, d, CpuTop(d)) ? 0x100u : 0);
}

/* 1.2.14.0: op8gov's cap (inc/Op8CpuLimit.h). Runs in op8gov's governor thread (PASSIVE), any IRQL <= DISPATCH works. */
static CALLBACK_FUNCTION CpuOnLimit;
static VOID CpuOnLimit(PVOID Context, PVOID Stamp, PVOID Packet)
{
    ULONG64 p = (ULONG64)(ULONG_PTR)Packet;
    ULONG d, changed = 0;
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Stamp);
    if (!Op8LimitWellFormed(p)) {
        CpuCount(142);
        return;
    }
    InterlockedExchange64(&g_CpuLimitPacket, (LONG64)p);
    InterlockedExchange(&g_CpuRec[143], (LONG)(ULONG)p);
    InterlockedExchange(&g_CpuRec[144], (LONG)(ULONG)(p >> 32));
    CpuCount(141);
    for (d = 0; d < CPU_DOMAINS; d++) {
        ULONG key = CpuLimitKey(p, d);
        if ((ULONG)InterlockedExchange(&g_CpuLimitKey[d], (LONG)key) != key)
            changed |= d == 0 ? 0x0fu : d == 1 ? 0x70u : 0x80u;
    }
    if (!changed)
        return;
    CpuCount(145);
    InterlockedExchange(&g_CpuRec[155], (LONG)CpuNowMs());
    CpuMarkPending(changed);
}

/* 1.2.14.0: Op8CpuGate, observe mode, table read. Returns the status for word 140. Never unregistered (op8pep stays). */
static NTSTATUS CpuLimitListen(VOID)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    NTSTATUS st;
    ULONG d;
    for (d = 0; d < CPU_DOMAINS; d++)
        g_CpuLimitKey[d] = (LONG)CpuLimitKey(0, d);  /* no packet = top row, no reason: what Windows was told at start */
    RtlInitUnicodeString(&name, OP8_LIMIT_NAME);
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE | OBJ_PERMANENT, NULL, NULL);
    st = ExCreateCallback(&g_CpuLimitCb, &oa, TRUE, TRUE);
    if (st != STATUS_SUCCESS) {
        g_CpuLimitCb = NULL;
        return st;
    }
    g_CpuLimitReg = ExRegisterCallback(g_CpuLimitCb, CpuOnLimit, NULL);
    return g_CpuLimitReg ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}

/* PrepareHardware, PASSIVE, before Op8RegisterPlugin. */
VOID Op8CpuGate(WDFDEVICE Device)
{
    PUCHAR out;
    ULONG got = 0, count = 0, value = MAXULONG, table = MAXULONG, d;
    OP8_ARGS it;
    const ACPI_METHOD_ARGUMENT UNALIGNED *a;
    NTSTATUS st;
    g_CpuMode = CpuOff;
    out = ExAllocatePool2(POOL_FLAG_NON_PAGED, 256, OP8PEP_TAG);
    if (!out) {
        st = STATUS_INSUFFICIENT_RESOURCES;
        goto done;
    }
    st = Op8AcpiEvaluate(Device, 'MPPO', out, 256, &got);            /* "OPPM" */
    if (st == STATUS_SUCCESS)
        st = got <= 256 ? Op8ArgsBegin(out, got, &it, &count) : STATUS_INVALID_BUFFER_SIZE;
    if (st == STATUS_SUCCESS) {
        a = Op8ArgsNext(&it);
        if (count == 1 && a && it.Cur == it.End && a->Type == ACPI_METHOD_ARGUMENT_INTEGER &&
            (a->DataLength == sizeof(ULONG) || a->DataLength == sizeof(ULONG64))) {
            value = 0;
            RtlCopyMemory(&value, (const VOID *)a->Data, sizeof(ULONG));
        } else
            st = STATUS_OBJECT_TYPE_MISMATCH;
    }
    ExFreePoolWithTag(out, OP8PEP_TAG);
    if (st == STATUS_SUCCESS && value == CpuObserve && g_Op8Features.AcceptDevices) {
        table = CpuReadTable();
        if (!table)
            g_CpuMode = CpuObserve;
    }
done:
    g_CpuRec[137] = STATUS_PENDING;                        /* 1.2.13.0: callback not tried */
    if (g_CpuMode == CpuObserve) {
        UNICODE_STRING name;
        OBJECT_ATTRIBUTES oa;
        RtlInitUnicodeString(&name, OP8_DEMAND_NAME);
        InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE | OBJ_PERMANENT, NULL, NULL);
        g_CpuRec[137] = (LONG)ExCreateCallback(&g_CpuDemandCb, &oa, TRUE, TRUE);   /* kept referenced: never unloads */
        if (g_CpuRec[137] != STATUS_SUCCESS)
            g_CpuDemandCb = NULL;
        g_CpuRec[140] = (LONG)CpuLimitListen();           /* 1.2.14.0 */
    } else
        g_CpuRec[140] = STATUS_PENDING;
    g_CpuRec[0] = 4;                                      /* 1.2.13.0: words 128..139, 1.2.14.0: ..155 */
    g_CpuRec[1] = (LONG)g_CpuMode;
    g_CpuRec[2] = (LONG)st;
    g_CpuRec[3] = (LONG)value;
    g_CpuRec[4] = (LONG)table;
    for (d = 0; d < CPU_DOMAINS; d++) {
        g_CpuRec[5] |= (LONG)(g_CpuRows[d] << (8 * d));
        g_CpuRec[6] |= (LONG)(g_CpuLow[d] << (8 * d));
    }
    Op8Log(OP8EV_CPU_PPM, st, ((ULONG64)value << 32) | table, g_CpuMode);
}

ULONG Op8CpuPpmMode(VOID) { return g_CpuMode; }

/* Processor DPM notifications. TRUE = it was ours, *Result is the answer; FALSE = the caller handles it. */
BOOLEAN Op8CpuPpmDpm(ULONG Notification, PVOID Data, BOOLEAN *Result)
{
    ULONG cpu;
    OP8_CPU_DEV *c;
    if (g_CpuMode == CpuOff || !Data)
        return FALSE;
    *Result = FALSE;
    switch (Notification) {
    case PEP_DPM_PREPARE_DEVICE: {
        PPEP_PREPARE_DEVICE p = Data;
        LONG old;
        if ((cpu = CpuFromId(p->DeviceId)) >= 8)
            return FALSE;
        InterlockedOr(&g_CpuRec[7], (LONG)(1u << cpu));
        old = InterlockedCompareExchange(&g_CpuDev[cpu].State, CpuDevPrepared, CpuDevNone);
        if (old == CpuDevGone)
            old = InterlockedCompareExchange(&g_CpuDev[cpu].State, CpuDevPrepared, CpuDevGone);
        p->DeviceAccepted = old == CpuDevNone || old == CpuDevGone;
        if (p->DeviceAccepted) {
            g_CpuDev[cpu].Index = cpu;
            InterlockedOr(&g_CpuRec[7], (LONG)(1u << (8 + cpu)));
        }
        *Result = TRUE;
        return TRUE;
    }
    case PEP_DPM_ABANDON_DEVICE: {
        PPEP_ABANDON_DEVICE p = Data;
        if ((cpu = CpuFromId(p->DeviceId)) >= 8)
            return FALSE;
        p->DeviceAccepted = InterlockedCompareExchange(&g_CpuDev[cpu].State, CpuDevNone, CpuDevPrepared) == CpuDevPrepared;
        *Result = TRUE;
        return TRUE;
    }
    case PEP_DPM_REGISTER_DEVICE: {
        PPEP_REGISTER_DEVICE_V2 r = Data;
        if ((cpu = CpuFromId(r->DeviceId)) >= 8)
            return FALSE;
        r->DeviceAccepted = PepDeviceNotAccepted;
        r->DeviceHandle = NULL;
        *Result = TRUE;
        /* FxPPM registers one F0-only component (stage-1 rundown: comps=1, F0of1). */
        if (!r->KernelHandle || !r->Register || r->Register->ComponentCount > 1)
            return TRUE;
        if (r->Register->ComponentCount) {
            PPEP_COMPONENT_V2 k = r->Register->Components[0];
            if (!k || k->Flags || k->DeepestWakeableIdleState || k->IdleStateCount != 1 || !k->IdleStates)
                return TRUE;
        }
        if (InterlockedCompareExchange(&g_CpuDev[cpu].State, 0, 0) == CpuDevPrepared) {
            g_CpuDev[cpu].KernelHandle = r->KernelHandle;     /* 1.2.14.0: before the state says Registered */
            InterlockedExchange(&g_CpuDev[cpu].Started, 0);
        }
        if (InterlockedCompareExchange(&g_CpuDev[cpu].State, CpuDevRegistered, CpuDevPrepared) == CpuDevPrepared) {
            r->DeviceHandle = (PEPHANDLE)&g_CpuDev[cpu];
            r->DeviceAccepted = PepDeviceAccepted;
            InterlockedOr(&g_CpuRec[7], (LONG)(1u << (16 + cpu)));
        }
        return TRUE;
    }
    case PEP_DPM_UNREGISTER_DEVICE:
        if (!(c = CpuFromHandle(((PPEP_UNREGISTER_DEVICE)Data)->DeviceHandle)))
            return FALSE;
        InterlockedExchange(&c->State, CpuDevGone);
        InterlockedExchange(&c->Started, 0);                 /* 1.2.14.0 */
        InterlockedAnd(&g_CpuPending, ~(LONG)(1u << c->Index));
        InterlockedOr(&g_CpuRec[7], (LONG)(1u << (24 + c->Index)));
        *Result = TRUE;
        return TRUE;
    case PEP_DPM_DEVICE_STARTED: {
        /* 1.2.14.0: from now on a constraint change may be sent for it. A limit already in force is announced. */
        ULONG d;
        if (!(c = CpuFromHandle(((PPEP_DEVICE_STARTED)Data)->DeviceHandle)))
            return FALSE;
        InterlockedExchange(&c->Started, 1);
        d = CpuDomain(c->Index);
        if ((ULONG)InterlockedCompareExchange(&g_CpuLimitKey[d], 0, 0) != CpuLimitKey(0, d))
            CpuMarkPending(1u << c->Index);
        *Result = TRUE;
        return TRUE;
    }
    case PEP_DPM_POWER_CONTROL_COMPLETE: {
        /* 1.2.14.0: PoFx finished one of our constraint-change requests. */
        PPEP_POWER_CONTROL_COMPLETE p = Data;
        if (!(c = CpuFromHandle(p->DeviceHandle)))
            return FALSE;
        CpuCount(149);
        InterlockedExchange(&g_CpuRec[150], (LONG)p->Status);
        *Result = TRUE;
        return TRUE;
    }
    case PEP_DPM_DEVICE_POWER_STATE: case PEP_DPM_POWER_CONTROL_REQUEST:
    case PEP_DPM_NOTIFY_COMPONENT_IDLE_STATE: case PEP_DPM_DEVICE_IDLE_CONSTRAINTS:
    case PEP_DPM_COMPONENT_IDLE_CONSTRAINTS: case PEP_DPM_QUERY_COMPONENT_PERF_CAPABILTIES:
    case PEP_DPM_QUERY_COMPONENT_PERF_SET: case PEP_DPM_QUERY_COMPONENT_PERF_SET_NAME:
    case PEP_DPM_QUERY_COMPONENT_PERF_STATES: case PEP_DPM_REGISTER_COMPONENT_PERF_STATES:
    case PEP_DPM_REQUEST_COMPONENT_PERF_STATE: case PEP_DPM_QUERY_CURRENT_COMPONENT_PERF_STATE:
    case PEP_DPM_QUERY_DEBUGGER_TRANSITION_REQUIREMENTS:
        /* These start with the PEPHANDLE we returned: not implemented for processors (QualcommPEP cpu_device.c). */
        return CpuFromHandle(*(PEPHANDLE *)Data) != NULL;
    case PEP_DPM_REGISTER_CRASHDUMP_DEVICE:
        return CpuFromHandle(((PPEP_REGISTER_CRASHDUMP_DEVICE)Data)->DeviceHandle) != NULL;
    default:
        return FALSE;
    }
}

/* 1.2.14.0: PEP_DPM_WORK, PASSIVE, before the idle queue (PEP_DState_Mgmt.c). Takes one pending processor and hands
 * PoFx its constraint change. TRUE = WorkInformation filled (NeedWork TRUE), *More = processors still pending; FALSE =
 * nothing of ours, the caller serves its own queue with this notification. */
BOOLEAN Op8CpuPpmWork(PPEP_WORK Work, BOOLEAN *More)
{
    LONG old, left, bit;
    ULONG cpu;
    OP8_CPU_DEV *c;
    POHANDLE h;
    *More = FALSE;
    if (g_CpuMode == CpuOff || !Work || !Work->WorkInformation || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return FALSE;
    for (;;) {
        old = InterlockedCompareExchange(&g_CpuPending, 0, 0);
        if (!old)
            return FALSE;
        bit = old & -old;
        left = old & ~bit;
        if (InterlockedCompareExchange(&g_CpuPending, left, old) == old)
            break;
    }
    for (cpu = 0; !((ULONG)bit >> cpu & 1); cpu++)
        ;
    c = &g_CpuDev[cpu];
    h = c->KernelHandle;
    *More = left != 0;
    if (InterlockedCompareExchange(&c->State, 0, 0) != CpuDevRegistered || !InterlockedCompareExchange(&c->Started, 0, 0) || !h) {
        CpuCount(148);
        return FALSE;
    }
    RtlZeroMemory(Work->WorkInformation, sizeof(*Work->WorkInformation));
    Work->WorkInformation->WorkType = PepWorkRequestPowerControl;
    Work->WorkInformation->PowerControl.DeviceHandle = h;
    Work->WorkInformation->PowerControl.PowerControlCode = &g_CpuConstraintChange;
    Work->WorkInformation->PowerControl.RequestContext = (PVOID)c;
    Work->NeedWork = TRUE;
    CpuCount(147);
    return TRUE;
}

/* 1.2.13.0: the rows Windows wants now, to op8gov (inc/Op8CpuDemand.h). Any IRQL; publishes only at <= DISPATCH_LEVEL.
 * The receiver stores two 64-bit words; no lock of ours is held. */
static VOID CpuPublish(VOID)
{
    unsigned row[CPU_DOMAINS];                     /* Op8CpuDemand.h is plain C (unsigned), ULONG is unsigned long here */
    ULONG valid = (ULONG)InterlockedCompareExchange(&g_CpuWantValid, 0, 0), d;
    ULONG64 packet;
    if (!g_CpuDemandCb || !valid || KeGetCurrentIrql() > DISPATCH_LEVEL) {
        CpuCount(139);
        return;
    }
    for (d = 0; d < CPU_DOMAINS; d++)
        row[d] = (unsigned)*(volatile ULONG *)&g_CpuWant[d];
    packet = Op8PackDemand(valid, row);
    ExNotifyCallback(g_CpuDemandCb, (PVOID)(ULONG_PTR)KeQueryInterruptTime(), (PVOID)(ULONG_PTR)packet);
    InterlockedExchange(&g_CpuRec[138], (LONG)(ULONG)packet);
    CpuCount(136);
}

/* Windows asked domain d for hardware row `row` (CPU_ROWS = outside the offered range). DISPATCH_LEVEL. */
static VOID CpuRecordWant(ULONG d, ULONG row, ULONG minState, ULONG maxState)
{
    ULONG64 now = KeQueryInterruptTime();
    ULONG aff1 = (ULONG)((__builtin_arm_rsr64("mpidr_el1") >> 8) & 0xff);
    KIRQL irql;
    CpuCount(20 + d);
    if (aff1 >= 8 || CpuDomain(aff1) != d)
        InterlockedAdd(&g_CpuRec[29], 1);
    if (row >= CPU_ROWS) {
        InterlockedAdd(&g_CpuRec[29], 0x10000);
        return;
    }
    KeAcquireSpinLock(&g_CpuLock[d], &irql);
    if (g_CpuWant[d] < CPU_ROWS) {
        ULONG64 ms = (now - g_CpuSince[d]) / 10000;
        g_CpuResMs[d][g_CpuWant[d]] += (ULONG)ms;
        g_CpuSince[d] += ms * 10000;               /* keep the remainder for the next interval */
    } else
        g_CpuSince[d] = now;
    g_CpuWant[d] = row;
    KeReleaseSpinLock(&g_CpuLock[d], irql);
    InterlockedOr(&g_CpuWantValid, (LONG)(1u << d));
    InterlockedExchange(&g_CpuRec[23 + d], (LONG)(row | (minState & 0xff) << 8 | (maxState & 0xff) << 16 | aff1 << 24));
    InterlockedExchange(&g_CpuRec[26 + d], (LONG)READ_REGISTER_ULONG(&g_CpuEpss[d][0x320 >> 2]));
    InterlockedExchange(&g_CpuRec[31], (LONG)(now / 10000));
    CpuPublish();                                  /* 1.2.13.0 */
}

/* Discrete state index (0 = fastest) -> hardware row; CPU_ROWS when out of range. */
static ULONG CpuStateRow(ULONG d, ULONG state)
{
    return state < CpuOffered(d) ? CpuTop(d) - state : CPU_ROWS;
}

static PEPCALLBACKNOTIFYPPM Op8CpuPpmNotify;
static BOOLEAN Op8CpuPpmNotify(PEPHANDLE Handle, ULONG Notification, PVOID Data)
{
    OP8_CPU_DEV *c = CpuFromHandle(Handle);
    ULONG d;
    InterlockedCompareExchange(&g_CpuRec[30], (LONG)CpuNowMs(), 0);
    if (Notification < 64)
        InterlockedOr(&g_CpuRec[128 + (Notification >> 5)], (LONG)(1u << (Notification & 31)));
    switch (Notification) {
    case PEP_NOTIFY_PPM_QUERY_VETO_REASONS:
        if (!Data)
            return FALSE;
        ((PPEP_PPM_QUERY_VETO_REASONS)Data)->VetoReasonCount = 0;
        CpuCount(19);
        return TRUE;
    case PEP_NOTIFY_PPM_ENTER_SYSTEM_STATE: case PEP_NOTIFY_PPM_RESUME_FROM_SYSTEM_STATE:
        CpuCount(19);
        return TRUE;
    case PEP_NOTIFY_PPM_LPI_SUPPORTED: case PEP_NOTIFY_PPM_LPI_PROCESSOR_STATES:
    case PEP_NOTIFY_PPM_LPI_COORDINATED_STATES: case PEP_NOTIFY_PPM_LPI_PRE_EXECUTE: case PEP_NOTIFY_PPM_LPI_COMPLETE:
        CpuCount(16);
        return FALSE;
    case PEP_NOTIFY_PPM_PERF_CHECK_COMPLETE:
        CpuCount(13);
        if (g_CpuMode == CpuObserve)
            CpuPublish();                          /* 1.2.13.0: heartbeat for op8gov */
        return TRUE;
    case PEP_NOTIFY_PPM_QUERY_DOMAIN_INFO: {
        PPEP_PPM_QUERY_DOMAIN_INFO q = Data;
        ULONG id;
        if (!q || (id = q->DomainId) < 1 || id > CPU_DOMAINS)
            break;
        RtlZeroMemory(q, sizeof(*q));
        q->DomainId = id;
        q->CoordinationType = PROCESSOR_DOMAIN_COORDINATION_SW_ANY;
        q->WorstCaseTransitionLatency = 1000;      /* 100 us, 100 ns units */
        q->WorstCaseTransitionOverhead = 10;       /* one register write */
        CpuCount(11);
        return TRUE;
    }
    default:
        break;
    }
    if (!c || !Data || InterlockedCompareExchange(&c->State, 0, 0) != CpuDevRegistered) {
        CpuCount(17);
        InterlockedExchange(&g_CpuRec[18], (LONG)(Notification | (c ? 0x10000 : 0)));
        return FALSE;
    }
    d = CpuDomain(c->Index);
    switch (Notification) {
    case PEP_NOTIFY_PPM_QUERY_CAPABILITIES: {
        PPEP_PPM_QUERY_CAPABILITIES q = Data;
        RtlZeroMemory(q, sizeof(*q));
        q->FeedbackCounterCount = 1;                     /* 1.2.12.0: QUERY_FEEDBACK_COUNTERS / FEEDBACK_READ below */
        q->PerformanceStatesSupported = TRUE;
        q->DiscretePerformanceStateCount = (UCHAR)CpuOffered(d);
        CpuCount(8);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_FEEDBACK_COUNTERS: {
        PPEP_PPM_QUERY_FEEDBACK_COUNTERS q = Data;
        if (q->Count != 1)
            break;
        RtlZeroMemory(&q->Counters[0], sizeof(q->Counters[0]));
        q->Counters[0].Type = PROCESSOR_FEEDBACK_TYPE_INSTANTANEOUS;
        q->Counters[0].Counter = PROCESSOR_FEEDBACK_COUNTER_FREQUENCY;
        q->Counters[0].NominalRate = g_CpuMhz[d][CpuTop(d)];   /* = NominalPerformance (MHz) */
        CpuCount(130);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_FEEDBACK_READ: {
        /* May come with interrupts disabled: one MMIO read, no lock. */
        PPEP_PPM_FEEDBACK_READ r = Data;
        ULONG l = r->CounterIndex ? 0 : READ_REGISTER_ULONG(&g_CpuEpss[d][0x20 >> 2]) & 0xff;
        if (!l) {
            CpuCount(135);
            return FALSE;
        }
        r->InstantaneousValue = (l * 19200 + 500) / 1000;
        InterlockedExchange(&g_CpuRec[132 + d], (LONG)r->InstantaneousValue);
        CpuCount(131);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_PERF_CAPABILITIES: {
        PPEP_PPM_QUERY_PERF_CAPABILITIES q = Data;
        q->HighestPerformance = g_CpuMhz[d][CpuTop(d)];
        q->NominalPerformance = q->HighestPerformance;
        q->LowestNonlinearPerformance = g_CpuMhz[d][g_CpuLow[d]];
        q->LowestPerformance = q->LowestNonlinearPerformance;
        q->DomainId = d + 1;
        q->DomainMembers = CpuMembers(d);
        CpuCount(9);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_DISCRETE_PERF_STATES: {
        PPEP_PPM_QUERY_DISCRETE_PERF_STATES q = Data;
        ULONG i;
        if (!q->States || q->Count != CpuOffered(d))
            break;
        for (i = 0; i < q->Count; i++) {
            RtlZeroMemory(&q->States[i], sizeof(q->States[i]));
            q->States[i].Performance = g_CpuMhz[d][CpuTop(d) - i];
            q->States[i].Frequency = q->States[i].Performance;
        }
        CpuCount(10);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_PERF_SET_STATE: {
        PPEP_PPM_PERF_SET_STATE r = Data;
        if (r->DesiredPerformanceState == PEP_SET_STATE_AUTONOMOUS_MODE)
            break;
        CpuRecordWant(d, CpuStateRow(d, r->DesiredPerformanceState), r->MinimumPerformanceState,
                      r->MaximumPerformanceState);
        return TRUE;                               /* no EPSS write here; op8gov applies it (CpuPublish) */
    }
    case PEP_NOTIFY_PPM_PERF_SET: {
        PPEP_PPM_PERF_SET r = Data;
        ULONG row;
        for (row = g_CpuLow[d]; row < CpuTop(d) && g_CpuMhz[d][row] < r->DesiredPerformance; row++)
            ;
        CpuCount(14);
        CpuRecordWant(d, row, 0xff, 0xff);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_PERF_CONSTRAINTS: {
        /* 1.2.14.0: op8gov's cap (Op8CpuLimit.h); no packet = top row, no reason (as before). */
        PPEP_PPM_PERF_CONSTRAINTS q = Data;
        ULONG key = CpuLimitKey((ULONG64)InterlockedCompareExchange64(&g_CpuLimitPacket, 0, 0), d);
        q->GuaranteedPerformanceLimit = g_CpuMhz[d][key & 0xff];
        q->LimitReasons = key & 0x100 ? PERFORMANCE_LIMIT_THERMAL : 0;
        InterlockedExchange(&g_CpuRec[152 + d], (LONG)q->GuaranteedPerformanceLimit);
        if (q->LimitReasons)
            CpuCount(151);
        CpuCount(12);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_PERF_EPP_SUPPORT:
        ((PPEP_PPM_QUERY_PERF_EPP_SUPPORT)Data)->EnergyPerformancePreferenceSupported = FALSE;
        CpuCount(15);
        return TRUE;
    case PEP_NOTIFY_PPM_QUERY_AUTONOMOUS_SUPPORT:
        ((PPEP_PPM_QUERY_PERF_AUTONOMOUS_SUPPORT)Data)->AutonomousCapability = PROCESSOR_AUTONOMOUS_CAPABILITY_UNSUPPORTED;
        CpuCount(15);
        return TRUE;
    default:
        break;
    }
    CpuCount(17);
    InterlockedExchange(&g_CpuRec[18], (LONG)(Notification | 0x10000));
    return FALSE;
}

/* Status_CpuPpmV1 (PASSIVE, Op8SaveStatus). */
VOID Op8CpuPpmStatus(ULONG *Out)
{
    ULONG d, i;
    ULONG64 now = KeQueryInterruptTime();
    for (i = 0; i < 32; i++)
        Out[i] = (ULONG)InterlockedCompareExchange(&g_CpuRec[i], 0, 0);
    for (i = 32 + CPU_DOMAINS * CPU_ROWS; i < OP8_CPU_STATUS_WORDS; i++)    /* 1.2.12.0: 128..135, 1.2.13.0: ..139 */
        Out[i] = (ULONG)InterlockedCompareExchange(&g_CpuRec[i], 0, 0);
    Out[146] = (ULONG)InterlockedCompareExchange(&g_CpuPending, 0, 0) << 16;    /* 1.2.14.0 */
    for (i = 0; i < 8; i++)
        Out[146] |= (InterlockedCompareExchange(&g_CpuDev[i].Started, 0, 0) ? 1u << i : 0) |
                    (g_CpuDev[i].KernelHandle ? 0x100u << i : 0);
    for (d = 0; d < CPU_DOMAINS; d++) {
        KIRQL irql;
        if (g_CpuMode == CpuOff) {
            RtlZeroMemory(&Out[32 + CPU_ROWS * d], CPU_ROWS * sizeof(ULONG));
            continue;
        }
        KeAcquireSpinLock(&g_CpuLock[d], &irql);
        for (i = 0; i < CPU_ROWS; i++)
            Out[32 + CPU_ROWS * d + i] = g_CpuResMs[d][i];
        if (g_CpuWant[d] < CPU_ROWS)
            Out[32 + CPU_ROWS * d + g_CpuWant[d]] += (ULONG)((now - g_CpuSince[d]) / 10000);
        KeReleaseSpinLock(&g_CpuLock[d], irql);
    }
}
