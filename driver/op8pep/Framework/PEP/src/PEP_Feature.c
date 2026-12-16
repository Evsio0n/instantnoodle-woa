/*
 * PEP_Feature.c — Parameters registry (qcpep: sub_1400DD970(feature id, ...), 116 parameters in
 * project notes). op8pep keeps its own, much shorter list under
 * HKLM\SYSTEM\CurrentControlSet\Services\op8pep\Parameters:
 *   AcceptDevices  DWORD  0 (default) = decline every device; later stages accept STND devices
 *                  (stage 1 value; the INF writes 0 and stage 2 no longer reads it)
 *   OwnDevices     DWORD  stage 2 (12-11): 1 (default, value absent) = allowed; op8pep owns GPU0/MMU0/MMU1 only if also
 *                  PEP8.OP8A = 1; 0 = never (a way to fall back to stage 1 without a new image)
 *   EvaluateStnd   DWORD  1 (default) = read PEP0.STND and its methods (read only)
 * Status values the driver writes back (its own key only, read by the phone scripts):
 *   Status_Registered, Status_StndListed, Status_StndEvaluated, Status_StndDevices, Status_DpmPrepare,
 *   Status_DpmRegister, Status_DpmOther, Status_Stnd (REG_BINARY, OP8_STND), Status_Log (REG_BINARY, OP8LOG)
 *   stage 2: Status_AcceptDevices, Status_DpmPrepareAccepted, Status_DpmRegisterAccepted, Status_Own (REG_BINARY,
 *   OP8_OWNED[OP8_OWN_DEVICES]), Status_Ids (REG_BINARY, OP8_IDS)
 *   run 10: Status_SmmuProbe (REG_BINARY, OP8_SMMU_PROBES: MMU0/MMU1 interface list and open, as qcdx does it)
 */
#include "../../../inc/op8pep.h"

OP8PEP_FEATURES g_Op8Features = { 0, 1, 1 };
static ULONG g_Op8AcceptRegistry = 1;   /* stage 2: registry permission; the ACPI gate decides (Op8ApplyAcpiGate) */

static ULONG ReadDword(WDFKEY Key, PCWSTR Name, ULONG Default)
{
    UNICODE_STRING n;
    ULONG v = Default;
    RtlInitUnicodeString(&n, Name);
    if (!NT_SUCCESS(WdfRegistryQueryULong(Key, &n, &v)))
        v = Default;
    return v;
}

VOID Op8ReadFeatures(WDFDRIVER Driver)
{
    WDFKEY key;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    g_Op8AcceptRegistry = ReadDword(key, L"OwnDevices", 1);
    g_Op8Features.EvaluateStnd = ReadDword(key, L"EvaluateStnd", 1);
    g_Op8Features.GmuPrepare = ReadDword(key, L"GmuPrepare", 1);   /* 2026-12-15: stage 3 (PEP_GmuPrepare.inc) */
    WdfRegistryClose(key);
    /* Stage 1 has no device handling: force decline whatever the registry says. */
    /* Stage 2: still 0 here; Op8ApplyAcpiGate (PrepareHardware, before the PoFx registration) raises it to 1 only when
     * the registry allows it and PEP8.OP8A = 1 (images that hide PEP0, so qcpep is not running). */
    g_Op8Features.AcceptDevices = 0;
    Op8Log(OP8EV_FEATURE, STATUS_SUCCESS, g_Op8AcceptRegistry, g_Op8Features.EvaluateStnd);
}

/* Stage 2 gate. PEP8.OP8A is Zero in PepExtra.asl and One only in images built with --pep-hid (PEP0 hidden); a missing
 * object (an older image) or any evaluation error keeps AcceptDevices at 0, i.e. stage 1 behaviour. */
#if defined(OP8_ADMISSION_ONLY)
static ULONG GateStatus=STATUS_NOT_SUPPORTED;
static ULONG64 GateValue=~0ULL;
#endif
VOID Op8ApplyAcpiGate(WDFDEVICE Device)
{
    UCHAR *out;
    ULONG got = 0, count = 0;
    ULONG64 op8a = ~0ULL;
    OP8_ARGS it;
    const ACPI_METHOD_ARGUMENT UNALIGNED *a;
    NTSTATUS st;
#if defined(OP8_DAILY_NO_GATE)
    NTSTATUS evalSt;
    ULONG daily = 0;
#endif

    /* 2026-12-13: Never carry enablement
     * across a failed allocation, malformed reply, or a second prepare. */
    g_Op8Features.AcceptDevices = 0;
    out = ExAllocatePool2(POOL_FLAG_NON_PAGED, 256, OP8PEP_TAG);
    if (!out) {
        Op8Log(OP8EV_GATE, STATUS_INSUFFICIENT_RESOURCES, op8a, g_Op8AcceptRegistry);
        return;
    }
    st = Op8AcpiEvaluate(Device, 'A8PO', out, 256, &got);       /* "OP8A" */
#if defined(OP8_DAILY_NO_GATE)
    evalSt = st;
#endif
    if (st==STATUS_SUCCESS)
        st = got<=256 ? Op8ArgsBegin(out, got, &it, &count) : STATUS_INVALID_BUFFER_SIZE;
    if (st==STATUS_SUCCESS) {
        a = Op8ArgsNext(&it);
        if (count==1 && a && it.Cur==it.End && it.End==out+got &&
            a->Type==ACPI_METHOD_ARGUMENT_INTEGER &&
            (a->DataLength==sizeof(ULONG) || a->DataLength==sizeof(op8a))){
            op8a=0;
            RtlCopyMemory(&op8a,(const VOID *)a->Data,a->DataLength);
        }else st=STATUS_OBJECT_TYPE_MISMATCH;
    }
    ExFreePoolWithTag(out, OP8PEP_TAG);
#if defined(OP8_DAILY_NO_GATE)
    /* 2026-12-15: The daily image boot_a 619ac38c has no OP8A object (only
     * the RAM test image 8320534c adds it, SSDT OP8DESK0), and this native QCOM2519 build fails PrepareHardware
     * without acceptance, which leaves QCOM2519 with no PEP at all (the 12-13 daily failure). Daily rule: when the
     * evaluation itself fails (object absent), accept; the op8pep service binding on QCOM2519 is the opt-in. A
     * well-formed OP8A other than 1 still declines (firmware keeps an off switch); a malformed reply still declines.
     * Log: Status = the real evaluation status, A = the value used, B = registry OwnDevices | 0x100 when defaulted. */
    if (evalSt != STATUS_SUCCESS) { op8a = 1; daily = 1; st = STATUS_SUCCESS; }
#endif
    g_Op8Features.AcceptDevices = (st==STATUS_SUCCESS && op8a == 1 && g_Op8AcceptRegistry==1) ? 1 : 0;
#if defined(OP8_ADMISSION_ONLY)
    GateStatus=(ULONG)st;GateValue=op8a;g_Op8Features.AcceptDevices=0;
#endif
#if defined(OP8_DAILY_NO_GATE)
    Op8Log(OP8EV_GATE, daily ? evalSt : st, op8a, g_Op8AcceptRegistry | (daily << 8));
#else
    Op8Log(OP8EV_GATE, st, op8a, g_Op8AcceptRegistry);
#endif
}

#if !defined(OP8_ADMISSION_ONLY)
static VOID PutDword(WDFKEY Key, PCWSTR Name, ULONG Value)
{
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, Name);
    (VOID)WdfRegistryAssignULong(Key, &n, Value);
}

#endif
static VOID PutBinary(WDFKEY Key, PCWSTR Name, const VOID *Data, ULONG Bytes)
{
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, Name);
    (VOID)WdfRegistryAssignValue(Key, &n, REG_BINARY, Bytes, (PVOID)Data);
}
#ifdef OP8_SLEEP_STATS
/* 2026-12-15: Stage 6a: AOSS sleep statistics, read only. */
#include "PEP_SleepStats.inc"
#endif

#if defined(OP8_ADMISSION_ONLY)
/* 2026-12-13: Isolated, pointer-free receipt. */
static volatile LONG AdmissionSequence;
#ifdef OP8_MMU1_READONLY
extern VOID Op8Mmu1Read(ULONG *v,BOOLEAN gateZero);
#endif
static VOID Op8SaveAdmission(WDFKEY key)
{
    struct {
        ULONG magic,version,series,sequence;
        ULONG64 stamp;
        ULONG registered,missing,accept,permission,gateStatus,schema,listed,evaluated,devices;
        ULONG prepare,reg,acceptedPrep,acceptedReg,live,probes,mmu0,mmu1,reserved;
        ULONG64 op8a;
        OP8_POWER_REPORT power;
        Op8ThermalRecord thermal;
#ifdef OP8_MMU1_READONLY
        ULONG clock[16];
#endif
    } r={0};
#ifdef OP8_MMU1_READONLY
    _Static_assert(sizeof(r)==264,"MMU1 receipt length");
#else
    _Static_assert(sizeof(r)==200,"receipt length");
#endif
    r.magic=0x3841504f;r.version=1;r.series=OP8_ADMISSION_ONLY;
    r.sequence=(ULONG)InterlockedIncrement(&AdmissionSequence);r.stamp=KeQueryInterruptTime();
    r.registered=(ULONG)g_Op8Registered;r.missing=(ULONG)g_Op8KernelMissing;
    r.accept=g_Op8Features.AcceptDevices;r.permission=g_Op8AcceptRegistry;
    r.gateStatus=GateStatus;r.op8a=GateValue;r.schema=(ULONG)g_Op8GpuSchema;
    r.listed=g_Op8Stnd.Listed;r.evaluated=g_Op8Stnd.Evaluated;r.devices=g_Op8Stnd.Devices;
    r.prepare=(ULONG)g_Op8Dpm.Prepare;r.reg=(ULONG)g_Op8Dpm.Register;
    r.acceptedPrep=(ULONG)g_Op8Dpm.PrepareAccepted;r.acceptedReg=(ULONG)g_Op8Dpm.RegisterAccepted;
    r.live=(ULONG)(Op8DemandSnapshot()>>28)&7u;
    r.probes=(ULONG)g_Op8Smmu.Count;
    if(r.probes && r.probes<=OP8_SMMU_MAX){
        r.mmu0=g_Op8Smmu.Probe[r.probes-1].Links[0];
        r.mmu1=g_Op8Smmu.Probe[r.probes-1].Links[1];
    }
    Op8PowerSnapshot(&r.thermal,&r.power);
#ifdef OP8_MMU1_READONLY
    Op8Mmu1Read(r.clock,GateStatus==STATUS_SUCCESS && !GateValue);
#ifdef OP8_CX_READONLY
    PutBinary(key,L"Status_Cx_2335C1",&r,sizeof(r));
#else
    PutBinary(key,L"Status_Mmu1_2329B1",&r,sizeof(r));
#endif
#else
    PutBinary(key,L"Status_Admit_2318A1",&r,sizeof(r));
#endif
}
#endif
#if !defined(OP8_ADMISSION_ONLY)
/* 2026-12-14: The resolved record
 * represents a requested plan, never applied votes. An incomplete input
 * retains its raw demand and veto but has no consumable reference counts. */
typedef struct {
    ULONG version,bytes;
    ULONG64 demand;
    ULONG veto,valid;
    Op8Plan plan;
} OP8_RESOLVED_PLAN;
typedef struct {
    ULONG version,bytes;
    ULONG64 demand;
    ULONG veto,valid;
    Op8VoteSources masks;
} OP8_SOURCE_REPORT;
C_ASSERT(sizeof(OP8_SOURCE_REPORT)==120);
__declspec(noinline) VOID Op8BuildSourcesRecord(OP8_SOURCE_REPORT *out,ULONG64 word,ULONG veto)
{
    Op8Demand demand=Op8DescribeDemand(word);
    Op8Plan plan;
    out->version=1;
    out->bytes=sizeof(*out);
    out->demand=word;
    out->veto=veto;
    out->valid=(ULONG)Op8ResolveDemand(word,&plan);
    out->masks=Op8SourcesFor(out->valid?demand.clients:0);
}
C_ASSERT(sizeof(OP8_RESOLVED_PLAN)==72);
__declspec(noinline) VOID Op8BuildPlanRecord(OP8_RESOLVED_PLAN *out,ULONG64 word,ULONG veto)
{
    out->version=2;
    out->bytes=sizeof(*out);
    out->demand=word;
    out->veto=veto;
    out->plan=(Op8Plan){{0}};
    out->valid=(ULONG)Op8ResolveDemand(word,&out->plan);
}
#endif
#ifdef OP8_DISPLAY_CAPTURE
VOID Op8ReadDisplayDemand(ULONG64 *out);
#endif
VOID Op8SaveStatus(WDFDRIVER Driver)
{
    WDFKEY key;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
#if defined(OP8_ADMISSION_ONLY)
    Op8SaveAdmission(key);
#else
#if defined(OP8_POFX_HOLD_WORKER) || defined(OP8_POFX_KONA_WORKER)
#ifdef OP8_DESKTOP_GCC
    ULONG gcc[24];Op8DesktopGccStatus(gcc);
    PutBinary(key,L"Status_DesktopGccV1",gcc,sizeof(gcc));
#endif
    OP8_WORK_STATS queue;
    Op8ReadIdleQueue(&queue);
    PutBinary(key,L"Status_IdleQueueV1",&queue,sizeof(queue));
#ifdef OP8_POFX_KONA_WORKER
    OP8_SWITCH_STATS sw;
    Op8ReadSwitchQueue(&sw);
    PutBinary(key,L"Status_SwitchQueueV1",&sw,sizeof(sw));
#endif
#endif
#if defined(OP8_KONA_SUPPLY)
    ULONG monitor[12];
    Op8BclReport(monitor);
    PutBinary(key,L"Status_BclMonitorV1",monitor,sizeof(monitor));
    ULONG route[8];
    Op8BclRouteReport(route);
#ifdef OP8_BCL_OBSERVER
    ULONG observer[8];
    Op8V5ObserverReport(observer);
#ifdef OP8_BCL_PARENT_LIFE
    ULONG parentReport[8];
    Op8V5ParentReport(parentReport);
    PutBinary(key,L"Status_BclParentV1",parentReport,sizeof(parentReport));
    ULONG dispatch[10];
    Op8V5DispatchReport(dispatch);
#ifdef OP8_BCL_PARENT_ACK
    ULONG ack[10];
    Op8V5AckReport(ack);
#ifdef OP8_BCL_NATIVE_BUS
    ULONG busReport[8];
    Op8V5BusReport(busReport);
    PutBinary(key,L"Status_BclBusV1",busReport,sizeof(busReport));
#endif
    PutBinary(key,L"Status_BclAckV1",ack,sizeof(ack));
#endif
    PutBinary(key,L"Status_BclDispatchV1",dispatch,sizeof(dispatch));
#endif
    PutBinary(key,L"Status_BclObserverV1",observer,sizeof(observer));
#endif
#ifdef OP8_KONA_PLATFORM
    ULONG platformStatus[4];
    Op8PlatformReport(platformStatus);
#ifdef OP8_BOARD_OWNER
    ULONG boardOwner[9];Op8BoardReport(boardOwner);
    PutBinary(key,L"Status_BoardOwnerV1",boardOwner,sizeof(boardOwner));
    ULONG gpuLifeInfo[8];Op8GpuLifeReport(gpuLifeInfo);
    PutBinary(key,L"Status_GpuLifeV1",gpuLifeInfo,sizeof(gpuLifeInfo));
    ULONG64 resetEpoch=Op8ResetEpoch();
    PutBinary(key,L"Status_ResetEpochV1",&resetEpoch,sizeof(resetEpoch));
    ULONG recovery[6];Op8RecoveryReport(recovery);
    PutBinary(key,L"Status_RecoveryReadV1",recovery,sizeof(recovery));
    ULONG peer[6];Op8MmuPeerReport(peer);
    PutBinary(key,L"Status_MmuPeerV1",peer,sizeof(peer));
    ULONG gdsEdge[6];Op8GdsEdgeReport(gdsEdge);
    PutBinary(key,L"Status_GdsEdgeV1",gdsEdge,sizeof(gdsEdge));
#endif
    ULONG carry[10];
    Op8BudgetCarryReport(carry);
#ifdef OP8_FABRIC_CLOCKS
    ULONG fabricStatus[6];
    Op8FabricReport(fabricStatus);
#ifdef OP8_GPU0_CX
    ULONG cxStatus[6];
    Op8CxOwnerReport(cxStatus);
#ifdef OP8_MMU_GCC
    ULONG mmuStatus[8];Op8MmuGccReport(mmuStatus);
    PutBinary(key,L"Status_MmuGccV1",mmuStatus,sizeof(mmuStatus));
#ifdef OP8_GMU_LOCAL
    ULONG gmLocal[8];Op8GmuLocalReport(gmLocal);
    PutBinary(key,L"Status_GmuLocalV1",gmLocal,sizeof(gmLocal));
#endif
#endif
    PutBinary(key,L"Status_CxOwnerV1",cxStatus,sizeof(cxStatus));
#endif
    PutBinary(key,L"Status_FabricClockV1",fabricStatus,sizeof(fabricStatus));
#endif
    PutBinary(key,L"Status_BudgetCarryV1",carry,sizeof(carry));
#ifdef OP8_M1_PARENT
    ULONG m1record[12];
    Op8M1AssignedReport(m1record);
#ifdef OP8_M1_LOCAL
    ULONG localClock[8];
    Op8M1LocalReport(localClock);
    PutBinary(key,L"Status_M1LocalV1",localClock,sizeof(localClock));
#endif
    PutBinary(key,L"Status_M1AssignedV1",m1record,sizeof(m1record));
#endif
    PutBinary(key,L"Status_KonaPlatformV1",platformStatus,sizeof(platformStatus));
#endif
    PutBinary(key,L"Status_BclRouteV1",route,sizeof(route));
#endif
#ifdef OP8_EBS_TRACE
    ULONG exitProof[22];Op8ExitReport(exitProof);
    PutBinary(key,L"Status_ExitV1",exitProof,sizeof(exitProof));
#ifdef OP8_BCL_DETAIL
    ULONG detail[87];
    if(Op8ExitDetails(detail))PutBinary(key,L"Status_BclDetailV1",detail,sizeof(detail));
#endif
#endif
#ifdef OP8_DISPLAY_CAPTURE
    /* 2026-12-14: Requests only, never a grant. */
    ULONG64 displayRequest[4+12*7];
    Op8ReadDisplayDemand(displayRequest);
    PutBinary(key,L"Status_DisplayDemandV1",displayRequest,sizeof(displayRequest));
#endif
#ifdef OP8_EXT_SOURCE_STOCK
    /* 2026-12-14: Recorded requests and read-only RCG snapshots; nothing applied. */
    ULONG extSource[OP8_EXT_STATUS_WORDS];
    Op8ReadExtSource(extSource);
    PutBinary(key,L"Status_ExtSourceV1",extSource,sizeof(extSource));
#endif
#ifdef OP8_GMU_PREPARE
    /* 2026-12-15: Last GPU0 PREPARE GMU clock record (PEP_GmuPrepare.inc). */
    ULONG gmuPrepare[OP8_GMU_STATUS_WORDS];
    Op8GmuPrepareStatus(gmuPrepare);
    PutBinary(key,L"Status_GmuPrepareV1",gmuPrepare,sizeof(gmuPrepare));
#endif
#ifdef OP8_CPU_PPM
    /* 2026-12-15: Stage 4a: what Windows PPM asked for (PEP_CpuPpm.inc). */
    ULONG cpuPpm[OP8_CPU_STATUS_WORDS];
    Op8CpuPpmStatus(cpuPpm);
    PutBinary(key,L"Status_CpuPpmV1",cpuPpm,sizeof(cpuPpm));
#endif
#ifdef OP8_SLEEP_STATS
    /* 2026-12-15: Stage 6a: AOSS aosd/cxsd/ddr records (PEP_SleepStats.inc). */
    ULONG sleepRec[OP8_SLEEP_STATUS_WORDS];
    Op8SleepStatus(sleepRec);
    PutBinary(key,L"Status_SleepV1",sleepRec,sizeof(sleepRec));
#endif
    PutDword(key, L"Status_Registered", (ULONG)g_Op8Registered);
    /* 2026-12-13: No clock state is inferred from the ACPI table. */
    PutDword(key,L"Status_GpuSchemaV1",(ULONG)InterlockedCompareExchange(&g_Op8GpuSchema,0,0));
    PutDword(key, L"Status_StndListed", g_Op8Stnd.Listed);
    PutDword(key, L"Status_StndEvaluated", g_Op8Stnd.Evaluated);
    PutDword(key, L"Status_StndDevices", g_Op8Stnd.Devices);
    PutDword(key, L"Status_DpmPrepare", (ULONG)g_Op8Dpm.Prepare);
    PutDword(key, L"Status_DpmRegister", (ULONG)g_Op8Dpm.Register);
    PutDword(key, L"Status_DpmOther", (ULONG)g_Op8Dpm.Other);
    PutDword(key, L"Status_AcceptDevices", g_Op8Features.AcceptDevices);
    PutDword(key, L"Status_DpmPrepareAccepted", (ULONG)g_Op8Dpm.PrepareAccepted);
    PutDword(key, L"Status_DpmRegisterAccepted", (ULONG)g_Op8Dpm.RegisterAccepted);
    /* 2026-12-13: Derive all counts from one atomic snapshot. */
    /* 2026-12-13: One authoritative record.
     * The older records are compatibility views, never a hardware readback. */
    Op8ThermalRecord thermal;
    OP8_POWER_REPORT report;
    Op8PowerSnapshot(&thermal,&report);
#ifdef OP8_DESKTOP_GCC
    ULONG currentGcc[12];Op8DesktopGccNow(&report,currentGcc);
    PutBinary(key,L"Status_DesktopGccNowV1",currentGcc,sizeof(currentGcc));
#endif
    /* 2026-12-14: Copy before registry I/O. */
    OP8_FILL_HISTORY history;
    if(Op8FillHistory(&history))
        PutBinary(key,L"Status_BcmDecisionV1",&history,sizeof(history));
    PutBinary(key,L"Status_PowerGateV1",&report,sizeof(report));
    PutBinary(key, L"Status_ThermalV1", &thermal, sizeof(thermal));
    ULONG64 word = thermal.demand;
    Op8Demand demand = Op8DescribeDemand(word);
    OP8_OWNED owners[OP8_OWN_DEVICES];
    RtlCopyMemory(owners, g_Op8Own, sizeof(owners));
    for (ULONG k = 0; k < OP8_OWN_DEVICES; ++k) {
        owners[k].Registered = (LONG)((demand.live >> k) & 1u);
        for (ULONG j = 0; j < RTL_NUMBER_OF(owners[k].FState); ++j)
            owners[k].FState[j] = (LONG)Op8DemandCode((ULONG)word, k, j) - 1;
    }
    OP8_RESOLVED_PLAN resolved;
    Op8BuildPlanRecord(&resolved,word,report.veto);
    PutBinary(key,L"Status_ResolvedPlanV2",&resolved,sizeof(resolved));
    /* 2026-12-14: Same immutable
     * demand, validity and veto as V2, including incomplete snapshots. */
    OP8_SOURCE_REPORT origins;
    Op8BuildSourcesRecord(&origins,word,report.veto);
    PutBinary(key,L"Status_VoteSourcesV1",&origins,sizeof(origins));
    PutBinary(key, L"Status_DemandV1", &demand, sizeof(demand));
    PutBinary(key, L"Status_ResourceDemand", &demand.requested, sizeof(demand.requested));
    PutBinary(key, L"Status_Own", owners, sizeof(owners));
    PutBinary(key, L"Status_Ids", (const VOID *)&g_Op8Ids, sizeof(g_Op8Ids));
    PutBinary(key, L"Status_SmmuProbe", (const VOID *)&g_Op8Smmu, sizeof(g_Op8Smmu));   /* 12-11 run 10 */
    PutBinary(key, L"Status_Stnd", &g_Op8Stnd, sizeof(g_Op8Stnd));
    PutBinary(key, L"Status_DpmByCode", (const VOID *)g_Op8Dpm.ByCode, sizeof(g_Op8Dpm.ByCode));
    PutBinary(key, L"Status_Log", &g_Op8Log, sizeof(g_Op8Log));
#endif
    WdfRegistryClose(key);
    Op8Log(OP8EV_STATUS_SAVED, STATUS_SUCCESS, 0, 0);
}
