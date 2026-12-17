/* 2026-12-13: IN2010 independent resource votes.
 * Only a serialized worker may reconcile snapshots. No register access here. */
#pragma once
#include <stdint.h>
#include "Op8GmuRate.h"
enum Op8Resource {
    MmuTcu, GpuSmmuDomain, GpuSmmuClock, CxDomain, GpuCxo, DdrAxi,
    GmuClock, GfxMemnoc, GmuRate, GpuCfgAhb, GpuSnocDvm, GpuCcAhb, Op8ResourceCount
};
enum { Op8Graphics=1, Op8AppsMmu=2, Op8GpuMmu=4 };
typedef struct {uint32_t refs[Op8ResourceCount];} Op8Plan;
typedef struct {Op8Plan committed; uint32_t clients, fault;} Op8Resources;
typedef int (*Op8Read)(void *,unsigned,uint32_t *);
typedef int (*Op8Apply)(void *,unsigned,uint32_t);
typedef struct {void *context; Op8Read read; Op8Apply apply;} Op8Backend;
/* 2026-12-14: Keep the nine direct
 * requests in the V1 ABI. Never use this compact view for switching. */
typedef struct {uint32_t refs[9];} Op8RequestsV1;
static inline Op8RequestsV1 Op8DirectRequests(uint32_t clients)
{
    Op8RequestsV1 plan={{0}};
    unsigned gpu=clients&Op8Graphics;
    plan.refs[MmuTcu]=gpu+!!(clients&Op8AppsMmu);
    plan.refs[GpuSmmuDomain]=plan.refs[GpuSmmuClock]=gpu+!!(clients&Op8GpuMmu);
    for(unsigned i=CxDomain;i<=GmuRate;i++)plan.refs[i]=gpu;
    return plan;
}
/* 2026-12-14: IN2010 kgsl_smmu:
 * vdd-supply points to gpu_cx_gdsc. Its three clocks are MEMNOC,
 * SNOC_DVM and GPU_CC_AHB. CFG_AHB must precede GPUCC access.
 * Retain these prerequisites even when MMU1 enters before GRAPHICS.
 * These are relative requests, not authority to release firmware holds. */
/* 2026-12-14: V1 is a legacy total
 * that includes GRAPHICS safety references. The D image's G1MD and SMMC
 * declare different direct owners. A bit is one logical reason, never a
 * physical clock vote, an observed NPA client or a UEFI hold. */
typedef struct {
    uint32_t direct[Op8ResourceCount],protect[Op8ResourceCount];
} Op8VoteSources;
static inline Op8VoteSources Op8SourcesFor(uint32_t clients)
{
    Op8VoteSources x={{0},{0}};
    uint32_t gpu=clients&Op8Graphics,mmu=clients&Op8GpuMmu;
    x.direct[MmuTcu]=clients&Op8AppsMmu;
    x.direct[GpuSmmuDomain]=x.direct[GpuSmmuClock]=mmu;
    for(unsigned i=CxDomain;i<=GmuRate;i++)x.direct[i]=gpu;
    x.protect[MmuTcu]=x.protect[GpuSmmuDomain]=x.protect[GpuSmmuClock]=gpu;
    x.protect[CxDomain]=x.protect[GfxMemnoc]=mmu;
    x.protect[GpuCfgAhb]=x.protect[GpuSnocDvm]=x.protect[GpuCcAhb]=gpu|mmu;
    return x;
}
static inline Op8Plan Op8MakePlan(uint32_t clients)
{
    Op8VoteSources x=Op8SourcesFor(clients);
    Op8Plan p={{0}};
    for(unsigned i=0;i<Op8ResourceCount;i++){
        uint32_t bits=x.direct[i]|x.protect[i];
        p.refs[i]=(bits&1u)+((bits>>1)&1u)+((bits>>2)&1u);
    }
    return p;
}
/* 2026-12-14: Resource identifiers are
 * not an execution order. Reverse only the acquired dependency order. */
static const unsigned Op8AcquireOrder[]={
    MmuTcu, GpuCfgAhb, CxDomain, GpuCxo, DdrAxi, GmuClock,
    GfxMemnoc, GpuSnocDvm, GpuCcAhb, GpuSmmuDomain, GpuSmmuClock, GmuRate
};
_Static_assert(sizeof(Op8AcquireOrder)/sizeof(Op8AcquireOrder[0])==Op8ResourceCount,"resource order");
static inline int Op8DependenciesValid(const Op8Plan *p)
{
    const uint32_t *v=p->refs;
    if(v[CxDomain] && !v[GpuCfgAhb])return 0;
    if((v[GfxMemnoc] || v[GpuSnocDvm] || v[GpuCcAhb] || v[GpuCxo] ||
        v[DdrAxi] || v[GmuClock] || v[GpuSmmuDomain]) && !v[CxDomain])return 0;
    if(v[GpuSmmuClock] && (!v[GpuSmmuDomain] || !v[GfxMemnoc] ||
        !v[GpuSnocDvm] || !v[GpuCcAhb]))return 0;
    if(v[GmuRate] && (!v[GmuClock] || !v[GpuCxo] || !v[DdrAxi] ||
        !v[GpuSmmuClock] || !v[MmuTcu]))return 0;
    return 1;
}
static inline int Op8CanChange(const Op8Plan *current,unsigned id,uint32_t refs)
{
    Op8Plan candidate=*current;
    candidate.refs[id]=refs;
    return Op8DependenciesValid(&candidate);
}
/* Only relative votes owned by this client. Never alter another client's baseline. */
/* 2026-12-13: Read only client vote records,
 * including unchanged shared dependencies. Backend returns exactly 1 on
 * success. A stale or incomplete snapshot cannot authorize a write. */
static inline uint32_t Op8VoteValue(const Op8Plan *plan,unsigned id)
{
    return !plan->refs[id]?0u:(id==GmuRate?OP8_GMU_F0_HZ:1u);
}
typedef int (*Op8Permission)(void *);
/* 2026-12-14: A read can race a new
 * thermal or ownership veto. Recheck before each following access.
 * -1 is revoked permission, 0 is an unknown vote, 1 is a verified match. */
static inline int Op8VoteSnapshotChecked(const Op8Backend *io,const Op8Plan *expected,
                                          Op8Permission allowed,void *context)
{
    for(unsigned id=0;id<Op8ResourceCount;id++){
        uint32_t observed=UINT32_MAX;
        if(allowed(context)!=1)return -1;
        if(io->read(io->context,id,&observed)!=1 || observed!=Op8VoteValue(expected,id))return 0;
    }
    return 1;
}
/* 2026-12-13: Poll before and after each
 * change including rollback, and before committing shared-only transitions. */
static inline int Op8ReconcileChecked(Op8Resources *state,uint32_t clients,const Op8Backend *io,
                                      Op8Permission allowed,void *context)
{
    if(!state || state->fault || clients>7 || !io || !io->read || !io->apply || !allowed || allowed(context)!=1)return 0;
    Op8Plan next=Op8MakePlan(clients),current=Op8MakePlan(state->clients);
    unsigned order[Op8ResourceCount],count=0;
    if(state->clients>7)goto unknown;
    for(unsigned id=0;id<Op8ResourceCount;id++)
        if(current.refs[id]!=state->committed.refs[id])goto unknown;
    int snapshot=Op8VoteSnapshotChecked(io,&current,allowed,context);
    if(snapshot<0)goto veto;
    if(!snapshot)goto unknown;
    for(unsigned pass=0;pass<2;pass++){
        for(unsigned pos=0;pos<Op8ResourceCount;pos++){
            unsigned id=Op8AcquireOrder[pass?Op8ResourceCount-1-pos:pos];
            int on=next.refs[id]!=0;
            if(on==!!current.refs[id] || on==(int)pass)continue;
            snapshot=Op8VoteSnapshotChecked(io,&current,allowed,context);
            if(snapshot<0)goto veto;
            if(!snapshot)goto unknown;
            if(!Op8CanChange(&current,id,next.refs[id]))goto unknown;
            if(allowed(context)!=1)goto veto;
            int ok=io->apply(io->context,id,Op8VoteValue(&next,id));
            if(allowed(context)!=1)goto unknown;
            uint32_t observed=UINT32_MAX;
            if(io->read(io->context,id,&observed)!=1)goto unknown;
            if(observed==Op8VoteValue(&next,id)){
                order[count++]=id;
                current.refs[id]=next.refs[id];
            }else if(observed!=Op8VoteValue(&current,id))goto unknown;
            else goto rollback;
            if(ok!=1)goto rollback;
        }
    }
    snapshot=Op8VoteSnapshotChecked(io,&next,allowed,context);
    if(snapshot<0)goto veto;
    if(!snapshot)goto unknown;
    if(allowed(context)!=1)goto veto;
    state->committed=next;
    state->clients=clients;
    return 1;
veto:
    if(count)goto unknown;
    return 0;
rollback:
    state->fault=1;
    while(count){
        unsigned id=order[--count];
        if(Op8VoteSnapshotChecked(io,&current,allowed,context)!=1)goto unknown;
        if(!Op8CanChange(&current,id,state->committed.refs[id]))goto unknown;
        if(allowed(context)!=1 || io->apply(io->context,id,Op8VoteValue(&state->committed,id))!=1 || allowed(context)!=1)
            goto unknown; /* Never release an upstream dependency with an unknown consumer. */
        current.refs[id]=state->committed.refs[id];
    }
    if(Op8VoteSnapshotChecked(io,&state->committed,allowed,context)!=1 || allowed(context)!=1)goto unknown;
    return 0;
unknown:
    state->fault=2;
    return 0;
}

#ifndef _KERNEL_MODE
/* 2026-12-13: Legacy simulated backend tests only. */
static inline int Op8OfflinePoll(void *ctx){(void)ctx;return 1;}
static inline int Op8Reconcile(Op8Resources *state,uint32_t clients,const Op8Backend *io)
{
    return Op8ReconcileChecked(state,clients,io,Op8OfflinePoll,0);
}
#endif
