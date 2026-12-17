/* 2026-12-14: Read-only, driver-internal
 * reservation source. A board owner pins the independent floor on enter
 * and keeps that allocation through leave. Publication accepts no command
 * functions and is permanently closed at PnP release. Never use a registry
 * value, old firmware record or ordinary battery reading as a reservation. */
#if !defined(OP8_DESKTOP_BCM_LINK) || !defined(OP8_POFX_HOLD_WORKER) || defined(OP8_BOARD_SUPPLY)
#error Startup reservations are separate from hardware supply transactions
#endif
static struct {
    Op8SupplyPort port;
    volatile LONG state;
    EX_RUNDOWN_REF refs;
} StartupSource;
enum { SourceNew,SourceInstalling,SourceActive,SourceDraining,SourceDone };
static VOID StartupInit(VOID)
{
    ExInitializeRundownProtection(&StartupSource.refs);
}
BOOLEAN Op8AttachStartupSource(const Op8SupplyPort *port)
{
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL || !port || !port->io.context ||
       port->io.apply || port->io.read || !port->enter || !port->snapshot || !port->leave ||
       !ExAcquireRundownProtection(&StartupSource.refs))return FALSE;
    BOOLEAN ok=FALSE;
    if(InterlockedCompareExchange(&StartupSource.state,SourceInstalling,SourceNew)==SourceNew){
        StartupSource.port=*port;
        ok=InterlockedCompareExchange(&StartupSource.state,SourceActive,SourceInstalling)==SourceInstalling;
    }
    ExReleaseRundownProtection(&StartupSource.refs);
    return ok;
}
static VOID StartupStop(VOID)
{
    LONG old;
    do{
        old=InterlockedCompareExchange(&StartupSource.state,SourceNew,SourceNew);
        if(old==SourceDone || old==SourceDraining)return;
    }while(InterlockedCompareExchange(&StartupSource.state,SourceDraining,old)!=old);
    ExWaitForRundownProtectionRelease(&StartupSource.refs);
    RtlZeroMemory(&StartupSource.port,sizeof(StartupSource.port));
    InterlockedExchange(&StartupSource.state,SourceDone);
}
static BOOLEAN StartupActive(VOID)
{
    return InterlockedCompareExchange(&StartupSource.state,SourceActive,SourceActive)==SourceActive;
}
VOID Op8BeginStartup(Op8SupplyLease *lease)
{
    if(!lease || lease->port || lease->token || lease->failed || lease->initialized)return;
    const Op8SupplyPort *port=&StartupSource.port;
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL || !StartupActive() ||
       !ExAcquireRundownProtection(&StartupSource.refs)){lease->failed=Op8NoBackend;return;}
    if(!StartupActive()){lease->failed=Op8Stopped;goto failed;}
    lease->bound=*port;
    uint64_t token=0;
    if(lease->bound.enter(lease->bound.io.context,&token)!=1){lease->failed=Op8OwnershipLost;goto failed;}
    if(!token || !StartupActive() || !Op8SamePort(port,&lease->bound)){
        lease->bound.leave(lease->bound.io.context,token);
        lease->failed=Op8OwnershipLost;goto failed;
    }
    lease->token=token;lease->port=port;
    return;
failed:
    ExReleaseRundownProtection(&StartupSource.refs);
}
VOID Op8EndStartup(Op8SupplyLease *lease)
{
    if(lease->port==&StartupSource.port){
        Op8CloseSupply(lease);
        ExReleaseRundownProtection(&StartupSource.refs);
    }
}
BOOLEAN Op8StartupLive(const Op8SupplyLease *lease)
{
    return lease->port==&StartupSource.port && lease->token && !lease->failed &&
           StartupActive() && Op8SamePort(lease->port,&lease->bound);
}
static ULONG StartupObserve(Op8SupplyLease *lease,Op8SupplyView *view)
{
    if(lease->failed)return lease->failed;
    if(!Op8StartupLive(lease))return lease->failed=Op8OwnershipLost;
    if(lease->bound.snapshot(lease->bound.io.context,lease->token,view)!=1)
        return lease->failed=Op8ReadFailed;
    if(!Op8StartupLive(lease))return lease->failed=Op8OwnershipLost;
    return Op8ValidateSupplyView(lease,view,0);
}
