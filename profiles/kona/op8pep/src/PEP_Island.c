/* SPDX-License-Identifier: MIT
 *  Additional client votes, never borrowed boot votes.
 * Passive-level transactions. The provider owns its hardware locks and must guarantee
 * the independent boot floor until asynchronous completions are retired.
 */
#include "op8pep.h"
#include "Op8Fabric.h"
#include "Op8Mdss.h"
#include "Op8Handoff.h"
#include "Op8Island.h"
#include "Op8PlatformV1.h"
#include "Op8UfsDpm.h"

enum { NoOwner, Bound, Resetting, Quarantined, Removed };
static OP8_ISLAND_OWNER provider;
static OP8_ISLAND_STATUS report;
static volatile LONG64 perfEpoch;
static KSPIN_LOCK dispatchLock;
static WDFWORKITEM dispatchItem;
static volatile LONG dirty;
static volatile LONG activeProvider;
static EVT_WDF_WORKITEM Reconcile;
NTSTATUS Op8NativeExecute(const OP8_NATIVE_REQUEST *,OP8_NATIVE_RESULT *,const OP8_ISLAND_PLAN *);
VOID Op8NativeMasks(ULONG *,ULONG *);
static VOID Lock(VOID);
static VOID Unlock(VOID);
NTSTATUS Op8NativeSnapshot(PVOID device,ULONG64 *demand,ULONG *held,ULONG *failed)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !demand || !held || !failed || !device)
        return STATUS_INVALID_PARAMETER;
    Lock();
    NTSTATUS st=STATUS_DEVICE_NOT_READY;
    if (device==g_Op8PublishedDevice && report.phase==NoOwner) {
        *demand=Op8DemandSnapshot();
        Op8NativeMasks(held,failed);
        st=STATUS_SUCCESS;
    }
    Unlock();
    return st;
}
static const ULONG order[] = {
    MmuTcu, GpuCfgAhb, CxDomain, GpuCcAhb, GpuSnocDvm, GfxMemnoc, GpuSmmuDomain,
    GpuSmmuClock, GpuCxo, DdrAxi, GmuClock, GmuRate, IslandMmcx, IslandMdpDomain,
    IslandDisplayBus, IslandDisplayPeak, IslandMdpHz, IslandRotHz, IslandVideoDomain, IslandVideoDdr,
    IslandVideoCache, IslandVideoHz
};
C_ASSERT(RTL_NUMBER_OF(order)==IslandCount);

/* FAST_MUTEX raises IRQL; use guarded critical regions with a kernel mutex instead. */
static KMUTEX passive;
static VOID Lock(VOID) { KeWaitForSingleObject(&passive,Executive,KernelMode,FALSE,NULL); }
static VOID Unlock(VOID) { KeReleaseMutex(&passive,FALSE); }
static ULONG64 Epoch(VOID) { return (ULONG64)InterlockedCompareExchange64(&perfEpoch,0,0); }

VOID Op8IslandInit(VOID)
{
    KeInitializeMutex(&passive,0);
    KeInitializeSpinLock(&dispatchLock);
    report.version=1;
    report.reason=Op8NoBackend;
}

NTSTATUS Op8IslandQueueCreate(WDFDEVICE device)
{
    WDF_WORKITEM_CONFIG wc;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_WORKITEM_CONFIG_INIT(&wc,Reconcile);
    wc.AutomaticSerialization=FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject=device;
    WDFWORKITEM item;
    NTSTATUS status=WdfWorkItemCreate(&wc,&attr,&item);
    if (!NT_SUCCESS(status)) return status;
    KIRQL old;
    KeAcquireSpinLock(&dispatchLock,&old);
    dispatchItem=item;
    KeReleaseSpinLock(&dispatchLock,old);
    return STATUS_SUCCESS;
}

/* Light idle has no external board
 * provider. Keep boot storage powered and issue no sleep TCS. Work
 * records the generation only after all three devices agreed. An IRQ
 * can immediately invalidate it without touching an off-domain register. */
static volatile LONG64 jointEpoch=1,quietEpoch;
static BOOLEAN LocalRetention(VOID)
{
    return g_Op8Features.EmbeddedGovernor && g_Op8Features.UfsPoFx &&
        !g_Op8Features.DirectAhit && !g_Op8Features.TcuRetention &&
        !g_Op8Features.SleepTcs && g_Op8PublishedDevice;
}
VOID Op8StorageChanged(VOID)
{
    InterlockedIncrement64(&jointEpoch);
    if (KeGetCurrentIrql()<=DISPATCH_LEVEL && g_Op8PublishedDevice &&
        (g_Op8Features.SleepTcs || g_Op8Features.SmmuBcm || g_Op8Features.DspIdle || (LocalRetention() && Op8DisplayDark())))
        Op8QueueReconcile();
}
ULONG64 Op8JointIdleToken(VOID)
{
    ULONG64 quiet=(ULONG64)InterlockedCompareExchange64(&quietEpoch,0,0);
    return quiet && LocalRetention() && Op8DisplayDark() && Op8ExitReady() && Op8DspIdleReady() &&
        Op8MmuEdgesDone() && Op8TcuIdleSequence() &&
        (!g_Op8Features.WakeGuard || Op8KeyToken()) &&
        quiet==(ULONG64)InterlockedCompareExchange64(&jointEpoch,0,0)?quiet:0;
}
static VOID RefreshJointIdle(VOID)
{
    if (!LocalRetention()) return;
    LONG64 version=InterlockedCompareExchange64(&jointEpoch,0,0);
    ULONG64 demand=Op8DemandSnapshot();
    BOOLEAN ok=Op8DisplayDark() && Op8DspIdleReady() && Op8UfsIdleReady() && Op8SleepCanEnter(demand) &&
        (!g_Op8Features.WakeGuard || Op8KeyToken()) &&
        (!g_Op8Features.DmaGuard || Op8DmaClientsIdle()) &&
        demand==Op8DemandSnapshot() && Op8UfsIdleReady() && Op8DspEdgeReady() && Op8ExitRefresh();
    if (version!=InterlockedCompareExchange64(&jointEpoch,0,0)) ok=FALSE;
    if (!ok) Op8RootCancel();
    InterlockedExchange64(&quietEpoch,ok?version:0);
}
VOID Op8IslandChanged(VOID)
{
    InterlockedIncrement64(&perfEpoch);
    Op8StorageChanged();
    if ((!InterlockedCompareExchange(&activeProvider,0,0) && !Op8HandoffActive()) || KeGetCurrentIrql()>DISPATCH_LEVEL) return;
    Op8QueueReconcile();
}
VOID Op8QueueReconcile(VOID)
{
    if (KeGetCurrentIrql()>DISPATCH_LEVEL) return;
    KIRQL old;
    KeAcquireSpinLock(&dispatchLock,&old);
    if (dispatchItem && !InterlockedExchange(&dirty,1))
        WdfWorkItemEnqueue(dispatchItem);
    KeReleaseSpinLock(&dispatchLock,old);
}

static VOID Reconcile(WDFWORKITEM item)
{
    UNREFERENCED_PARAMETER(item);
    InterlockedExchange(&dirty,0);
    if (!Op8ExitReady()) Op8RootCancel();
    Op8PlatformWakeStorage();
    Op8HandoffRun();
    Op8IslandRun(Op8DemandSnapshot());
    Op8MmuBusReconcile();
    Op8DspIdleRun();
    RefreshJointIdle();
}

VOID Op8IslandStop(VOID)
{
    KIRQL old;
    KeAcquireSpinLock(&dispatchLock,&old);
    WDFWORKITEM item=dispatchItem;
    dispatchItem=NULL;InterlockedExchange64(&quietEpoch,0);
    InterlockedExchange(&activeProvider,0);
    InterlockedIncrement64(&perfEpoch);
    KeReleaseSpinLock(&dispatchLock,old);
    if (item) WdfWorkItemFlush(item);
    Lock();
    report.phase=Removed;
    report.reason=Op8Stopped;
    RtlZeroMemory(&provider,sizeof(provider));
    Unlock();
}

static BOOLEAN Add(ULONG64 *total, ULONG64 value)
{
    if (*total>MAXULONGLONG-value) return FALSE;
    *total+=value;
    return TRUE;
}

static ULONG Build(ULONG64 word, OP8_ISLAND_PLAN *p)
{
    Op8Plan graph;
    ULONG64 display[4+12*7]={0};
    p->demand=word;
    p->perfEpoch=Epoch();
    if (!Op8ResolveDemand(word,&graph)) return Op8Incomplete;
    for (ULONG i=0;i<Op8ResourceCount;i++)
        p->value[i]=graph.refs[i] ? (i==GmuRate ? OP8_GMU_F0_HZ : 1u) : 0;
    Op8ReadDisplayDemand(display);
    if (display[0]!=1 || display[3]) return Op8Incomplete;
    for (ULONG i=0;i<12;i++){
        ULONG bit=1u<<i, code=Op8DemandCode((ULONG)word,0,i);
        if (!code) { p->unknown|=bit; continue; }
        if (code==1) p->active|=bit;
        else if (code==2 && i>=2 && i<=4) p->retention|=bit;
        if (i==1 || !((p->active|p->retention)&bit)) continue;
        /* C5 does not identify a usable QCE target. No implicit QCE mapping. */
        if (i==5) { p->unknown|=bit; continue; }
        ULONG64 *row=display+4+7*i;
        ULONG clk=i==0 ? 3 : 2;
        ULONG64 hz=row[1+clk], bw=row[2+clk];
        p->value[IslandMmcx]=128;
        p->value[i==4?IslandVideoDomain:IslandMdpDomain]=1;
        if (code!=1) continue;
        ULONG need=(3u<<clk);
        if (i==4 || i==0 || i>=6) need|=1u<<(clk+2);
        if (!(display[2]&bit) || (row[0]&need)!=need || !hz) { p->unknown|=bit; continue; }
        if (i==4) {
            p->value[IslandVideoHz]=hz;
            p->value[IslandVideoDdr]=bw;
            p->value[IslandVideoCache]=row[5];
            continue;
        }
        ULONG target=i==3?IslandRotHz:IslandMdpHz;
        if (hz>p->value[target]) p->value[target]=hz;
        if (!Add(&p->value[IslandDisplayBus],bw)) return Op8BadFormat;
        if ((i==0 || i>=6) && row[3+clk]>p->value[IslandDisplayPeak])
            p->value[IslandDisplayPeak]=row[3+clk];
    }
    /* Do not infer idle from missing notifications or invent voltage corners. */
    /* Unknown states retain firmware floors. A known active crypto request
     * without a documented physical endpoint cannot be claimed. */
    if (p->unknown) return Op8Incomplete;
    if (p->value[IslandMdpHz]>300000000 || p->value[IslandVideoHz]>240000000)
        return Op8NoBudget;
    if (p->value[IslandMdpHz]==171428571 || p->value[IslandMdpHz]==85710000)
        return Op8BadFormat;
    return 0;
}

/* A synchronous window from the
 * owning stack, serialized against V1 attachment and async reconciliation.
 * Do not block MMU1 on unrelated video or crypto performance rows. */
NTSTATUS Op8NativeApply(PVOID device,const OP8_NATIVE_REQUEST *input,OP8_NATIVE_RESULT *out)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !input || !out || input->size!=sizeof(*input))
        return STATUS_INVALID_PARAMETER;
    OP8_NATIVE_REQUEST q=*input;
    RtlZeroMemory(out,sizeof(*out));
    NTSTATUS st=STATUS_DEVICE_NOT_READY;
    Lock();
    OP8_ISLAND_PLAN p={0};
    Op8ThermalRecord t={0};
    Op8IslandThermal(&t);
    if (!device || device!=g_Op8PublishedDevice || report.phase!=NoOwner ||
        t.veto || g_Op8KernelMissing || Op8SmmcState()!=OP8_SMMC_ACCEPTED ||
        (ULONG)g_Op8GpuSchema!=OP8_GPU_SCHEMA_VALID) goto done;
    p.demand=Op8DemandSnapshot();
    if (q.demand!=p.demand) { st=STATUS_RETRY;goto done; }
    Op8Demand d=Op8DescribeDemand(p.demand);
    if (!d.complete) goto done;
    p.value[CxDomain]=p.value[GpuSmmuClock]=!!(d.clients&(Op8Graphics|Op8GpuMmu));
    if (d.clients&Op8Graphics) p.active|=2;
    if (q.resource==KnMdss) {
        for (ULONG i=0;i<12;i++) {
            if (i==1 || i==4 || i==5) continue;
            ULONG code=Op8DemandCode((ULONG)p.demand,0,i);
            if (!code) goto done;
            if (code==1 || (code==2 && (i==2 || i==3))) p.value[IslandMdpDomain]=1;
        }
    }
    st=Op8NativeExecute(&q,out,&p);
done:
    Unlock();
    return st;
}

static ULONG Check(const OP8_ISLAND_PLAN *next)
{
    if (next->demand!=Op8DemandSnapshot() || next->perfEpoch!=Epoch())
        return Op8DemandMoved;
    if (!g_Op8Registered || !g_Op8Features.AcceptDevices || g_Op8KernelMissing ||
        !g_Op8PublishedDevice || Op8SmmcState()!=OP8_SMMC_ACCEPTED ||
        (ULONG)g_Op8GpuSchema!=OP8_GPU_SCHEMA_VALID) return Op8NotExclusive;
    Op8ThermalRecord t;
    Op8IslandThermal(&t);
    if (t.veto) return t.veto;
    if (!provider.valid(provider.context,report.generation)) return Op8OwnershipLost;
    return 0;
}

static BOOLEAN Verify(const OP8_ISLAND_PLAN *plan)
{
    for (ULONG i=0;i<IslandCount;i++){
        ULONG64 observed=0;
        if (!provider.read(provider.context,i,&observed) || observed!=plan->value[i])
            return FALSE;
    }
    return TRUE;
}

VOID Op8IslandRun(ULONG64 word)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    Lock();
    if (report.phase==Removed || report.phase==Quarantined || report.phase==Resetting) goto done;
    OP8_ISLAND_PLAN next={0};
    ULONG reason=Build(word,&next);
    report.desired=next;
    report.submissions++;
    if (report.phase!=Bound) reason|=Op8NoBackend;
    report.reason=reason;
    if (reason) goto done;
    if (word!=Op8DemandSnapshot() || next.perfEpoch!=Epoch()){
        report.stale++;report.reason=Op8DemandMoved;goto done;
    }
    Op8ThermalRecord preflight;
    Op8IslandThermal(&preflight);
    if (preflight.veto || !g_Op8PublishedDevice || Op8SmmcState()!=OP8_SMMC_ACCEPTED) {
        report.reason=preflight.veto|Op8Incomplete;goto done;
    }
    if (!provider.begin(provider.context,report.generation,&report.applied,&next)) {
        report.reason=Op8NoBudget|Op8NotExclusive;
        goto done;
    }
    ULONG journal[IslandCount], used=0;
    if ((report.reason=Check(&next))!=0) goto reject;
    if (!Verify(&report.applied)) goto uncertain;
    for (ULONG pass=0;pass<2;pass++) for (ULONG j=0;j<IslandCount;j++){
        ULONG i=order[pass?IslandCount-1-j:j];
        ULONG64 prev=report.applied.value[i], want=next.value[i],seen=0;
        if (prev==want || (want<prev)!=!!pass) continue;
        report.lastResource=i;
        if ((report.reason=Check(&next))!=0) goto reject;
        BOOLEAN sent=provider.vote(provider.context,i,want);
        if ((report.reason=Check(&next))!=0) goto uncertain;
        if (!provider.read(provider.context,i,&seen)) goto uncertain;
        if (seen==want) journal[used++]=i;
        else if (seen!=prev) goto uncertain;
        if (!sent || seen!=want) { report.reason=Op8StateFault;goto reject; }
    }
    if (Check(&next) || !Verify(&next) || Check(&next)) goto uncertain;
    report.applied=next;
    report.committed++;
    provider.end(provider.context,TRUE);
    goto done;
reject:
    while (used) {
        ULONG i=journal[--used];ULONG64 seen=0;
        if (Check(&next) || !provider.vote(provider.context,i,report.applied.value[i]) ||
            Check(&next) || !provider.read(provider.context,i,&seen) ||
            seen!=report.applied.value[i]) goto uncertain;
    }
    report.rolledBack++;
    provider.end(provider.context,TRUE);
    goto done;
uncertain:
    report.phase=Quarantined;
    report.reason|=Op8StateFault;
    report.failures++;
    provider.end(provider.context,FALSE);
done:
    Unlock();
}

/* Serialize the adapter claim against
 * the alternative full-island owner. The other broker no longer handles MDSS. */
BOOLEAN Op8MdssClaim(volatile LONG *slot)
{
    Lock();
    BOOLEAN ok=report.phase==NoOwner && g_Op8PublishedDevice &&
        InterlockedCompareExchange(slot,1,0)==0;
    Unlock();
    return ok;
}

BOOLEAN Op8IslandBind(const OP8_ISLAND_OWNER *o)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !o || !o->generation || !o->context ||
        !o->begin || !o->valid || !o->vote || !o->read || !o->end) return FALSE;
    Lock();
    BOOLEAN ok=report.phase==NoOwner && !Op8MdssBound() && !Op8MmuBound() && !Op8HandoffClaimed() && !Op8NativeBusy() && report.generation<o->generation && g_Op8PublishedDevice!=NULL;
    if (ok) { provider=*o; report.generation=o->generation; report.phase=Bound; }
    Unlock();
    if (ok) { InterlockedExchange(&activeProvider,1);Op8IslandChanged(); }
    return ok;
}

BOOLEAN Op8IslandUnbind(ULONG64 gen)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    Lock();
    BOOLEAN ok=report.phase==Bound && gen==report.generation;
    for (ULONG i=0;i<IslandCount;i++) if (report.applied.value[i]) ok=FALSE;
    if (ok) {InterlockedExchange(&activeProvider,0);RtlZeroMemory(&provider,sizeof(provider)); report.phase=NoOwner;}
    Unlock();return ok;
}

BOOLEAN Op8IslandResetBegin(ULONG64 gen)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    Lock();
    BOOLEAN ok=report.phase==Bound && report.generation==gen;
    if (ok) { report.phase=Resetting;report.reason=Op8Stopped;InterlockedIncrement64(&perfEpoch); }
    Unlock();return ok;
}

BOOLEAN Op8IslandResetDone(ULONG64 gen, BOOLEAN verified)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    Lock();
    BOOLEAN ok=report.phase==Resetting && report.generation==gen;
    if (ok) {
        if (verified) {report.phase=Bound;report.reason=Op8DemandMoved;}
        else {report.phase=Quarantined;report.reason=Op8StateFault;}
    }
    Unlock();
    if (ok&&verified) Op8IslandChanged();
    return ok&&verified;
}

VOID Op8IslandStatus(OP8_ISLAND_STATUS *out)
{
    Lock();*out=report;Unlock();
}
