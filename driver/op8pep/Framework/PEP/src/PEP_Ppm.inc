/* 2026-12-13:
 * Shared EPSS domains, not independent CPU registers. All callbacks and the
 * table remain resident for plugin lifetime. No polling loops or allocation.
 * No policy is inferred from CPPC placement or an installed governor. */
#include "../../../epss/epss-ppm.c"
#include "../../../inc/Op8EpssPort.h"

typedef struct {
    volatile LONG lock;
    BOOLEAN pending;
    OP8_CPU_CHOICE choice;
    ULONG submitted,confirmed;
} OP8_CPU_DOMAIN;
static OP8_CPU_DOMAIN CpuDomains[3];
static volatile LONG CpuOwner[8],CpuEnabled;
static const OP8_CPU_PROVIDER *CpuProvider;
static BOOLEAN CpuActive(VOID)
{
    return InterlockedCompareExchange(&CpuEnabled,0,0)==1;
}
#ifdef OP8_EPSS_TRANSPORT
#include "PEP_EpssGate.inc"
#endif
VOID Op8PpmStop(VOID)
{
    InterlockedExchange(&CpuEnabled,-1);
#ifdef OP8_EPSS_TRANSPORT
    EpssClose();
#endif
}
/* A CPU UID is accepted only after the board owner has validated firmware
 * topology and supplied an exclusive, generation-bound transport. */
static BOOLEAN CpuSample(ULONG k,OP8_CPU_SAMPLE *s,ULONG *l)
{
    const OP8_CPU_PROVIDER *p=CpuProvider;
    *l=MAXULONG;
    RtlZeroMemory(s,sizeof(*s));
    return p && p->Sample(p->context,k,s,l)==STATUS_SUCCESS && s->epoch==p->epoch &&
        Op8CpuAdmission(s,k,p->table->Domain[k].Count)==STATUS_SUCCESS;
}
/* 2026-12-13: Use only XO rows
 * when validating nominal and nonlinear limits. No fallback for unknown PLL. */
static BOOLEAN CpuCapabilities(const OP8_CPU_PROVIDER *p,ULONG cpu,PEP_PPM_QUERY_PERF_CAPABILITIES *out)
{
    IN2010_EPSS_TOPOLOGY top;
    if(!NT_SUCCESS(Op8CpuDomain(p->table,cpu,&top)))return FALSE;
    const IN2010_EPSS_DOMAIN *t=&p->table->Domain[top.DomainId];
    const IN2010_EPSS_THRESHOLDS *v=&p->bounds[top.DomainId].limits;
    ULONG low=top.DomainId?0:1;
    BOOLEAN nominal=FALSE,knee=FALSE;
    for(ULONG i=low;i<t->Count;i++){
        if(v->NominalKHz==t->FrequencyKHz[i])nominal=TRUE;
        if(v->LowestNonlinearKHz==t->FrequencyKHz[i])knee=TRUE;
    }
    if(!nominal || !knee || v->NominalKHz<v->LowestNonlinearKHz)return FALSE;
    PEP_PPM_QUERY_PERF_CAPABILITIES c={t->FrequencyKHz[t->Count-1],
        v->NominalKHz,v->LowestNonlinearKHz,t->FrequencyKHz[low],top.DomainId,top.DomainMembers};
    *out=c;return TRUE;
}
NTSTATUS Op8PpmBind(const OP8_CPU_PROVIDER *p)
{
    static const ULONG leaders[3]={0,4,7};
    if(g_Op8Registered || !g_Op8Features.AcceptDevices || !p || !p->table || !p->epoch || !p->Sample || !p->Submit ||
       InterlockedCompareExchange(&CpuEnabled,2,0)!=0)return STATUS_INVALID_DEVICE_STATE;
    CpuProvider=p;
    for(ULONG k=0;k<3;k++){
        PEP_PPM_QUERY_PERF_CAPABILITIES c;
        OP8_CPU_SAMPLE s;
        const OP8_CPU_BOUNDS *b=&p->bounds[k];
        ULONG l;
        if(!b->latency100ns || !b->overhead100ns ||
           !CpuCapabilities(p,leaders[k],&c) ||
           (!k && b->limits.LowestNonlinearKHz<p->table->Domain[0].FrequencyKHz[1]) ||
           !CpuSample(k,&s,&l) || (!k && !s.requestRow) ||
           p->table->Domain[k].FrequencyKHz[s.requestRow]!=l*19200ULL){
            Op8PpmStop();return STATUS_DEVICE_NOT_READY;
        }
    }
    return InterlockedCompareExchange(&CpuEnabled,1,2)==2?STATUS_SUCCESS:STATUS_INVALID_DEVICE_STATE;
}
static ULONG CpuId(PCUNICODE_STRING id)
{
    static const WCHAR prefix[]=L"\\_SB.CPU";
    if(!id || !id->Buffer || id->Length!=sizeof(prefix) || id->MaximumLength<id->Length)return 8;
    for(ULONG i=0;i<RTL_NUMBER_OF(prefix)-1;i++)if(id->Buffer[i]!=prefix[i])return 8;
    WCHAR n=id->Buffer[RTL_NUMBER_OF(prefix)-1];
    return n>=L'0' && n<=L'7'?(ULONG)(n-L'0'):8;
}
static ULONG CpuIndex(PEPHANDLE h)
{
    for(ULONG i=0;i<8;i++)if(h==(PEPHANDLE)&CpuOwner[i] &&
        InterlockedCompareExchange(&CpuOwner[i],0,0)==2)return i;
    return 8;
}
BOOLEAN Op8CpuDevice(ULONG n,PVOID data)
{
    ULONG cpu;
    if(!data || !CpuActive())return FALSE;
    switch(n){
    case PEP_DPM_PREPARE_DEVICE:{
        PPEP_PREPARE_DEVICE r=data;cpu=CpuId(r->DeviceId);if(cpu>=8)return FALSE;
        r->DeviceAccepted=InterlockedCompareExchange(&CpuOwner[cpu],1,0)==0;
        return TRUE;
    }
    case PEP_DPM_ABANDON_DEVICE:{
        PPEP_ABANDON_DEVICE r=data;cpu=CpuId(r->DeviceId);if(cpu>=8)return FALSE;
        r->DeviceAccepted=InterlockedCompareExchange(&CpuOwner[cpu],0,1)==1;
        return TRUE;
    }
    case PEP_DPM_REGISTER_DEVICE:{
        PPEP_REGISTER_DEVICE_V2 r=data;cpu=CpuId(r->DeviceId);if(cpu>=8)return FALSE;
        r->DeviceAccepted=PepDeviceNotAccepted;r->DeviceHandle=NULL;
        if(!r->Register || !r->KernelHandle || r->Register->ComponentCount>1)return TRUE;
        if(r->Register->ComponentCount){
            PPEP_COMPONENT_V2 c=r->Register->Components[0];
            if(!c || c->Flags || c->DeepestWakeableIdleState || c->IdleStateCount!=1 || !c->IdleStates)return TRUE;
        }
        if(InterlockedCompareExchange(&CpuOwner[cpu],2,1)==1){
            r->DeviceHandle=(PEPHANDLE)&CpuOwner[cpu];r->DeviceAccepted=PepDeviceAccepted;
        }
        return TRUE;
    }
    case PEP_DPM_UNREGISTER_DEVICE:
        cpu=CpuIndex(((PPEP_UNREGISTER_DEVICE)data)->DeviceHandle);
        if(cpu>=8)return FALSE;
        Op8PpmStop();InterlockedExchange(&CpuOwner[cpu],3);return TRUE;
    default:return FALSE;
    }
}
/* PERF_CHECK_COMPLETE ends an OS evaluation. It is not hardware feedback. */
static BOOLEAN CpuVerifyPending(ULONG k,OP8_CPU_DOMAIN *d)
{
    OP8_CPU_SAMPLE s;ULONG l;
    if(!d->pending)return TRUE;
    if(!CpuSample(k,&s,&l))return FALSE;
    NTSTATUS rc=Op8CpuVerify(CpuProvider->table,k==0?0:k==1?4:7,&d->choice,&s,l,TRUE);
    if(rc==STATUS_SUCCESS){d->pending=FALSE;d->confirmed++;return TRUE;}
    return rc==STATUS_DEVICE_NOT_READY && s.now<d->choice.expiry;
}
static BOOLEAN CpuRequest(ULONG cpu,ULONG n,PVOID data,ULONG k)
{
    const OP8_CPU_PROVIDER *p=CpuProvider;
    OP8_CPU_DOMAIN *d=&CpuDomains[k];
    OP8_CPU_SAMPLE s;ULONG l;
    if(!CpuVerifyPending(k,d)){Op8PpmStop();return FALSE;}
    if(n==PEP_NOTIFY_PPM_PERF_CHECK_COMPLETE)return TRUE;
    if(d->pending)return FALSE;
    if(!CpuSample(k,&s,&l)){Op8PpmStop();return FALSE;}
    const IN2010_EPSS_DOMAIN *t=&p->table->Domain[k];
    ULONG low=k?0:1;
    if(s.requestRow<low || s.capRow<low || t->FrequencyKHz[s.requestRow]!=l*19200ULL)return FALSE;
    if(n==PEP_NOTIFY_PPM_PERF_CONSTRAINTS){
        PPEP_PPM_PERF_CONSTRAINTS constraints=data;
        constraints->GuaranteedPerformanceLimit=min(p->bounds[k].limits.NominalKHz,t->FrequencyKHz[s.capRow]);
        constraints->LimitReasons=s.capRow+1<t->Count?PERFORMANCE_LIMIT_POWER:0;
        return TRUE;
    }
    OP8_CPU_CHOICE choice;
    NTSTATUS status;
    if(n==PEP_NOTIFY_PPM_PERF_SET_STATE){
        PPEP_PPM_PERF_SET_STATE r=data;
        if(r->MinimumPerformanceState>=t->Count-low)return FALSE;
        status=Op8CpuChooseState(p->table,cpu,&s,r,&choice);
    }else{
        PPEP_PPM_PERF_SET r=data;
        if(r->MinimumPerformance<t->FrequencyKHz[low])return FALSE;
        status=Op8CpuChoose(p->table,cpu,&s,r,&choice);
    }
    if(status!=STATUS_SUCCESS)return FALSE;
    if(!CpuSample(k,&s,&l)){Op8PpmStop();return FALSE;}
    if(!CpuActive() || CpuIndex((PEPHANDLE)&CpuOwner[cpu])!=cpu ||
       t->FrequencyKHz[s.requestRow]!=l*19200ULL ||
       !NT_SUCCESS(Op8CpuVerify(p->table,cpu,&choice,&s,l,FALSE)))return FALSE;
    if(choice.oldRow==choice.targetRow)return TRUE;
    /* Do not extend the original budget expiry or wrap the deadline. */
    choice.start=s.now;
    if(s.until<choice.expiry)choice.expiry=s.until;
    if(choice.expiry-choice.start>p->bounds[k].latency100ns)
        choice.expiry=choice.start+p->bounds[k].latency100ns;
    if(p->Submit(p->context,&choice)!=STATUS_SUCCESS){Op8PpmStop();return FALSE;}
    d->choice=choice;d->submitted++;d->pending=TRUE;
    return TRUE;
}
static PEPCALLBACKNOTIFYPPM Op8PpmNotify;
static BOOLEAN Op8PpmNotify(PEPHANDLE handle,ULONG n,PVOID data)
{
    if(!CpuActive() || !data)return FALSE;
    if(n==PEP_NOTIFY_PPM_PERF_CHECK_COMPLETE){
        ULONG target=handle?CpuIndex(handle):8;
        if(handle && target==8)return FALSE;
        ULONG domain=target<4?0:target<7?1:2;
        BOOLEAN ok=TRUE;
        for(ULONG i=0;i<3;i++){
            if(handle && i!=domain)continue;
            OP8_CPU_DOMAIN *d=&CpuDomains[i];
            if(InterlockedCompareExchange(&d->lock,1,0)!=0){ok=FALSE;continue;}
            if(!CpuRequest(0,n,data,i))ok=FALSE;
            InterlockedExchange(&d->lock,0);
        }
        return ok;
    }
    ULONG cpu=CpuIndex(handle);
    if(cpu>=8)return FALSE;
    ULONG k=cpu<4?0:cpu<7?1:2;
    const OP8_CPU_PROVIDER *p=CpuProvider;
    const IN2010_EPSS_DOMAIN *t=&p->table->Domain[k];
    ULONG visible=t->Count-(k?0u:1u);
    switch(n){
    case PEP_NOTIFY_PPM_QUERY_CAPABILITIES:{
        PPEP_PPM_QUERY_CAPABILITIES q=data;
        RtlZeroMemory(q,sizeof(*q));q->PerformanceStatesSupported=TRUE;
        q->DiscretePerformanceStateCount=(UCHAR)visible;return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_DOMAIN_INFO:{
        PPEP_PPM_QUERY_DOMAIN_INFO q=data;
        RtlZeroMemory(q,sizeof(*q));q->DomainId=k;
        q->CoordinationType=PROCESSOR_DOMAIN_COORDINATION_SW_ANY;
        q->WorstCaseTransitionLatency=p->bounds[k].latency100ns;
        q->WorstCaseTransitionOverhead=p->bounds[k].overhead100ns;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_DISCRETE_PERF_STATES:{
        PPEP_PPM_QUERY_DISCRETE_PERF_STATES q=data;
        if(!q->States || q->Count!=visible)return FALSE;
        for(ULONG i=0;i<visible;i++){
            PEP_PROCESSOR_PERF_STATE *st=&q->States[i];
            RtlZeroMemory(st,sizeof(*st));st->Performance=t->FrequencyKHz[t->Count-1-i];
            st->Frequency=(st->Performance+500)/1000;
        }
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_PERF_CAPABILITIES:{
        PPEP_PPM_QUERY_PERF_CAPABILITIES q=data;
        return CpuCapabilities(p,cpu,q);
    }
    case PEP_NOTIFY_PPM_PERF_SET:case PEP_NOTIFY_PPM_PERF_SET_STATE:case PEP_NOTIFY_PPM_PERF_CONSTRAINTS:{
        OP8_CPU_DOMAIN *d=&CpuDomains[k];
        if(InterlockedCompareExchange(&d->lock,1,0)!=0)return FALSE;
        BOOLEAN ok=CpuRequest(cpu,n,data,k);
        InterlockedExchange(&d->lock,0);
        return ok;
    }
    case PEP_NOTIFY_PPM_QUERY_PERF_EPP_SUPPORT:
        ((PPEP_PPM_QUERY_PERF_EPP_SUPPORT)data)->EnergyPerformancePreferenceSupported=FALSE;
        return TRUE;
    case PEP_NOTIFY_PPM_QUERY_AUTONOMOUS_SUPPORT:
        ((PPEP_PPM_QUERY_PERF_AUTONOMOUS_SUPPORT)data)->AutonomousCapability=PROCESSOR_AUTONOMOUS_CAPABILITY_UNSUPPORTED;
        return TRUE;
    default:return FALSE;
    }
}
