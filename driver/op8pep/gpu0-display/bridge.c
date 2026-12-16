/* 2026-12-14: Never complete a PoFx request here. */
#include "bridge.h"
static int gpu(DisplayBridge *b,OP8_OWNED *o,PEPHANDLE h)
{
    return o && h && h==b->handle && ((ULONG_PTR)h&255)==1 && ((ULONG_PTR)h>>8) && o->Index==0 && o->Magic==OP8_OWN_MAGIC &&
        o->Components==12 && InterlockedCompareExchange(&o->Registered,0,0)==1;
}
BOOLEAN Op8DisplayRegister(DisplayBridge *b,OP8_OWNED *o,const PEP_REGISTER_COMPONENT_PERF_STATES *r)
{
    if(!b || !r || !gpu(b,o,r->DeviceHandle))return FALSE;
    unsigned c=r->Component;
    const DisplayComponent *d=Op8DisplaySchema(c);
    if(!d)return FALSE;
    b->registered&=~(1u<<c);
    b->state.perf[c].valid=0;
    const PEP_COMPONENT_PERF_INFO *info=r->PerfStateInfo;
    if(!info || info->SetCount!=d->sets)return FALSE;
    for(unsigned j=0;j<d->sets;j++){
        const PEP_COMPONENT_PERF_SET *x=&info->PerfStateSets[j];
        const DisplaySet *s=&d->set[j];
        size_t n=strlen(s->name);
        if(!x->Name.Buffer || x->Name.Length!=n*sizeof(WCHAR) || x->Name.MaximumLength<x->Name.Length ||
           x->Type!=PepPerfStateTypeDiscrete || x->Unit!=s->unit ||
           !x->Discrete.States || x->Discrete.Count!=s->count)return FALSE;
        for(size_t k=0;k<n;k++)if(x->Name.Buffer[k]!=(WCHAR)s->name[k])return FALSE;
        if(s->unit)for(unsigned k=0;k<s->count;k++)
            if(x->Discrete.States[k].Value!=s->value[k])return FALSE;
    }
    b->registered|=1u<<c;
    return TRUE;
}
BOOLEAN Op8DisplayRequest(DisplayBridge *b,OP8_OWNED *o,const PEP_REQUEST_COMPONENT_PERF_STATE *r)
{
    DisplayChange batch[6];
    if(!b || !r || !gpu(b,o,r->DeviceHandle) || r->Component>=12 ||
       !(b->registered&(1u<<r->Component)) || !r->PerfRequests ||
       !r->PerfRequestsCount || r->PerfRequestsCount>6)return FALSE;
    for(unsigned k=0;k<r->PerfRequestsCount;k++){
        batch[k].set=r->PerfRequests[k].Set;
        batch[k].index=r->PerfRequests[k].StateIndex;
    }
    return (BOOLEAN)Op8DisplayCapture(&b->state.perf[r->Component],r->Component,batch,r->PerfRequestsCount);
}

/* 2026-12-14: Caller pins D0, gate and snapshot until return. */
BOOLEAN Op8DisplayWorker(DisplayBridge *b,OP8_OWNED *o,PEPHANDLE h,ULONG64 epoch,ULONG64 snapshot,unsigned drained)
{
    if(!b || !gpu(b,o,h) || (b->registered&DspMdpMask)!=DspMdpMask ||
       Op8DemandSnapshot()!=snapshot)return FALSE;
    return (BOOLEAN)Op8DisplaySync(&b->state,epoch,snapshot,drained);
}
