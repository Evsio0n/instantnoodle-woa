/* 2026-12-14: A board implementation
 * must pin its own resources across BEFORE / AFTER and return cached
 * observations only. No registry, IOCTL or application-supplied limits.
 * All callbacks must be nonblocking at PASSIVE_LEVEL through APC_LEVEL. */
#pragma once
#include "Op8PowerGate.h"
typedef struct {
    uint64_t lifetime;
    uint32_t owned,readable,writable;
    Op8Resources state;
    Op8PowerBudget budget;
} Op8SupplyView;
typedef struct {
    Op8Backend io;
    int (*enter)(void *,uint64_t *);
    int (*snapshot)(void *,uint64_t,Op8SupplyView *);
    void (*leave)(void *,uint64_t);
} Op8SupplyPort;
typedef struct {
    const Op8SupplyPort *port;
    uint64_t token;
    uint32_t failed,initialized;
    Op8SupplyView start;
    Op8SupplyPort bound;
} Op8SupplyLease;
/* 2026-12-14: The provider must keep
 * this binding immutable while pinned. A changed table must never redirect
 * a subsequent read, vote or release to another owner. */
static inline int Op8SamePort(const Op8SupplyPort *a,const Op8SupplyPort *b)
{
    return a && b && a->io.context==b->io.context && a->io.read==b->io.read &&
           a->io.apply==b->io.apply && a->enter==b->enter &&
           a->snapshot==b->snapshot && a->leave==b->leave;
}
static inline int Op8OpenSupply(Op8SupplyLease *lease,const Op8SupplyPort *port)
{
    if(!lease || lease->port || lease->token || lease->failed || lease->initialized)return 0;
    if(!port || !port->io.context || !port->io.read || !port->io.apply ||
       !port->enter || !port->snapshot || !port->leave){lease->failed=Op8NoBackend;return 0;}
    uint64_t token=0;
    lease->bound=*port;
    if(lease->bound.enter(lease->bound.io.context,&token)!=1){lease->failed=Op8OwnershipLost;return 0;}
    if(!token || !Op8SamePort(port,&lease->bound)){
        lease->bound.leave(lease->bound.io.context,token);
        lease->failed=Op8OwnershipLost;return 0;
    }
    lease->port=port;lease->token=token;return 1;
}
static inline void Op8CloseSupply(Op8SupplyLease *lease)
{
    if(!lease || !lease->port)return;
    const Op8SupplyPort *p=&lease->bound;
    uint64_t t=lease->token;
    lease->port=0;lease->token=0;lease->failed|=Op8Stopped;
    p->leave(p->io.context,t);
}
static inline uint32_t Op8ValidateSupplyView(Op8SupplyLease *,Op8SupplyView *,uint32_t);
static inline uint32_t Op8SupplyObserve(Op8SupplyLease *l,Op8SupplyView *v)
{
    if(!l || !v)return Op8NoBackend;
    *v=(Op8SupplyView){0};
    if(l->failed)return l->failed;
    if(!l->port || !l->token)return Op8NoBackend;
    if(!Op8SamePort(l->port,&l->bound))return l->failed=Op8OwnershipLost;
    if(l->bound.snapshot(l->bound.io.context,l->token,v)!=1){
        *v=(Op8SupplyView){0};l->failed=Op8ReadFailed;return l->failed;
    }
    if(!Op8SamePort(l->port,&l->bound)){
        *v=(Op8SupplyView){0};return l->failed=Op8OwnershipLost;
    }
    return Op8ValidateSupplyView(l,v,(1u<<Op8ResourceCount)-1);
}
/* 2026-12-14: A read-only provider must
 * report exactly zero writable bits. Voting still requires all bits. */
static inline uint32_t Op8ValidateSupplyView(Op8SupplyLease *l,Op8SupplyView *v,uint32_t writable)
{
    const uint32_t all=(1u<<Op8ResourceCount)-1;
    if(v->lifetime!=l->token || v->owned!=all)l->failed|=Op8OwnershipLost;
    if(v->readable!=all || v->writable!=writable)l->failed|=Op8NoBackend;
    if(v->state.fault || v->state.clients>7)l->failed|=Op8StateFault;
    Op8Plan expect=Op8MakePlan(v->state.clients);
    for(unsigned i=0;i<Op8ResourceCount;++i)
        if(v->state.committed.refs[i]!=expect.refs[i])l->failed|=Op8StateFault;
    if(l->initialized){
        const Op8PowerBudget *a=&l->start.budget,*b=&v->budget;
        if(a->epoch!=b->epoch || a->covered!=b->covered || a->verified!=b->verified ||
           a->limitMw!=b->limitMw || a->reservedMw!=b->reservedMw ||
           a->expires!=b->expires || a->stamp!=b->stamp ||
           l->start.state.clients!=v->state.clients)l->failed|=Op8GenerationMoved;
        for(unsigned i=0;i<3;i++)if(a->clientMw[i]!=b->clientMw[i])l->failed|=Op8GenerationMoved;
    }
    if(!l->failed && !l->initialized){l->start=*v;l->initialized=1;}
    return l->failed;
}

/* 2026-12-14: Only a serialized worker
 * with an authoritative resource state may switch votes. The pinned provider
 * reports that same committed state until the worker publishes the new one.
 * A diagnostic snapshot or BCM Fill must never call the transition path. */
typedef int (*Op8AdmissionRead)(void *,const Op8SupplyView *,Op8PowerSample *);
typedef struct {
    Op8SupplyLease *lease;
    Op8Resources baseline;
    Op8AdmissionRead read;
    void *source;
} Op8SupplyPoll;
static inline int Op8SupplySample(void *ctx,Op8PowerSample *out)
{
    Op8SupplyPoll *poll=(Op8SupplyPoll *)ctx;
    Op8SupplyView view={0};
    uint32_t denied=Op8SupplyObserve(poll->lease,&view);
    if(!denied){
        if(view.state.clients!=poll->baseline.clients || view.state.fault ||
           poll->baseline.fault)denied|=Op8StateFault;
        for(unsigned k=0;k<Op8ResourceCount;k++)
            if(view.state.committed.refs[k]!=poll->baseline.committed.refs[k])denied|=Op8StateFault;
    }
    if(denied){
        poll->lease->failed|=denied;
        return 0;
    }
    if(poll->read(poll->source,&view,out)!=1)return 0;
    /* Only the lease supplies power limits. Observers supply the current
     * temperature, demand and registration. Refuse a switched callback. */
    out->budget=view.budget;
    if(!Op8SamePort(poll->lease->port,&poll->lease->bound))
        out->thermal.veto|=Op8OwnershipLost;
    return 1;
}
static inline int Op8TransitionSupply(Op8Resources *state,const Op8SupplyPort *port,
                                      Op8AdmissionRead read,void *source,Op8PowerCheck *check)
{
    if(!check)return 0;
    *check=(Op8PowerCheck){0};
    if(!state || state->fault || state->clients>7){check->veto=Op8StateFault;return 0;}
    if(!read){check->veto=Op8ReadFailed;return 0;}
    Op8SupplyLease lease={0};
    if(!Op8OpenSupply(&lease,port)){check->veto=lease.failed;return 0;}
    Op8SupplyPoll poll={&lease,*state,read,source};
    /* 2026-12-14: A tentative rollback
     * fault must not poison the provider's own snapshot while compensating.
     * Publish once, still under the provider pin, after all checks finish. */
    Op8Resources pending=*state;
    int ok=Op8PowerTransition(&pending,&lease.bound.io,Op8SupplySample,&poll,check);
    if(ok)*state=pending;
    else if(pending.fault)state->fault=pending.fault;
    check->veto|=lease.failed;
    Op8CloseSupply(&lease);
    return ok;
}
