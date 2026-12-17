/* 2026-12-12:
 * WDK 26100 pepfx.h, IN2010 PoFx rundown. Capture whole requests without
 * treating a requested state as evidence of an applied hardware transition. */
/* 2026-12-14: Only the native build may
 * complete G1MD defaults. Neither empty action contains a hardware change.
 * Reset index 1 is a pulse. It and every mixed batch containing it fail. */
#if defined(OP8_GRAPHICS_DEFAULTS) && !defined(OP8_NATIVE_QCOM2519)
#error Default completion requires isolated native ownership
#endif
#ifdef OP8_DISPLAY_CAPTURE
/* 2026-12-14: Per-component capture only.
 * The existing perf lock serializes the corresponding slot. No hardware owner. */
#include "bridge.h"
static DisplayBridge g_DisplaySlot[12];
/* 2026-12-14: Publish one atomic
 * record per component so a diagnostic reader never contends with PoFx. */
static volatile LONG64 g_DisplayRequest[12];
static VOID DisplayPublish(ULONG c)
{
    DisplayPerf *p=&g_DisplaySlot[c].state.perf[c];
    ULONG64 word=0x40u | p->valid;
    for(unsigned i=0;i<6;i++){
        if(!(p->valid&(1u<<i)))continue;
        if(p->index[i]>255){word=0x80u;break;}
        word|=((ULONG64)p->index[i])<<(8u+8u*i);
    }
    InterlockedExchange64(&g_DisplayRequest[c],(LONG64)word);
}
#endif
#define OP8_MAX_SETS 8
typedef struct {
    PEP_PERF_STATE_TYPE Type;
    ULONG64 Minimum, Maximum;
    ULONG64 Requested;
} OP8_PERF_SET;

typedef struct {
    volatile LONG Busy;
    ULONG Count;
    ULONG RequestedMask;
#ifdef OP8_GRAPHICS_DEFAULTS
    BOOLEAN Defaults;
    /* 2026-12-14: Only
     * completed logical no-action states. Never expose requested clocks or votes. */
    ULONG CompletedDefaults;
    PVOID PublishedBy;
    ULONG64 CompletedGate, CompletedEpoch;
#endif
    OP8_PERF_SET Sets[OP8_MAX_SETS];
} OP8_PERF_COMPONENT;

static OP8_PERF_COMPONENT g_Perf[OP8_OWN_DEVICES][16];
#ifdef OP8_PERF_QUERY_STOCK
#include "PEP_PerfCurrent.inc"
#endif

static OP8_PERF_COMPONENT *LockPerf(OP8_OWNED *Owner, ULONG Component)
{
    OP8_PERF_COMPONENT *state;
    if (Owner->Index >= OP8_OWN_DEVICES || Component >= Owner->Components ||
        Component >= RTL_NUMBER_OF(g_Perf[0]))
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

#ifdef OP8_GRAPHICS_DEFAULTS
static BOOLEAN Op8MatchingSet(const PEP_COMPONENT_PERF_SET *set,const WCHAR *name,ULONG bytes)
{
    if(!set->Name.Buffer || set->Name.Length!=bytes || set->Name.MaximumLength<bytes ||
       set->Type!=PepPerfStateTypeDiscrete || set->Unit!=0 ||
       !set->Discrete.States || set->Discrete.Count!=2)return FALSE;
    return RtlCompareMemory(set->Name.Buffer,name,bytes)==bytes;
}
static BOOLEAN Op8DefaultContract(OP8_OWNED *o,PPEP_REGISTER_COMPONENT_PERF_STATES r)
{
    static const WCHAR reset[]=L"GRAPHICS_RESET",overrideName[]=L"GRAPHICS_FOOTSWITCH_OVERRIDE";
    PPEP_COMPONENT_PERF_INFO info=r->PerfStateInfo;
    return o->Index==0 && o->Components==12 && r->Component==1 && r->Flags==6 &&
        info && info->SetCount==2 &&
        Op8MatchingSet(&info->PerfStateSets[0],reset,sizeof(reset)-sizeof(WCHAR)) &&
        Op8MatchingSet(&info->PerfStateSets[1],overrideName,sizeof(overrideName)-sizeof(WCHAR));
}
#endif

static BOOLEAN RegisterPerf(OP8_OWNED *Owner, PPEP_REGISTER_COMPONENT_PERF_STATES Registration)
{
    PPEP_COMPONENT_PERF_INFO info = Registration->PerfStateInfo;
    OP8_PERF_COMPONENT *state;
    OP8_PERF_SET sets[OP8_MAX_SETS] = {0};
    ULONG i;
    /* 2026-12-14: One interval
     * covers validation and publication, including a failed replacement. */
    state = LockPerf(Owner, Registration->Component);
    if (!state)return FALSE;
#ifdef OP8_DISPLAY_CAPTURE
    ULONG c=Registration->Component;
    BOOLEAN display=Owner->Index==0 && c<12 && c!=1;
    if(display){
        RtlZeroMemory(&g_DisplaySlot[c],sizeof(g_DisplaySlot[c]));
        g_DisplaySlot[c].handle=Registration->DeviceHandle;
        InterlockedExchange64(&g_DisplayRequest[c],0);
    }
#endif
#ifdef OP8_GRAPHICS_DEFAULTS
    state->CompletedDefaults=0;
    state->PublishedBy=NULL;
#endif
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
#ifdef OP8_DISPLAY_CAPTURE
    if(display && !Op8DisplayRegister(&g_DisplaySlot[c],Owner,Registration))goto invalid;
    if(display)DisplayPublish(c);
#endif
    RtlCopyMemory(state->Sets, sets, sizeof(sets));
    state->Count = info->SetCount;
#ifdef OP8_GRAPHICS_DEFAULTS
    state->Defaults=Op8DefaultContract(Owner,Registration);
#endif
    state->RequestedMask = 0;
    InterlockedExchange(&Owner->PerfSets[Registration->Component], (LONG)info->SetCount);
    InterlockedExchange(&Owner->PerfLast[Registration->Component], 0);
#ifdef OP8_PERF_QUERY_STOCK
    Op8CurrentRegistered(Owner,Registration->Component,info,TRUE);
#endif
    InterlockedExchange(&state->Busy, 0);
    return TRUE;
invalid:
#ifdef OP8_DISPLAY_CAPTURE
    if(display)InterlockedExchange64(&g_DisplayRequest[c],0x80);
#endif
#ifdef OP8_GRAPHICS_DEFAULTS
    state->Defaults=FALSE;
    state->Count=0;
    state->RequestedMask=0;
    InterlockedExchange(&Owner->PerfSets[Registration->Component],0);
#endif
#ifdef OP8_PERF_QUERY_STOCK
    Op8CurrentRegistered(Owner,Registration->Component,NULL,FALSE);
#endif
    InterlockedExchange(&state->Busy,0);
    return FALSE;
}

#ifdef OP8_GRAPHICS_DEFAULTS
static NTSTATUS CapturePerf(OP8_OWNED *Owner, PPEP_REQUEST_COMPONENT_PERF_STATE Request,BOOLEAN *empty)
#else
static NTSTATUS CapturePerf(OP8_OWNED *Owner, PPEP_REQUEST_COMPONENT_PERF_STATE Request)
#endif
{
    ULONG i, mask = 0;
    ULONG64 values[OP8_MAX_SETS] = {0};
    OP8_PERF_COMPONENT *state;
    NTSTATUS result = STATUS_INVALID_PARAMETER;
#ifdef OP8_GRAPHICS_DEFAULTS
    *empty=FALSE;
    ULONG64 epoch=0;
#ifdef OP8_BOARD_OWNER
    epoch=Op8ResetEpoch();
#endif
    PVOID published=InterlockedCompareExchangePointer(&g_Op8DefaultDevice,NULL,NULL);
#endif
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
#ifdef OP8_DISPLAY_CAPTURE
    if(Owner->Index==0 && Request->Component<12 && Request->Component!=1 &&
       !Op8DisplayRequest(&g_DisplaySlot[Request->Component],Owner,Request))goto done;
    if(Owner->Index==0 && Request->Component<12 && Request->Component!=1)
        DisplayPublish(Request->Component);
#endif
    for (i = 0; i < state->Count; ++i)
        if (mask & (1u << i))
            state->Sets[i].Requested = values[i];
    state->RequestedMask |= mask;
#ifdef OP8_GRAPHICS_DEFAULTS
    /* 2026-12-14: A closed, rejected
     * or replaced publication cannot complete an earlier batch. */
    ULONG64 gate=Op8SmmcState();
#ifdef OP8_BOARD_OWNER
    /* 2026-12-14: Only validated
     * GRAPHICS_RESET index 1 invalidates. Index 0 never clears it. */
    if(state->Defaults && Owner->Index==0 && Request->Component==1 &&
       (mask&1u) && values[0]==1)Op8ResetReject();
    if((epoch&1) || epoch!=Op8ResetEpoch())goto recorded;
#endif
    if(published && (gate==0x100000001ULL || gate==0x100000002ULL) &&
       !g_Op8KernelMissing && state->Defaults && Owner->Index==0 && Request->Component==1 &&
       Owner->Registered==1 && g_Op8Registered && g_Op8Features.AcceptDevices &&
       g_Op8GpuSchema==OP8_GPU_SCHEMA_VALID && state->Count==2 && mask && !(mask&~3u) &&
       (!(mask&1u) || values[0]==0) && (!(mask&2u) || values[1]==1) &&
       InterlockedCompareExchangePointer(&g_Op8DefaultDevice,NULL,NULL)==published)
    {
        if(state->PublishedBy!=published || state->CompletedGate!=gate || state->CompletedEpoch!=epoch)
            state->CompletedDefaults=0;
        state->PublishedBy=published;
        state->CompletedGate=gate;
        state->CompletedEpoch=epoch;
        state->CompletedDefaults|=mask;
        *empty=TRUE;
#ifdef OP8_PERF_QUERY_STOCK
        /* 2026-12-14: The only path where op8pep reports Succeeded=TRUE. */
        Op8CurrentApplied(Owner,Request->Component,mask,values);
#endif
    }
#ifdef OP8_BOARD_OWNER
recorded:
#endif
#endif
    result = STATUS_SUCCESS;
done:
#ifdef OP8_GRAPHICS_DEFAULTS
    if(!*empty)state->CompletedDefaults=0;
#endif
    InterlockedExchange(&state->Busy, 0);
    return result;
}

#if defined(OP8_GRAPHICS_DEFAULTS) && !defined(OP8_PERF_QUERY_STOCK)
/* 2026-12-14: WDK 26100 pepfx.h.
 * #2340 G1MD sets describe reset and override policy, not measured rail state.
 * Never answer from the default schema alone or from the last attempted request. */
static BOOLEAN QueryCompletedDefault(OP8_OWNED *owner,PPEP_QUERY_CURRENT_COMPONENT_PERF_STATE q)
{
    if(!owner || !q || owner->Index || owner->Components!=12 || q->Component!=1 || q->Set>=2)
        return FALSE;
    OP8_PERF_COMPONENT *s=LockPerf(owner,q->Component);
    if(!s)return FALSE;
    ULONG64 epoch=0;
#ifdef OP8_BOARD_OWNER
    epoch=Op8ResetEpoch();
#endif
    BOOLEAN ok=FALSE;
    if(s->Defaults && s->Count==2 && (s->CompletedDefaults&(1u<<q->Set)) &&
       s->PublishedBy && s->CompletedEpoch==epoch && !(epoch&1) &&
       (s->CompletedGate==0x100000001ULL || s->CompletedGate==0x100000002ULL) &&
       s->CompletedGate==Op8SmmcState() && !g_Op8KernelMissing && g_Op8Registered==1 &&
       g_Op8Features.AcceptDevices==1 && g_Op8GpuSchema==OP8_GPU_SCHEMA_VALID &&
       InterlockedCompareExchangePointer(&g_Op8DefaultDevice,NULL,NULL)==s->PublishedBy){
        q->StateIndex=q->Set==0?0:1;
        ok=TRUE;
    }
    InterlockedExchange(&s->Busy,0);
    return ok;
}
#endif
