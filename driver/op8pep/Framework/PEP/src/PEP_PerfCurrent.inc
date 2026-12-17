/* 2026-12-14:
 * PEP_DPM_QUERY_CURRENT_COMPONENT_PERF_STATE is mandatory once a PEP accepts REGISTER_COMPONENT_PERF_STATES:
 * a FALSE reply is bugcheck 0xA0 (0x605, 0x22) (#16, PopPepCompleteComponentIdleStateChangeActivity queries
 * every set when a component returns to F0). qcpep 39fafcd6 (0x1400B8C10) always answers with the set's
 * current index. That index starts at INIT_PSTATE (else 4095), becomes PREPARE_PSTATE at PREPARE_DEVICE and
 * changes only when a request is applied (0x1400ABBE0). op8pep does the same bookkeeping:
 *   - after a registration whose sets match GxMD, the index is PREPARE (action-free only), else INIT, else 4095;
 *   - it moves only when op8pep itself reports Succeeded=TRUE for a request;
 *   - a request op8pep refuses never moves it, so the answer is never the target of a failed request.
 * ntoskrnl 26100 stores the reply and writes an ETW nominal-change event; it does not index with it, so 4095
 * is safe there, as with qcpep. No hardware is read or changed here. */
static volatile LONG g_PerfCurrent[OP8_OWN_DEVICES][16][OP8_MAX_SETS];
typedef struct _OP8_PERF_QUERY_STATS {
    volatile LONG Answered, Unknown, Refused, Seeded, Applied;
} OP8_PERF_QUERY_STATS;
OP8_PERF_QUERY_STATS g_Op8PerfQuery;

/* Called with the component's perf lock held, after RegisterPerf decided (ok) or failed (!ok). */
static VOID Op8CurrentRegistered(OP8_OWNED *Owner,ULONG Component,PPEP_COMPONENT_PERF_INFO Info,BOOLEAN Ok)
{
    ULONG s,seeded=0;
    if(Owner->Index>=OP8_OWN_DEVICES || Component>=16)return;
    for(s=0;s<OP8_MAX_SETS;s++){
        ULONG v=OP8_PSTATE_NONE;
        if(Ok && Owner->Index==0 && Component<12 && Info && s<Info->SetCount &&
           InterlockedCompareExchange(&g_Op8GpuPstateReady,0,0)==1){
            const OP8_GPU_PSTATE *acpi=&g_Op8GpuPstate[Component];
            const PEP_COMPONENT_PERF_SET *set=&Info->PerfStateSets[s];
            /* qcpep 0x20 (0x1400B3C30) requires the same set count and types as its ACPI record. */
            if(Info->SetCount==acpi->Sets && s<OP8_GPU_PSTATE_SETS && set->Type==PepPerfStateTypeDiscrete &&
               set->Discrete.Count==acpi->Set[s].States){
                v=acpi->Set[s].Prepare!=OP8_PSTATE_NONE?acpi->Set[s].Prepare:acpi->Set[s].Init;
                if(v>=acpi->Set[s].States)v=OP8_PSTATE_NONE;
            }
        }
        if(v!=OP8_PSTATE_NONE)seeded++;
        InterlockedExchange(&g_PerfCurrent[Owner->Index][Component][s],(LONG)v);
    }
    if(seeded)InterlockedAdd(&g_Op8PerfQuery.Seeded,(LONG)seeded);
}

/* Called with the perf lock held, only where op8pep reports Succeeded=TRUE for the whole request. */
static VOID Op8CurrentApplied(OP8_OWNED *Owner,ULONG Component,ULONG Mask,const ULONG64 *Values)
{
    ULONG s;
    if(Owner->Index>=OP8_OWN_DEVICES || Component>=16)return;
    for(s=0;s<OP8_MAX_SETS;s++)
        if((Mask&(1u<<s)) && Values[s]<OP8_PSTATE_NONE){
            InterlockedExchange(&g_PerfCurrent[Owner->Index][Component][s],(LONG)Values[s]);
            InterlockedIncrement(&g_Op8PerfQuery.Applied);
        }
}

/* No perf lock: PoFx may query while a request holds it, and a refusal here is a bugcheck. */
static BOOLEAN Op8QueryCurrentStock(OP8_OWNED *Owner,PPEP_QUERY_CURRENT_COMPONENT_PERF_STATE Query)
{
    OP8_PERF_COMPONENT *state;
    ULONG count,v;
    if(!Owner || !Query || Owner->Index>=OP8_OWN_DEVICES || Query->Component>=Owner->Components ||
       Query->Component>=16)
        goto refused;
    state=&g_Perf[Owner->Index][Query->Component];
    count=(ULONG)InterlockedCompareExchange((volatile LONG *)&state->Count,0,0);
    if(Query->Set>=count || Query->Set>=OP8_MAX_SETS)
        goto refused;
    v=(ULONG)InterlockedCompareExchange(&g_PerfCurrent[Owner->Index][Query->Component][Query->Set],0,0);
    if(state->Sets[Query->Set].Type==PepPerfStateTypeDiscrete)
        Query->StateIndex=v;
    else
        Query->StateValue=v;
    InterlockedIncrement(v==OP8_PSTATE_NONE?&g_Op8PerfQuery.Unknown:&g_Op8PerfQuery.Answered);
    return TRUE;
refused:
    /* qcpep bugchecks 0x14E for these; PoFx never sends them for a set it registered. */
    InterlockedIncrement(&g_Op8PerfQuery.Refused);
    return FALSE;
}
