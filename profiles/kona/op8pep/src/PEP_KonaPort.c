/* SPDX-License-Identifier: MIT
 *  Single passive owner.
 * No implicit physical mapping, boot-reference theft or reset at device discovery.
 */
#include "op8pep.h"
#include "Op8KonaPort.h"
#include "Op8Rpmh.h"
static OP8_KONA_PORT port;
static volatile LONG lifecycle;
static BOOLEAN uncertain;
static OP8_ENVELOPE limits;
static OP8_ISLAND_PLAN previousPlan,targetPlan;
static BOOLEAN IsBranch(ULONG r) { return r==GpuSmmuClock || r==GmuClock; }
static BOOLEAN GetBranch(ULONG r,volatile ULONG **reg)
{
    PHYSICAL_ADDRESS pa={0};
    BOOLEAN writable=FALSE;
    if (!port.branch(port.device,r,&pa,reg,&writable) || !*reg || !writable ||
        ((ULONG_PTR)*reg&3u)) return FALSE;
    return pa.QuadPart==(r==GpuSmmuClock ? 0x0017d000LL : 0x03d91098LL);
}
static BOOLEAN Begin(PVOID ctx,ULONG64 gen,const OP8_ISLAND_PLAN *from,const OP8_ISLAND_PLAN *to)
{
    UNREFERENCED_PARAMETER(ctx);
    if (gen!=port.generation) return FALSE;
    for (ULONG i=0;i<IslandCount;i++)
        if (from->value[i]!=to->value[i] && !(port.writable&(1ULL<<i))) return FALSE;
    if (!port.acquire(port.device,gen,from,to)) return FALSE;
    OP8_ENVELOPE actual={0};
    if (!port.budget(port.device,&actual) || !FitsEnvelope(&actual,from,gen) ||
        !FitsEnvelope(&actual,to,gen)) {
        port.finish(port.device,FALSE);
        return FALSE;
    }
    limits=actual; previousPlan=*from; targetPlan=*to;
    return TRUE;
}
static BOOLEAN Live(PVOID ctx,ULONG64 gen)
{
    UNREFERENCED_PARAMETER(ctx);
    OP8_ENVELOPE sample={0};
    return gen==port.generation && port.current(port.device,gen) &&
        port.budget(port.device,&sample) && sample.reservation==limits.reservation &&
        FitsEnvelope(&sample,&previousPlan,gen) && FitsEnvelope(&sample,&targetPlan,gen);
}
static VOID Finish(PVOID ctx,BOOLEAN certain)
{
    UNREFERENCED_PARAMETER(ctx);
    port.finish(port.device,certain);
}
static BOOLEAN Observe(PVOID ctx,ULONG r,ULONG64 *value)
{
    UNREFERENCED_PARAMETER(ctx);
    if (uncertain || r>=IslandCount || !Live(ctx,port.generation)) return FALSE;
    if (r==IslandMmcx) {
        ULONG level=0;
        if (!Op8MmcxRead(1,&level)) return FALSE;
        *value=level;
        return TRUE;
    }
    /* The client ledger is authoritative for zero. Never touch powered-off GPUCC. */
    if (!port.observe(port.device,r,value)) return FALSE;
    if (IsBranch(r) && *value) {
        volatile ULONG *reg=NULL;
        if (!GetBranch(r,&reg)) return FALSE;
        ULONG raw=READ_REGISTER_ULONG(reg);
        return (raw&0x80000001u)==1u;
    }
    return TRUE;
}
static BOOLEAN Change(PVOID ctx,ULONG r,ULONG64 value)
{
    if (uncertain || r>=IslandCount || !(port.writable&(1ULL<<r)) || !Live(ctx,port.generation)) return FALSE;
    if (r==IslandMmcx)
        return (value==0 || value==128) && Op8MmcxClient(1,(ULONG)value)==OP8_RSC_OK;
    if (r==GmuRate && value && value!=OP8_GMU_F0_HZ) return FALSE;
    if (!IsBranch(r)) return port.change(port.device,r,value);
    if (value>1 || (!value && !port.quiescent(port.device,r))) return FALSE;
    volatile ULONG *reg=NULL;
    if (!GetBranch(r,&reg) || !Live(ctx,port.generation)) return FALSE;
    ULONG raw=READ_REGISTER_ULONG(reg);
    if (raw==MAXULONG) return FALSE;
    /* A preexisting vote cannot be adopted by guessing from bit 0. */
    ULONG64 ours=0;
    if (!port.observe(port.device,r,&ours) || (raw&1u)!=ours) return FALSE;
    if (ours!=value) {
        if (!Live(ctx,port.generation)) return FALSE;
        uncertain=TRUE;
        WRITE_REGISTER_ULONG(reg,(raw&~1u)|(ULONG)value);
        KeMemoryBarrier();
    }
    for (ULONG n=0;n<200;n++) {
        if (!Live(ctx,port.generation)) break;
        raw=READ_REGISTER_ULONG(reg);
        if (raw!=MAXULONG && (raw&1u)==value && (!value || !(raw&0x80000000u)))
        {
            if (!port.commitBranch(port.device,r,(ULONG)value)) { uncertain=TRUE;return FALSE; }
            uncertain=FALSE;
            return TRUE;
        }
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}
BOOLEAN Op8KonaAttach(const OP8_KONA_PORT *p)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !p || !p->device || !p->generation ||
        !p->acquire || !p->budget || !p->current || !p->finish || !p->observe || !p->change ||
        !p->branch || !p->commitBranch || !p->quiescent || !p->ready ||
        (p->writable>>IslandCount) || InterlockedCompareExchange(&lifecycle,1,0)) return FALSE;
    port=*p;
    OP8_ISLAND_OWNER owner={&port,p->generation,Begin,Live,Observe,Change,Finish};
    BOOLEAN ok=Op8IslandBind(&owner);
    if (!ok) RtlZeroMemory(&port,sizeof(port));
    InterlockedExchange(&lifecycle,ok?2:0);
    return ok;
}
BOOLEAN Op8KonaDetach(ULONG64 gen)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || InterlockedCompareExchange(&lifecycle,3,2)!=2) return FALSE;
    BOOLEAN ok=Op8IslandUnbind(gen);
    if (ok) RtlZeroMemory(&port,sizeof(port));
    InterlockedExchange(&lifecycle,ok?0:2);
    return ok;
}
BOOLEAN Op8KonaRecover(ULONG64 gen)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || InterlockedCompareExchange(&lifecycle,3,2)!=2) return FALSE;
    BOOLEAN result=FALSE;
    if (gen==port.generation && port.reset && Op8IslandResetBegin(gen)) {
        OP8_ISLAND_STATUS s;
        Op8IslandStatus(&s);
        BOOLEAN held=Begin(&port,gen,&s.applied,&s.applied);
        BOOLEAN ok=FALSE;
        if (held) {
            Op8ThermalRecord thermal;
            Op8IslandThermal(&thermal);
            if (!thermal.veto && Live(&port,gen) && port.quiescent(port.device,CxDomain) &&
                port.reset(port.device,TRUE) && Live(&port,gen) && port.reset(port.device,FALSE) &&
                Live(&port,gen) && port.ready(port.device)) ok=TRUE;
            Finish(&port,ok);
        }
        result=Op8IslandResetDone(gen,ok);
    }
    InterlockedExchange(&lifecycle,2);
    return result;
}
