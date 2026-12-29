/* SPDX-License-Identifier: MIT */
/*
 * Component performance states.
 *
 * qcdx registers its own sets and asks for states in them. op8pep checks and records the requests. It does not change
 * clocks or bandwidth, so it answers Succeeded = FALSE, except for the two GRAPHICS sets in their default states:
 * those need no hardware action at all.
 */
#include "op8pep.h"
#include "Op8Island.h"
#include "Op8Mdss.h"
#include "Op8Fabric.h"

OP8_PERF_COMPONENT g_Perf[OP8_OWN_DEVICES][OP8_MAX_COMPONENTS];

/* Current state per set, for QUERY_CURRENT_COMPONENT_PERF_STATE. As in qcpep, it starts at the state the ACPI table
 * names (PREPARE, else INIT, else "none") and moves only when a request was reported as succeeded. ntoskrnl only
 * logs the value, so "none" is safe. */
static volatile LONG g_PerfCurrent[OP8_OWN_DEVICES][OP8_MAX_COMPONENTS][OP8_MAX_SETS];
typedef struct _OP8_PERF_QUERY_STATS {
    volatile LONG Answered, Unknown, Refused, Seeded, Applied;
} OP8_PERF_QUERY_STATS;

static OP8_PERF_QUERY_STATS g_Op8PerfQuery;

/* Called with the component's perf lock held, after RegisterPerf decided (ok) or failed (!ok). */
static VOID Op8CurrentRegistered(OP8_OWNED *Owner, ULONG Component, PPEP_COMPONENT_PERF_INFO Info, BOOLEAN Ok)
{
    ULONG s, seeded = 0;
    if (Owner->Index >= OP8_OWN_DEVICES || Component >= OP8_MAX_COMPONENTS)
        return;
    for (s = 0; s < OP8_MAX_SETS; s++) {
        ULONG v = OP8_PSTATE_NONE;
        if (Ok && Owner->Index == 0 && Component < 12 && Info && s < Info->SetCount &&
            InterlockedCompareExchange(&g_Op8GpuPstateReady, 0, 0) == 1) {
            const OP8_GPU_PSTATE *acpi = &g_Op8GpuPstate[Component];
            const PEP_COMPONENT_PERF_SET *set = &Info->PerfStateSets[s];

            /* Only when the number of sets and states agrees with the ACPI table. */
            if (Info->SetCount == acpi->Sets && s < OP8_GPU_PSTATE_SETS && set->Type == PepPerfStateTypeDiscrete &&
                set->Discrete.Count == acpi->Set[s].States) {
                v = acpi->Set[s].Prepare != OP8_PSTATE_NONE ? acpi->Set[s].Prepare : acpi->Set[s].Init;
                if (v >= acpi->Set[s].States)
                    v = OP8_PSTATE_NONE;
            }
        }
        if (v != OP8_PSTATE_NONE)
            seeded++;
        InterlockedExchange(&g_PerfCurrent[Owner->Index][Component][s], (LONG)v);
    }
    if (seeded)
        InterlockedAdd(&g_Op8PerfQuery.Seeded, (LONG)seeded);
}

/* Called with the perf lock held, only where op8pep reports Succeeded=TRUE for the whole request. */
static VOID Op8CurrentApplied(OP8_OWNED *Owner, ULONG Component, ULONG Mask, const ULONG64 *Values)
{
    ULONG s;
    if (Owner->Index >= OP8_OWN_DEVICES || Component >= OP8_MAX_COMPONENTS)
        return;
    for (s = 0; s < OP8_MAX_SETS; s++)
        if ((Mask & (1u << s)) && Values[s] < OP8_PSTATE_NONE) {
            InterlockedExchange(&g_PerfCurrent[Owner->Index][Component][s], (LONG)Values[s]);
            InterlockedIncrement(&g_Op8PerfQuery.Applied);
        }
}

/* The worker retires one job per
 * component. Publish the applied index only after the physical transaction. */
VOID Op8MdssApplied(OP8_OWNED *o,ULONG c,const OP8_MD_VOTE *v)
{
    ULONG64 values[OP8_MAX_SETS]={0};
    ULONG mask=v->resetZero?1:0;
    if (v->override) {mask|=2;values[1]=v->release?1:0;}
    if (v->clock) {
        ULONG set=c?2:3;
        values[set]=v->index;mask|=1u<<set;
    }
    /* Report indices in this component's
     * own PMCL sets, even if two engines share an RPMh resource. */
    if (v->hasAvg) {
        ULONG set=c==TrafficVed?3:4;
        mask|=1u<<set;values[set]=v->avgIndex;
    }
    if (v->hasPeak) {
        ULONG set=c==TrafficRot?3:c==TrafficVed?4:5;
        mask|=1u<<set;values[set]=v->peakIndex;
    }
    Op8CurrentApplied(o,c,mask,values);
}

/* No perf lock: PoFx may query while a request holds it, and a refusal here is a bugcheck. */
BOOLEAN Op8QueryCurrentPerf(OP8_OWNED *Owner, PPEP_QUERY_CURRENT_COMPONENT_PERF_STATE Query)
{
    OP8_PERF_COMPONENT *state;
    ULONG count, v;
    if (!Owner || !Query || Owner->Index >= OP8_OWN_DEVICES || Query->Component >= Owner->Components ||
        Query->Component >= OP8_MAX_COMPONENTS)
        goto refused;
    state = &g_Perf[Owner->Index][Query->Component];
    count = (ULONG)InterlockedCompareExchange((volatile LONG *)&state->Count, 0, 0);
    if (Query->Set >= count || Query->Set >= OP8_MAX_SETS)
        goto refused;
    v = (ULONG)InterlockedCompareExchange(&g_PerfCurrent[Owner->Index][Query->Component][Query->Set], 0, 0);
    if (state->Sets[Query->Set].Type == PepPerfStateTypeDiscrete)
        Query->StateIndex = v;
    else
        Query->StateValue = v;
    InterlockedIncrement(v == OP8_PSTATE_NONE ? &g_Op8PerfQuery.Unknown : &g_Op8PerfQuery.Answered);
    return TRUE;
refused:
    InterlockedIncrement(&g_Op8PerfQuery.Refused);
    return FALSE;
}

static OP8_PERF_COMPONENT *LockPerf(OP8_OWNED *Owner, ULONG Component)
{
    OP8_PERF_COMPONENT *state;
    if (Owner->Index >= OP8_OWN_DEVICES || Component >= Owner->Components || Component >= RTL_NUMBER_OF(g_Perf[0]))
        return NULL;
    state = &g_Perf[Owner->Index][Component];
    if (InterlockedCompareExchange(&state->Busy, 1, 0) != 0)
        return NULL;
    if (InterlockedCompareExchange(&Owner->Registered, 0, 0) != 1) {
        InterlockedExchange(&state->Busy, 0);
        return NULL;
    }
    return state;
}

static BOOLEAN Op8MatchingSet(const PEP_COMPONENT_PERF_SET *set, const WCHAR *name, ULONG bytes)
{
    if (!set->Name.Buffer || set->Name.Length != bytes || set->Name.MaximumLength < bytes ||
        set->Type != PepPerfStateTypeDiscrete || set->Unit != 0 || !set->Discrete.States || set->Discrete.Count != 2)
        return FALSE;
    return RtlCompareMemory(set->Name.Buffer, name, bytes) == bytes;
}

/* True for the GRAPHICS component with exactly the two known sets. */
static BOOLEAN Op8EmptyActions(OP8_OWNED *o, PPEP_REGISTER_COMPONENT_PERF_STATES r)
{
    static const WCHAR reset[] = L"GRAPHICS_RESET", overrideName[] = L"GRAPHICS_FOOTSWITCH_OVERRIDE";
    PPEP_COMPONENT_PERF_INFO info = r->PerfStateInfo;
    return o->Index == 0 && o->Components == 12 && r->Component == 1 && r->Flags == 6 && info && info->SetCount == 2 &&
           Op8MatchingSet(&info->PerfStateSets[0], reset, sizeof(reset) - sizeof(WCHAR)) &&
           Op8MatchingSet(&info->PerfStateSets[1], overrideName, sizeof(overrideName) - sizeof(WCHAR));
}

/* Replaces all sets of a component, or leaves it without any when one of them is invalid. */
BOOLEAN RegisterPerf(OP8_OWNED *Owner, PPEP_REGISTER_COMPONENT_PERF_STATES Registration)
{
    PPEP_COMPONENT_PERF_INFO info = Registration->PerfStateInfo;
    OP8_PERF_COMPONENT *state;
    OP8_PERF_SET sets[OP8_MAX_SETS] = { 0 };
    ULONG i;

    state = LockPerf(Owner, Registration->Component);
    if (!state)
        return FALSE;
    ULONG c = Registration->Component;
    BOOLEAN display = Owner->Index == 0 && c < 12 && c != 1;
    if (display) {
        RtlZeroMemory(&g_DisplaySlot[c], sizeof(g_DisplaySlot[c]));
        g_DisplaySlot[c].handle = Registration->DeviceHandle;
        InterlockedExchange64(&g_DisplayRequest[c], 0);
    }
    if (!info || !info->SetCount || info->SetCount > OP8_MAX_SETS)
        goto invalid;
    for (i = 0; i < info->SetCount; ++i) {
        const PEP_COMPONENT_PERF_SET *set = &info->PerfStateSets[i];
        sets[i].Type = set->Type;
        if (set->Type == PepPerfStateTypeDiscrete) {
            if (!set->Discrete.Count || !set->Discrete.States)
                goto invalid;
            sets[i].Maximum = set->Discrete.Count - 1;
        } else if (set->Type == PepPerfStateTypeRange) {
            if (set->Range.Minimum > set->Range.Maximum)
                goto invalid;
            sets[i].Minimum = set->Range.Minimum;
            sets[i].Maximum = set->Range.Maximum;
        } else {
            goto invalid;
        }
    }
    if (display && !Op8DisplayRegister(&g_DisplaySlot[c], Owner, Registration))
        goto invalid;
    if (display)
        DisplayPublish(c);
    RtlCopyMemory(state->Sets, sets, sizeof(sets));
    state->Count = info->SetCount;
    state->Defaults = Op8EmptyActions(Owner, Registration);
    state->RequestedMask = 0;
    InterlockedExchange(&Owner->PerfSets[Registration->Component], (LONG)info->SetCount);
    InterlockedExchange(&Owner->PerfLast[Registration->Component], 0);
    Op8CurrentRegistered(Owner, Registration->Component, info, TRUE);
    InterlockedExchange(&state->Busy, 0);
    return TRUE;
invalid:
    if (display)
        InterlockedExchange64(&g_DisplayRequest[c], 0x80);
    if (display) Op8IslandChanged();
    state->Defaults = FALSE;
    state->Count = 0;
    state->RequestedMask = 0;
    InterlockedExchange(&Owner->PerfSets[Registration->Component], 0);
    Op8CurrentRegistered(Owner, Registration->Component, NULL, FALSE);
    InterlockedExchange(&state->Busy, 0);
    return FALSE;
}

/* Records a whole request or nothing. *empty = TRUE when every state in it is complete without a hardware change:
 * the reset set at 0, the override set at 1. Reset state 1 is a pulse on the power domain, so a request with it
 * never qualifies. */
NTSTATUS CapturePerf(OP8_OWNED *Owner, PPEP_REQUEST_COMPONENT_PERF_STATE Request, BOOLEAN *empty)
{
    ULONG i, mask = 0;
    ULONG64 values[OP8_MAX_SETS] = { 0 };
    OP8_PERF_COMPONENT *state;
    NTSTATUS result = STATUS_INVALID_PARAMETER;
    *empty = FALSE;
    PVOID published = InterlockedCompareExchangePointer(&g_Op8PublishedDevice, NULL, NULL);
    if (!Request->PerfRequests || !Request->PerfRequestsCount || Request->PerfRequestsCount > OP8_MAX_SETS)
        return STATUS_INVALID_PARAMETER;
    state = LockPerf(Owner, Request->Component);
    if (!state)
        return STATUS_INVALID_DEVICE_STATE;
    for (i = 0; i < Request->PerfRequestsCount; ++i) {
        const PEP_COMPONENT_PERF_STATE_REQUEST *request = &Request->PerfRequests[i];
        ULONG index = request->Set;
        const OP8_PERF_SET *set;
        if (index >= state->Count || (mask & (1u << index)))
            goto done;
        set = &state->Sets[index];
        values[index] = set->Type == PepPerfStateTypeDiscrete ? request->StateIndex : request->StateValue;
        if (values[index] < set->Minimum || values[index] > set->Maximum)
            goto done;
        mask |= 1u << index;
    }
    if (Owner->Index == 0 && Request->Component < 12 && Request->Component != 1 &&
        !Op8DisplayRequest(&g_DisplaySlot[Request->Component], Owner, Request))
        goto done;
    if (Owner->Index == 0 && Request->Component < 12 && Request->Component != 1)
        DisplayPublish(Request->Component);
    for (i = 0; i < state->Count; ++i)
        if (mask & (1u << i))
            state->Sets[i].Requested = values[i];
    state->RequestedMask |= mask;

    ULONG64 gate = Op8SmmcState();
    if (published && (gate == OP8_SMMC_WAITING || gate == OP8_SMMC_ACCEPTED) && !g_Op8KernelMissing &&
        state->Defaults && Owner->Index == 0 && Request->Component == 1 && Owner->Registered == 1 && g_Op8Registered &&
        g_Op8Features.AcceptDevices && g_Op8GpuSchema == OP8_GPU_SCHEMA_VALID && state->Count == 2 && mask &&
        !(mask & ~3u) && (!(mask & 1u) || values[0] == 0) && (!(mask & 2u) || values[1] == 1) &&
        InterlockedCompareExchangePointer(&g_Op8PublishedDevice, NULL, NULL) == published) {
        *empty = TRUE;
        Op8CurrentApplied(Owner, Request->Component, mask, values);
    }
    result = STATUS_SUCCESS;
done:
    InterlockedExchange(&state->Busy, 0);
    return result;
}
