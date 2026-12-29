/* SPDX-License-Identifier: MIT */
/*
 * Registry. Parameters under HKLM\SYSTEM\CurrentControlSet\Services\op8pep\Parameters, all DWORD, default 1 unless
 * noted:
 *
 *   OwnDevices    0 = do not act as the PEP; the device then fails to start
 *   EvaluateStnd  0 = do not read PEP0.STND; same effect, because the check of its contents is required
 *   GmuPrepare    0 = record the GMU clock, never switch it on
 *   RotPrepare    0 = record the rotator clocks, never switch them on
 *   RpmhVote      1 = hold the MMCX rail with a vote of our own (PEP_Rpmh.c); default 0
 *   WdJoin        0 = leave the watchdog alone (PEP_Wd.c)
 *
 * The driver writes Status_* values to the same key. They are records to read, not settings.
 */
#include "op8pep.h"
#include "Op8Fabric.h"
#include "Op8UfsDpm.h"
#include "Op8Mdss.h"
#include "Op8PlatformV1.h"
#include "Op8Bandwidth.h"

OP8PEP_FEATURES g_Op8Features = { 0, 1, 1, 1, 0, 0, 0, 0, 0, 0 };
static ULONG g_Op8AcceptRegistry = 1;

/* Any part that holds clocks, rails or bandwidth beyond the one display rail vote. */
BOOLEAN Op8NeedsOwnership(VOID)
{
    const OP8PEP_FEATURES *f = &g_Op8Features;
    return f->SmmuVotes || f->FabricVotes || f->ExitFence || f->RootSets || f->UfsBranch || f->TcuRetention ||
           f->SleepTcs || f->DisplayBcm || f->MediaBcm || f->VideoRate || f->DspIdle;
}

static BOOLEAN ownershipDropped;

/* The GPU SMMU's clock is released only with the CX/MX vote (sm.rail), which needs FabricVotes. SmmuVotes alone keeps
 * every clock on, so the bugcheck-time power-on stays as true as in 1.2.18.0. */
BOOLEAN Op8GivesClocksUp(VOID)
{
    const OP8PEP_FEATURES *f = &g_Op8Features;
    return (f->SmmuVotes && f->FabricVotes) || f->TcuRetention || f->ExitFence;
}

/* For a boot image without the 19-entry resource list: the parts that only add votes at run time are switched off and
 * the rest works as in 1.2.18.0. FALSE when a part is on that relies on a firmware record or gives up the TCU. */
BOOLEAN Op8DropOwnership(VOID)
{
    OP8PEP_FEATURES *f = &g_Op8Features;
    if (f->ExitFence || f->RootSets || f->UfsBranch || f->TcuRetention || f->SleepTcs || f->DspIdle || f->SmmuBcm ||
        f->VoicePath)
        return FALSE;
    f->SmmuVotes = f->FabricVotes = f->DisplayBcm = f->MediaBcm = f->VideoRate = 0;
    ownershipDropped = TRUE;
    return !Op8NeedsOwnership();
}

/* Any part that is not in 1.2.18.0. Off: this driver behaves like that version and saves only its records. */
static BOOLEAN Op8Extended(VOID)
{
    const OP8PEP_FEATURES *f = &g_Op8Features;
    return Op8NeedsOwnership() || f->DynamicBcm || f->EmbeddedGovernor || f->DirectAhit || f->NativeGpu || f->UfsPoFx ||
           f->DisplayRate || f->DmaGuard || f->WakeGuard || f->RetainedLpi || f->GpuEnvelope || f->SmmuBcm ||
           f->VoicePath;
}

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
    g_Op8Features.GmuPrepare = ReadDword(key, L"GmuPrepare", 1);
    g_Op8Features.RotPrepare = ReadDword(key, L"RotPrepare", 1);
    /* Preserve the baseline defaults. */
    g_Op8Features.DpClocks=ReadDword(key,L"DpClocks",1)==1;
    /* Allow the two media clients independently. */
    g_Op8Features.DisplayRate=ReadDword(key,L"DisplayRate",0)==1;
    g_Op8Features.MediaBcm=ReadDword(key,L"MediaBcm",0)==1;
    g_Op8Features.DisplayBcm=g_Op8Features.DisplayRate && ReadDword(key,L"DisplayBcm",0)==1;
    ULONG video=ReadDword(key,L"VideoRate",0);
    g_Op8Features.VideoRate=video==240 || video==338 || video==366 || video==444?video:0;
    g_Op8Features.RetainedLpi=ReadDword(key,L"RetainedLpi",0)==1;
    g_Op8Features.WakeGuard=ReadDword(key,L"WakeGuard",0)==1;
    g_Op8Features.DmaGuard=ReadDword(key,L"DmaGuard",0)==1;
    g_Op8Features.UfsPoFx=ReadDword(key,L"UfsPoFx",0)==1;
    ULONG tcu=ReadDword(key,L"TcuRetention",0);
    g_Op8Features.TcuRetention=tcu<=2?tcu:0;
    g_Op8Features.GpuEnvelope=ReadDword(key,L"GpuEnvelope",0)==1;
    g_Op8Features.NativeGpu=ReadDword(key,L"NativeGpu",0)==1;
    g_Op8Features.SleepTcs=ReadDword(key,L"SleepTcs",0)==1;
    g_Op8Features.DirectAhit=ReadDword(key,L"DirectAhit",0)==1;
    g_Op8Features.EmbeddedGovernor=ReadDword(key,L"EmbeddedGovernor",0)==1;
    g_Op8Features.SmmuVotes = ReadDword(key,L"SmmuVotes",0)==1;
    g_Op8Features.FabricVotes = ReadDword(key,L"FabricVotes",0)==1;
    g_Op8Features.DynamicBcm = ReadDword(key,L"DynamicBcm",0)==1;
    g_Op8Features.RpmhVote = ReadDword(key, L"RpmhVote", 0);
    /* Runtime-only, no TCU loan or
     * PDC trigger shares the new APSS vote transaction. */
    g_Op8Features.SmmuBcm=ReadDword(key,L"SmmuBcm",0)==1 &&
        g_Op8Features.SmmuVotes && g_Op8Features.FabricVotes && g_Op8Features.RpmhVote &&
        g_Op8Features.DmaGuard && g_Op8Features.UfsPoFx && !g_Op8Features.DirectAhit &&
        !g_Op8Features.TcuRetention && !g_Op8Features.SleepTcs;
    /* Only the retained idle profile.
     * All real TCU and link clocks remain in their normal power policy. */
    /* Require the board DMA gate and
     * retained TCU. An identity route is not a grant to rewrite it. */
    g_Op8Features.VoicePath=ReadDword(key,L"VoicePath",0)==1 &&
        g_Op8Features.DmaGuard && !g_Op8Features.TcuRetention && !g_Op8Features.SleepTcs &&
        g_Op8Features.SmmuVotes && g_Op8Features.FabricVotes;
    g_Op8Features.ExitFence=ReadDword(key,L"ExitFence",0)==1;
    /* Invalid combinations fail before PEP registration. */
    g_Op8Features.RootSets=ReadDword(key,L"RootSets",0)==1;
    g_Op8Features.UfsBranch=ReadDword(key,L"UfsBranch",0)==1;
    g_Op8Features.DspIdle=ReadDword(key,L"DspIdle",0)==1 &&
        g_Op8Features.RetainedLpi && g_Op8Features.EmbeddedGovernor && g_Op8Features.UfsPoFx &&
        g_Op8Features.WakeGuard && g_Op8Features.DmaGuard && g_Op8Features.FabricVotes &&
        !g_Op8Features.TcuRetention && !g_Op8Features.DirectAhit && !g_Op8Features.SleepTcs;
    WdfRegistryClose(key);

    g_Op8Features.AcceptDevices = 0;
    Op8Log(OP8EV_FEATURE, STATUS_SUCCESS, g_Op8AcceptRegistry, g_Op8Features.EvaluateStnd);
}

/* Firmware can switch device ownership off with \_SB.PEP0.OP8A = 0. When OP8A cannot be evaluated, normally because
 * it does not exist, op8pep owns the devices; a malformed answer counts as "off". */
VOID Op8ApplyAcpiGate(WDFDEVICE Device)
{
    UCHAR *out;
    ULONG got = 0, count = 0;
    ULONG64 op8a = ~0ULL;
    OP8_ARGS it;
    const ACPI_METHOD_ARGUMENT UNALIGNED *a;
    NTSTATUS st;
    NTSTATUS evalSt;
    ULONG defaulted = 0;

    g_Op8Features.AcceptDevices = 0;
    out = ExAllocatePool2(POOL_FLAG_NON_PAGED, 256, OP8PEP_TAG);
    if (!out) {
        Op8Log(OP8EV_GATE, STATUS_INSUFFICIENT_RESOURCES, op8a, g_Op8AcceptRegistry);
        return;
    }
    st = Op8AcpiEvaluate(Device, 'A8PO', out, 256, &got); /* "OP8A" */
    evalSt = st;
    if (st == STATUS_SUCCESS)
        st = got <= 256 ? Op8ArgsBegin(out, got, &it, &count) : STATUS_INVALID_BUFFER_SIZE;
    if (st == STATUS_SUCCESS) {
        a = Op8ArgsNext(&it);
        if (count == 1 && a && it.Cur == it.End && it.End == out + got && a->Type == ACPI_METHOD_ARGUMENT_INTEGER &&
            (a->DataLength == sizeof(ULONG) || a->DataLength == sizeof(op8a))) {
            op8a = 0;
            RtlCopyMemory(&op8a, (const VOID *)a->Data, a->DataLength);
        } else
            st = STATUS_OBJECT_TYPE_MISMATCH;
    }
    ExFreePoolWithTag(out, OP8PEP_TAG);

    /* Not evaluated: use the default. The log keeps the real status. */
    if (evalSt != STATUS_SUCCESS) {
        op8a = 1;
        defaulted = 1;
        st = STATUS_SUCCESS;
    }
    g_Op8Features.AcceptDevices = (st == STATUS_SUCCESS && op8a == 1 && g_Op8AcceptRegistry == 1) ? 1 : 0;
    Op8Log(OP8EV_GATE, defaulted ? evalSt : st, op8a, g_Op8AcceptRegistry | (defaulted << 8));
}

static VOID PutDword(WDFKEY Key, PCWSTR Name, ULONG Value)
{
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, Name);
    (void)WdfRegistryAssignULong(Key, &n, Value);
}

VOID PutBinary(WDFKEY Key, PCWSTR Name, const VOID *Data, ULONG Bytes)
{
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, Name);
    (void)WdfRegistryAssignValue(Key, &n, REG_BINARY, Bytes, (PVOID)Data);
}

/* Status_ResolvedPlanV2 and Status_VoteSourcesV1: which shared resources the recorded demand would need, and why.
 * Plans, not votes. */
typedef struct {
    ULONG version, bytes;
    ULONG64 demand;
    ULONG veto, valid;
    Op8Plan plan;
} OP8_RESOLVED_PLAN;

typedef struct {
    ULONG version, bytes;
    ULONG64 demand;
    ULONG veto, valid;
    Op8VoteSources masks;
} OP8_SOURCE_REPORT;

C_ASSERT(sizeof(OP8_SOURCE_REPORT) == 120);
__declspec(noinline) VOID Op8BuildSourcesRecord(OP8_SOURCE_REPORT *out, ULONG64 word, ULONG veto)
{
    Op8Demand demand = Op8DescribeDemand(word);
    Op8Plan plan;
    out->version = 1;
    out->bytes = sizeof(*out);
    out->demand = word;
    out->veto = veto;
    out->valid = (ULONG)Op8ResolveDemand(word, &plan);
    out->masks = Op8SourcesFor(out->valid ? demand.clients : 0);
}

C_ASSERT(sizeof(OP8_RESOLVED_PLAN) == 72);
__declspec(noinline) VOID Op8BuildPlanRecord(OP8_RESOLVED_PLAN *out, ULONG64 word, ULONG veto)
{
    out->version = 2;
    out->bytes = sizeof(*out);
    out->demand = word;
    out->veto = veto;
    out->plan = (Op8Plan){ { 0 } };
    out->valid = (ULONG)Op8ResolveDemand(word, &out->plan);
}

/* The records of the parts that are not in 1.2.18.0. PASSIVE_LEVEL. */
static __declspec(noinline) VOID Op8SaveExtended(WDFKEY key)
{
    ULONG mdss[OP8_MDSS_RECORD_WORDS];
    Op8MdssReport(mdss);
    PutBinary(key,L"Status_MdssD3V1",mdss,sizeof(mdss));
    ULONG bus[22];Op8MediaReport(bus);
    PutBinary(key,L"Status_MediaBcmV1",bus,sizeof(bus));
    ULONG displayBw[22];Op8ScanReport(displayBw);
    PutBinary(key,L"Status_DisplayBcmV1",displayBw,sizeof(displayBw));
#ifdef OP8_VCM_BW
    /* Persist the last completed pair at monitor cadence. */
    ULONG transport[OP8_VCM_REPORT_WORDS];
    Op8VcmBusReport(transport);
    PutBinary(key,L"Status_VcmBusV1",transport,sizeof(transport));
#if OP8_VCM_BW == 2
    ULONG ack[16];Op8VcmAckReport(ack);
    PutBinary(key,L"Status_VcmAckV1",ack,sizeof(ack));
#endif
#endif
    ULONG codec[15];Op8VideoReport(codec);
    PutBinary(key,L"Status_VideoPowerV1",codec,sizeof(codec));
#ifdef OP8_VCM_RATE_V2
    /* Copy out under the video mutex, then
     * publish at the existing monitor cadence, without holding the mutex. */
    if(codec[5]){
        ULONG *trace=ExAllocatePool2(POOL_FLAG_NON_PAGED,OP8_VIDEO_PLAN_WORDS*sizeof(ULONG),OP8PEP_TAG);
        if(trace) {
            Op8VideoPlanCopy(trace);
            PutBinary(key,L"Status_VideoPlanV1",trace,OP8_VIDEO_PLAN_WORDS*sizeof(ULONG));
            ExFreePool(trace);
        }
    }
#endif
    ULONG rates[21];Op8MdssRateStatus(rates);
    PutBinary(key,L"Status_DisplayRatesV1",rates,sizeof(rates));
    ULONG votes[SMMU_WORDS],rails[FABRIC_WORDS];
    ULONG embedded[3];
    Op8EmbeddedStatus(embedded);
    PutBinary(key,L"Status_EpssOwnerV1",embedded,sizeof(embedded));
    Op8MmuReport(votes);
    Op8FabricReport(rails);
    PutBinary(key,L"Status_SmmuVotesV1",votes,sizeof(votes));
    PutBinary(key,L"Status_FabricV1",rails,sizeof(rails));
    ULONG tcu[10];
    Op8TcuReport(tcu);
    PutBinary(key,L"Status_AppsTcuV1",tcu,sizeof(tcu));
    ULONG joint[4];Op8EmbeddedJoint(joint);
    PutBinary(key,L"Status_JointIdleV1",joint,sizeof(joint));
    ULONG disk[OP8_UFS_DPM_WORDS];
    Op8UfsDpmReport(disk);
    PutBinary(key,L"Status_UfsDpmV1",disk,sizeof(disk));
    ULONG apps[14];
    ULONG retry[5];Op8EmbeddedRetry(retry);
    PutBinary(key,L"Status_EpssRestoreV1",retry,sizeof(retry));
    ULONG lpi[15];Op8LpiReport(lpi);
    PutBinary(key,L"Status_RetainedLpiV1",lpi,sizeof(lpi));
    ULONG pon[16];
    Op8KeyReport(pon);
    PutBinary(key,L"Status_KeyRouteV1",pon,sizeof(pon));
    ULONG park[10];
    ULONG retainedDsp[13];
    Op8DspIdleReport(retainedDsp);
    PutBinary(key,L"Status_DspIdleV1",retainedDsp,sizeof(retainedDsp));
    Op8DspParkReport(park);
    PutBinary(key,L"Status_DspParkV1",park,sizeof(park));
    ULONG mmuBus[24];
    Op8MmuBusStatus(mmuBus);Op8MmuBusReport(mmuBus+12);
    PutBinary(key,L"Status_SmmuBcmV1",mmuBus,sizeof(mmuBus));
    ULONG tcuBus[12];Op8TcuBusReport(tcuBus);
    PutBinary(key,L"Status_TcuBusV1",tcuBus,sizeof(tcuBus));
    ULONG ioPath[18];Op8IoBusReport(ioPath);
    PutBinary(key,L"Status_IoPathV1",ioPath,sizeof(ioPath));
    ULONG ufsbus[17];Op8StorageBusReport(ufsbus);
    PutBinary(key,L"Status_UfsBusV1",ufsbus,sizeof(ufsbus));
    ULONG ufsbranch[16];
    Op8UfsBranchReport(ufsbranch);
    PutBinary(key,L"Status_UfsBranchV1",ufsbranch,sizeof(ufsbranch));
    ULONG pcTbu[16];
    Op8PcieTbuReport(pcTbu);
    PutBinary(key,L"Status_PcieTbuV1",pcTbu,sizeof(pcTbu));
    ULONG busEdge[8];
    Op8BusEdgeReport(busEdge);
    PutBinary(key,L"Status_DmaPowerV1",busEdge,sizeof(busEdge));
    ULONG sn12[12];
    Op8RadioBusReport(sn12);
    PutBinary(key,L"Status_RadioBcmV1",sn12,sizeof(sn12));
    ULONG ufsctx[12];Op8StorageCtxReport(ufsctx);
    PutBinary(key,L"Status_UfsContextV1",ufsctx,sizeof(ufsctx));
    ULONG gr[9];Op8RoutesReport(gr);
    PutBinary(key,L"Status_TcuRoutesV1",gr,sizeof(gr));
    ULONG late[10];Op8MmuLateReport(late);
    PutBinary(key,L"Status_Mmu1DelayedV1",late,sizeof(late));
    ULONG busReturn[9];Op8BusReturnReport(busReturn);
    PutBinary(key,L"Status_BusReturnV1",busReturn,sizeof(busReturn));
    ULONG hostRoute[13];Op8HostRouteReport(hostRoute);
    PutBinary(key,L"Status_HostRouteV1",hostRoute,sizeof(hostRoute));
    ULONG mpEdge[12];Op8MmuEdgeReport(mpEdge);
    PutBinary(key,L"Status_MmuPowerV1",mpEdge,sizeof(mpEdge));
    ULONG mmu1[10];
    Op8Mmu1GateReport(mmu1);
    PutBinary(key,L"Status_Mmu1GateV1",mmu1,sizeof(mmu1));
    ULONG masters[16];
    Op8DmaReport(masters);
    PutBinary(key,L"Status_DmaBoundaryV1",masters,sizeof(masters));
    ULONG syncRead[12];Op8Mmu1SyncReport(syncRead);
    PutBinary(key,L"Status_Mmu1SyncV1",syncRead,sizeof(syncRead));
    Op8TcuIdleReport(apps);
    PutBinary(key,L"Status_TcuIdleV1",apps,sizeof(apps));
    ULONG pair[12];
    Op8FabricSleepReport(pair);
    PutBinary(key,L"Status_RscRetentionV1",pair,sizeof(pair));
    ULONG sets[16];Op8RootReport(sets);
    PutBinary(key,L"Status_RootSetsV1",sets,sizeof(sets));
    ULONG ef[20];Op8ExitReport(ef);
    PutBinary(key,L"Status_ExitFenceV1",ef,sizeof(ef));
    /* Only counters and masks. */
    ULONG ipcc[18];Op8IpccReport(ipcc);
    PutBinary(key,L"Status_DspIpccV1",ipcc,sizeof(ipcc));
    ULONG interval[12];Op8Q6IntervalReport(interval);
    PutBinary(key,L"Status_DspSleepV1",interval,sizeof(interval));
    ULONG xo[11];Op8XoReport(xo);
    PutBinary(key,L"Status_XoParentV1",xo,sizeof(xo));
    ULONG reqTcu[20];Op8TcuRequestReport(reqTcu);
    PutBinary(key,L"Status_TcuRequestV1",reqTcu,sizeof(reqTcu));
    ULONG q6Arc[12];Op8Q6ArcReport(q6Arc);
    PutBinary(key,L"Status_DspArcV1",q6Arc,sizeof(q6Arc));
    ULONG sharedArc[24];Op8ArcFloorReport(sharedArc);
    PutBinary(key,L"Status_SharedArcV1",sharedArc,sizeof(sharedArc));
    ULONG q6Route[10];Op8Q6RouteReport(q6Route);
    PutBinary(key,L"Status_DspRouteV1",q6Route,sizeof(q6Route));
    ULONG edge[7];Op8DspEdgeReport(edge);
    PutBinary(key,L"Status_DspEdgeV1",edge,sizeof(edge));
    ULONG wakeSet[12];Op8WakeSetReport(wakeSet);
    PutBinary(key,L"Status_RscWakeV1",wakeSet,sizeof(wakeSet));
    Op8GpuPolicySave(key);
    Op8BandwidthSave(key);
    ULONG providerStatus[7];
    Op8PlatformReport(providerStatus);
    PutBinary(key,L"Status_PlatformV1",providerStatus,sizeof(providerStatus));
    OP8_ISLAND_STATUS island;
    Op8IslandStatus(&island);
    PutBinary(key,L"Status_IslandV1",&island,sizeof(island));
    ULONG held[10]={0};
    Op8GccReadHeld(held);
    PutBinary(key,L"Status_GccReadV1",held,sizeof(held));
}

VOID Op8SaveStatus(WDFDRIVER Driver)
{
    WDFKEY key;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    PutDword(key, L"Status_Extended", Op8Extended() | (ownershipDropped ? 2 : 0)); /* 2 = Op8DropOwnership */
    if (Op8Extended())
        Op8SaveExtended(key);
    ULONG gcc[24];
    Op8GccStatus(gcc);
    PutBinary(key, L"Status_DesktopGccV1", gcc, sizeof(gcc));
    OP8_WORK_STATS queue;
    Op8ReadIdleQueue(&queue);
    PutBinary(key, L"Status_IdleQueueV1", &queue, sizeof(queue));

    ULONG64 displayRequest[4 + 12 * 7];
    Op8ReadDisplayDemand(displayRequest);
    PutBinary(key, L"Status_DisplayDemandV1", displayRequest, sizeof(displayRequest));

    ULONG extSource[OP8_EXT_STATUS_WORDS];
    Op8ReadExtSource(extSource);
    PutBinary(key, L"Status_ExtSourceV1", extSource, sizeof(extSource));

    ULONG gmuPrepare[OP8_GMU_STATUS_WORDS];
    Op8GmuPrepareStatus(gmuPrepare);
    PutBinary(key, L"Status_GmuPrepareV1", gmuPrepare, sizeof(gmuPrepare));

    ULONG rotPrepare[OP8_ROT_STATUS_WORDS];
    Op8RotPrepareStatus(rotPrepare);
    PutBinary(key, L"Status_RotPrepareV1", rotPrepare, sizeof(rotPrepare));

    ULONG rpmh[OP8_RPMH_STATUS_WORDS];
    Op8RpmhStatus(rpmh);
    PutBinary(key, L"Status_RpmhV1", rpmh, sizeof(rpmh));

    ULONG cpuPpm[OP8_CPU_STATUS_WORDS];
    Op8CpuPpmStatus(cpuPpm);
    PutBinary(key, L"Status_CpuPpmV1", cpuPpm, sizeof(cpuPpm));

    ULONG sleepRec[OP8_SLEEP_STATUS_WORDS];
    Op8SleepStatus(sleepRec);
    Op8ResidencySave(key,sleepRec);
    PutBinary(key, L"Status_SleepV1", sleepRec, sizeof(sleepRec));
    PutDword(key, L"Status_Registered", (ULONG)g_Op8Registered);

    PutDword(key, L"Status_GpuSchemaV1", (ULONG)InterlockedCompareExchange(&g_Op8GpuSchema, 0, 0));
    PutDword(key, L"Status_StndListed", g_Op8Stnd.Listed);
    PutDword(key, L"Status_StndEvaluated", g_Op8Stnd.Evaluated);
    PutDword(key, L"Status_StndDevices", g_Op8Stnd.Devices);
    PutDword(key, L"Status_DpmPrepare", (ULONG)g_Op8Dpm.Prepare);
    PutDword(key, L"Status_DpmRegister", (ULONG)g_Op8Dpm.Register);
    PutDword(key, L"Status_DpmOther", (ULONG)g_Op8Dpm.Other);
    PutDword(key, L"Status_AcceptDevices", g_Op8Features.AcceptDevices);
    PutDword(key, L"Status_DpmPrepareAccepted", (ULONG)g_Op8Dpm.PrepareAccepted);
    PutDword(key, L"Status_DpmRegisterAccepted", (ULONG)g_Op8Dpm.RegisterAccepted);

    Op8ThermalRecord thermal;
    OP8_POWER_REPORT report;
    Op8PowerSnapshot(&thermal, &report);
    ULONG currentGcc[12];
    Op8GccNow(&report, currentGcc);
    PutBinary(key, L"Status_DesktopGccNowV1", currentGcc, sizeof(currentGcc));

    /* Copied before the registry is written, so the callers of Fill do not wait for it. */
    OP8_FILL_HISTORY history;
    if (Op8FillHistory(&history))
        PutBinary(key, L"Status_BcmDecisionV1", &history, sizeof(history));
    PutBinary(key, L"Status_PowerGateV1", &report, sizeof(report));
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
    Op8BuildPlanRecord(&resolved, word, report.veto);
    PutBinary(key, L"Status_ResolvedPlanV2", &resolved, sizeof(resolved));

    OP8_SOURCE_REPORT origins;
    Op8BuildSourcesRecord(&origins, word, report.veto);
    PutBinary(key, L"Status_VoteSourcesV1", &origins, sizeof(origins));
    PutBinary(key, L"Status_DemandV1", &demand, sizeof(demand));
    PutBinary(key, L"Status_ResourceDemand", &demand.requested, sizeof(demand.requested));
    PutBinary(key, L"Status_Own", owners, sizeof(owners));
    PutBinary(key, L"Status_Ids", (const VOID *)&g_Op8Ids, sizeof(g_Op8Ids));
    PutBinary(key, L"Status_SmmuProbe", (const VOID *)&g_Op8Smmu, sizeof(g_Op8Smmu));
    PutBinary(key, L"Status_Stnd", &g_Op8Stnd, sizeof(g_Op8Stnd));
    PutBinary(key, L"Status_DpmByCode", (const VOID *)g_Op8Dpm.ByCode, sizeof(g_Op8Dpm.ByCode));
    PutBinary(key, L"Status_Log", &g_Op8Log, sizeof(g_Op8Log));
    WdfRegistryClose(key);
    Op8Log(OP8EV_STATUS_SAVED, STATUS_SUCCESS, 0, 0);
}
