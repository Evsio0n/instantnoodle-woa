/* 2026-12-14: SM8250 firmware-held
 * path. PoFx owns the worker. Queue only the three vote-bearing components.
 * A deferred completion acknowledges a prepared firmware floor, never a
 * completed Windows rail vote. No input PEP structure survives dispatch. */
#if defined(OP8_POFX_KONA_WORKER)
#if !defined(OP8_KONA_PLATFORM) || !defined(OP8_BOARD_SUPPLY) || !defined(OP8_KONA_SUPPLY) || !defined(OP8_NATIVE_QCOM2519) || defined(OP8_ADMISSION_ONLY) || defined(OP8_POFX_HOLD_WORKER)
#error Invalid scheduled supply build
#endif
#elif !defined(OP8_NATIVE_QCOM2519) || defined(OP8_BOARD_SUPPLY) || defined(OP8_ADMISSION_ONLY)
#error The firmware-held worker must use the exclusive no-vote build
#endif
typedef struct {
    OP8_OWNED *owner;
    PEPHANDLE generation;
    ULONG component;
    ULONG64 demand;
    PEP_WORK_INFORMATION result;
} OP8_IDLE_JOB;
static OP8_IDLE_JOB g_Op8IdleJobs[OP8_OWN_DEVICES];
static KSPIN_LOCK g_Op8IdleLock;
static OP8_WORK_STATS g_Op8WorkStats;
static ULONG g_Op8IdleOrder[OP8_OWN_DEVICES];
static ULONG g_Op8IdleBusy;
#ifdef OP8_POFX_KONA_WORKER
static OP8_SWITCH_STATS g_Op8Switch;
static volatile LONG g_Op8SwitchEnable;
BOOLEAN Op8SwitchOpen(VOID)
{
    return InterlockedCompareExchange(&g_Op8SwitchEnable,0,0)==1;
}
VOID Op8ReadSwitchQueue(OP8_SWITCH_STATS *out)
{
    KIRQL old;
    KeAcquireSpinLock(&g_Op8IdleLock,&old);
    *out=g_Op8Switch;
    KeReleaseSpinLock(&g_Op8IdleLock,old);
}
#endif
VOID Op8InitIdleQueue(VOID)
{
#ifdef OP8_BOARD_OWNER
    Op8BoardInit();
#endif
    KeInitializeSpinLock(&g_Op8IdleLock);
    g_Op8WorkStats.version=1;
#ifdef OP8_POFX_KONA_WORKER
    g_Op8Switch.version=1;
    InterlockedCompareExchange(&g_Op8SwitchEnable,1,0);
#endif
}
VOID Op8StopIdleQueue(VOID)
{
    KIRQL old;
    KeAcquireSpinLock(&g_Op8IdleLock,&old);
#ifdef OP8_POFX_KONA_WORKER
    InterlockedExchange(&g_Op8SwitchEnable,2);
#endif
    g_Op8WorkStats.stopping=1;
    KeReleaseSpinLock(&g_Op8IdleLock,old);
}
VOID Op8ReadIdleQueue(OP8_WORK_STATS *out)
{
    KIRQL old;
    KeAcquireSpinLock(&g_Op8IdleLock,&old);
    *out=g_Op8WorkStats;
    KeReleaseSpinLock(&g_Op8IdleLock,old);
}
static BOOLEAN Op8HoldIdle(OP8_OWNED *o,PPEP_NOTIFY_COMPONENT_IDLE_STATE p)
{
    /* 2026-12-14: Keep the entry epoch across
     * queue lock contention. A superseded job still owes PoFx completion. */
    ULONG64 epoch=DemandEpoch();
    if(!o || !p || o->Index>=OP8_OWN_DEVICES || o->Components!=Op8SlotCount(o->Index) ||
       p->Component>=o->Components || p->IdleState>=Op8IdleLimit(o->Index,p->Component) ||
       p->DriverNotified>1)return FALSE;
    if(p->Component!=(o->Index?0u:1u))return Op8CaptureIdle(o,p);
    /* F0 must be ready before the driver. A deeper state can release
     * resources only after the driver's post notification. */
    if((p->IdleState==0)==(p->DriverNotified!=FALSE)){
        p->Completed=TRUE;
        return TRUE;
    }
    ULONG index=o->Index,bit=1u<<index;
    KIRQL old;
    KeAcquireSpinLock(&g_Op8IdleLock,&old);
    OP8_WORK_STATS *s=&g_Op8WorkStats;
    if(!RecordDemandAt(o,p->Component,p->IdleState,epoch)){
        KeReleaseSpinLock(&g_Op8IdleLock,old);
        return FALSE;
    }
    if(!g_Op8Registered || g_Op8KernelMissing || !g_Op8Kernel.Plugin ||
       !g_Op8Kernel.RequestWorker || !o->KernelHandle || s->stopping ||
       (g_Op8IdleBusy&bit) || s->depth>=OP8_OWN_DEVICES){
        ++s->synchronous;
        p->Completed=TRUE;
        KeReleaseSpinLock(&g_Op8IdleLock,old);
        return TRUE;
    }
    OP8_OWNED *pin=Op8Own(p->DeviceHandle);
    if(!pin || pin!=o){
        if(pin)ReleaseOwner(pin);
        KeReleaseSpinLock(&g_Op8IdleLock,old);
        return FALSE;
    }
    OP8_IDLE_JOB *j=&g_Op8IdleJobs[index];
    j->owner=pin;j->generation=p->DeviceHandle;j->component=p->Component;
    j->demand=Op8DemandSnapshot();
    if((index==0 || index==2) && ((epoch&1) || epoch!=DemandEpoch()))j->demand=0;
    g_Op8IdleBusy|=bit;
    g_Op8IdleOrder[s->depth++]=index;
    if(s->depth>s->maximum)s->maximum=s->depth;
    ++s->queued;
    if(p->IdleState)++s->down;else ++s->up;
    p->Completed=FALSE;
    KeReleaseSpinLock(&g_Op8IdleLock,old);
    g_Op8Kernel.RequestWorker(g_Op8Kernel.Plugin);
    return TRUE;
}
static BOOLEAN Op8RunIdle(PPEP_WORK work)
{
    /* 2026-12-14: Follow the WDK
     * PEP sample PepProcessCompleteWorkRequests: PoFx passes a destination
     * and consumes its contents. Never substitute a retained job pointer. */
    PPEP_WORK_INFORMATION destination=work->WorkInformation;
    work->NeedWork=FALSE;
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL || !destination)return FALSE;
    KIRQL old;
    KeAcquireSpinLock(&g_Op8IdleLock,&old);
    OP8_WORK_STATS *s=&g_Op8WorkStats;
    if(!s->depth){
        ++s->empty;
        KeReleaseSpinLock(&g_Op8IdleLock,old);
        return TRUE;
    }
    ULONG index=g_Op8IdleOrder[0];
    --s->depth;
    for(ULONG i=0;i<s->depth;i++)g_Op8IdleOrder[i]=g_Op8IdleOrder[i+1];
    ++s->running;
    OP8_IDLE_JOB *j=&g_Op8IdleJobs[index];
#if defined(OP8_POFX_KONA_WORKER) || defined(OP8_DESKTOP_GCC)
    BOOLEAN stopping=(BOOLEAN)s->stopping;
#endif
    KeReleaseSpinLock(&g_Op8IdleLock,old);

    Op8ThermalRecord thermal;
    OP8_POWER_REPORT report={0};
#ifdef OP8_POFX_KONA_WORKER
    /* 2026-12-14: Act only on the
     * original complete demand. Hold the slot generation, but never
     * call provider code while holding the queue spin lock. */
    ULONG outcome=0,attempted=0;
    OP8_OWNED *pin=Op8Own(j->generation);
    report.demand=Op8DemandSnapshot();
    /* 2026-12-14: Do not acquire even
     * temporary backend pins for retired, superseded or draining jobs. */
    if(pin && pin==j->owner && !stopping && Op8SwitchOpen() && report.demand==j->demand){
#ifdef OP8_BOARD_OWNER
        Op8BoardTryBind(j->demand);
#endif
        Op8PowerSnapshot(&thermal,&report);
    }
    if(!pin || pin!=j->owner){outcome=4;report.veto|=Op8OwnershipLost;}
    else if(stopping || !Op8SwitchOpen()){outcome=5;report.veto|=Op8Stopped;}
    else if(report.demand!=j->demand || Op8DemandSnapshot()!=j->demand){
        outcome=3;report.veto|=Op8DemandMoved;
    }else if(report.veto)outcome=2;
    else{
        Op8PowerCheck check={0};
        attempted=1;
        BOOLEAN ok=Op8RunQueuedKona(j->demand,&check);
        report.veto|=check.veto;
        if(!ok && !report.veto)report.veto=Op8StateFault;
        outcome=ok && !report.veto?1:2;
    }
    if(pin)ReleaseOwner(pin);
#else
    Op8PowerSnapshot(&thermal,&report);
#ifdef OP8_DESKTOP_GCC
    /* 2026-12-14: Use only an active PoFx owner.
     * The firmware-held completion remains independent of the observation. */
    OP8_OWNED *pin=Op8Own(j->generation);
    if(pin && pin==j->owner && !stopping && (index==0 || index==2))
        Op8DesktopGccRun(j->demand,&report);
    if(pin)ReleaseOwner(pin);
#endif
#endif

    KeAcquireSpinLock(&g_Op8IdleLock,&old);
#ifdef OP8_POFX_KONA_WORKER
    OP8_SWITCH_STATS *sw=&g_Op8Switch;
    ++sw->seen;sw->attempted+=attempted;sw->lastOutcome=outcome;
    sw->lastQueued=(ULONG)(j->demand>>32);
    sw->lastCurrent=(ULONG)(Op8DemandSnapshot()>>32);
    sw->lastVeto=report.veto;
    if(outcome==1)++sw->committed;
    else if(outcome==2)++sw->blocked;
    else if(outcome==3)++sw->stale;
    else if(outcome==4)++sw->retired;
    else ++sw->stopping;
#endif
    OP8_OWNED *live=Op8Own(j->generation);
    if(live && live==j->owner && live->KernelHandle){
        if(report.demand!=j->demand)++s->superseded;
        s->veto=report.veto;
        s->observed|=1u<<index;
        if(report.veto)++s->denied;
        RtlZeroMemory(&j->result,sizeof(j->result));
        j->result.WorkType=PepWorkCompleteIdleState;
        j->result.CompleteIdleState.DeviceHandle=live->KernelHandle;
        j->result.CompleteIdleState.Component=j->component;
        RtlCopyMemory(destination,&j->result,sizeof(*destination));
        work->NeedWork=TRUE;
        ++s->completed;
    }else ++s->retired;
    if(live)ReleaseOwner(live);
    ReleaseOwner(j->owner);j->owner=NULL;
    --s->running;
    g_Op8IdleBusy&=~(1u<<index);
    KeReleaseSpinLock(&g_Op8IdleLock,old);
    return TRUE;
}
