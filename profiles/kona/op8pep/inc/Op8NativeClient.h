/* SPDX-License-Identifier: MIT
 *  Called inside a pinned transaction.
 * Include ntddk/wdf first. Windows indexed by Kn*. Set only owner-held
 * mappings. Call only with all targeted stacks quiesced for the full batch.
 */
#pragma once
#include "Op8Native.h"
#include "Op8Demand.h"
typedef struct {
    OP8_NATIVE_RESULT result[KnCount];
    ULONG64 demand;
    ULONG held,failed,completed;
} OP8_NATIVE_BATCH;

static inline NTSTATUS Op8ApplyNativeGroup(OP8_NATIVE_INTERFACE *v,
    const OP8_NATIVE_REQUEST windows[KnCount],ULONG targets,ULONG ufsIdleUs,OP8_NATIVE_BATCH *batch)
{
    static const ULONG order[]={KnCx,KnMmu,KnGx,KnMdss,KnUfs};
    if (!v || !windows || !batch || !targets || (targets>>KnCount) ||
        v->header.Size!=sizeof(*v) || v->header.Version!=1 || !v->apply || !v->snapshot ||
        KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(batch,sizeof(*batch));
    NTSTATUS st=v->snapshot(v->header.Context,&batch->demand,&batch->held,&batch->failed);
    if (st!=STATUS_SUCCESS) return st;
    if (batch->failed) return STATUS_DEVICE_HARDWARE_ERROR;
    Op8Demand d=Op8DescribeDemand(batch->demand);
    if (!d.complete) return STATUS_DEVICE_NOT_READY;
    ULONG desired=ufsIdleUs?(1u<<KnUfs):0;
    if (d.clients&(Op8Graphics|Op8GpuMmu)) desired|=(1u<<KnCx)|(1u<<KnMmu);
    if (d.clients&Op8Graphics) desired|=1u<<KnGx;
    if (targets&(1u<<KnMdss)) for (ULONG i=0;i<12;i++) {
        if (i==1 || i==4 || i==5) continue;
        ULONG code=Op8DemandCode((ULONG)batch->demand,0,i);
        if (!code) return STATUS_DEVICE_NOT_READY;
        if (code==1 || (code==2 && (i==2 || i==3))) desired|=1u<<KnMdss;
    }
    for (ULONG pass=0;pass<2;pass++) for (ULONG k=0;k<KnCount;k++) {
        ULONG r=order[pass?KnCount-1-k:k],bit=1u<<r;
        if (!(targets&bit) || !((batch->held^desired)&bit) || !!(desired&bit)==pass) continue;
        OP8_NATIVE_REQUEST q=windows[r];
        q.resource=r;q.size=sizeof(q);q.acquire=!!(desired&bit);
        q.demand=batch->demand;q.idleUs=r==KnUfs?ufsIdleUs:0;
        st=v->apply(v->header.Context,&q,&batch->result[r]);
        if (st!=STATUS_SUCCESS) {
            if (batch->result[r].uncertain) batch->failed|=bit;
            /* Do not collapse a parent under a partially completed activation. */
            return st;
        }
        batch->completed|=bit;
        batch->held=(batch->held&~bit)|(desired&bit);
    }
    return STATUS_SUCCESS;
}
