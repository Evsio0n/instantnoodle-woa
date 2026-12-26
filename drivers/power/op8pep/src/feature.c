/* SPDX-License-Identifier: MIT */
/*
 * Registry. Parameters under HKLM\SYSTEM\CurrentControlSet\Services\op8pep\Parameters, all DWORD, default 1 unless
 * noted:
 *
 *   OwnDevices    0 = do not act as the PEP; the device then fails to start
 *   EvaluateStnd  0 = do not read PEP0.STND; same effect, because the check of its contents is required
 *   GmuPrepare    0 = record the GMU clock, never switch it on
 *   RotPrepare    0 = record the rotator clocks, never switch them on
 *   DpClocks      0 = record the DisplayPort clock requests, never set the clocks
 *   RpmhVote      1 = hold the MMCX rail with a vote of our own (rpmh/rpmh_votes.c); default 0
 *   WdJoin        0 = leave the watchdog alone (watchdog_client.c)
 *
 * The driver writes Status_* values to the same key. They are records to read, not settings.
 */
#include "op8pep.h"
#include "utilities.h"
#include "feature.h"
#include "report/monitor.h"
#include "acpi/object.h"
#include "acpi/device_data.h"
#include "pep_main.h"
#include "dstate.h"
#include "owner.h"
#include "idle_work.h"
#include "display/display_request.h"
#include "ext_source.h"
#include "gpu/gmu_prepare.h"
#include "display/rot_prepare.h"
#include "rpmh/rpmh_votes.h"
#include "cpu/cpu_ppm.h"
#include "report/sleep_stats.h"
#include "gpu/bcm.h"
#include "report/thermal.h"
#include "feature_internal.h"

OP8PEP_FEATURES g_Op8Features = { 0, 1, 1, 1, 0 };
static ULONG g_Op8AcceptRegistry = 1;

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
    g_Op8Features.DpClocks = ReadDword(key, L"DpClocks", 1);
    g_Op8Features.RpmhVote = ReadDword(key, L"RpmhVote", 0);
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

__declspec(noinline) VOID Op8BuildPlanRecord(OP8_RESOLVED_PLAN *out, ULONG64 word, ULONG veto)
{
    out->version = 2;
    out->bytes = sizeof(*out);
    out->demand = word;
    out->veto = veto;
    out->plan = (Op8Plan){ { 0 } };
    out->valid = (ULONG)Op8ResolveDemand(word, &out->plan);
}

VOID Op8SaveStatus(WDFDRIVER Driver)
{
    WDFKEY key;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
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
