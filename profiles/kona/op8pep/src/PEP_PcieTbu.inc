/* SPDX-License-Identifier: MIT
 *  One physical TBU pair for both
 * PCIe roots. Hold smLock then pc.lock. The pre-IRP callback takes
 * only pc.lock, never waits on a passive owner, and uses only
 * permanently mapped GCC words. Do not touch the PCIe DBI, PCI power
 * state, regulator, SN12, global TCU or any other DMA master.
 */
#include "Op8PcieEdge.h"
enum { PcNone,PcReady,PcObserved,PcParked,PcRestored,PcRetained,PcFailed,PcInvalid };
static struct {
    KSPIN_LOCK lock;
    volatile ULONG *reg[PcWords];
    OP8_PCIE_EXIT base;
    ULONG64 ticket[2],pending[2],serial,tried;
    PVOID device;
    ULONG down,left,debt,mode,begins,complete,revoked,tries,halts,recovered,shared,faults;
    BOOLEAN online,failed;
} pc;
/* Two independent observations.
 * A lower D0Exit with no corresponding power IRP, or an IRP that
 * returns success despite a failed drain, cannot grant a release. */
static struct {
    ULONG64 ticket[DmaClients],pending[DmaClients];
    ULONG left,down,starts,confirmed,ignored;
    /* Valid until D0Entry or cancellation.
     * Do not count the earlier restore as a completed D0 transition. */
    ULONG64 retired[DmaClients],returning[DmaClients];
    ULONG ready,requested,prepared,rejected,stale,consumed;
} busEdge;
static BOOLEAN BusCompleted(ULONG bit)
{
    if (!g_Op8Features.UfsBranch) return TRUE;
    KIRQL old;
    KeAcquireSpinLock(&pc.lock,&old);
    BOOLEAN ok=(busEdge.down&busEdge.left&bit)==bit;
    for (ULONG n=0;ok && n<DmaClients;n++) {
        if (!(bit&(1u<<n))) continue;
        if (busEdge.pending[n] || !busEdge.ticket[n] || busEdge.ticket[n]!=dma.ticket[n]) ok=FALSE;
    }
    KeReleaseSpinLock(&pc.lock,old);
    return ok;
}
static VOID BusForget(ULONG role)
{
    busEdge.left&=~(1u<<role);busEdge.down&=~(1u<<role);busEdge.pending[role]=0;
    busEdge.retired[role]=busEdge.returning[role]=0;
    busEdge.ready&=~(1u<<role);
}
static VOID PcInit(VOID) { KeInitializeSpinLock(&pc.lock); }
static BOOLEAN PcRole(ULONG role) {return role==DmaWifi || role==DmaModem;}
static BOOLEAN PcParents(VOID)
{
    return Op8PcieSame(PcOtherGds,READ_REGISTER_ULONG(pc.reg[PcOtherGds]),pc.base.after[PcOtherGds]) &&
        Op8PcieSame(PcWifiGds,READ_REGISTER_ULONG(pc.reg[PcWifiGds]),pc.base.after[PcWifiGds]) &&
        Op8PcieSame(PcModemGds,READ_REGISTER_ULONG(pc.reg[PcModemGds]),pc.base.after[PcModemGds]);
}
static BOOLEAN PcLive(VOID)
{
    for (ULONG i=0;i<PcWords;i++)
        if (!pc.reg[i] || !Op8PcieSame(i,READ_REGISTER_ULONG(pc.reg[i]),pc.base.after[i])) return FALSE;
    return TRUE;
}
static VOID PcUnmap(VOID)
{
    for (ULONG n=PcWords;n;n--) {
        if (pc.reg[n-1]) MmUnmapIoSpace((PVOID)pc.reg[n-1],sizeof(ULONG));
        pc.reg[n-1]=NULL;
    }
}
VOID Op8PcieTbuStart(WDFDEVICE d,WDFCMRESLIST raw,WDFCMRESLIST tr)
{
    OP8_PCIE_EXIT a,b;
    if (!g_Op8Features.UfsBranch || !g_Op8Features.RootSets || !g_Op8Features.ExitFence ||
        KeGetCurrentIrql()!=PASSIVE_LEVEL || !Op8MmuList(raw,tr) ||
        WdfCmResourceListGetCount(tr)!=19+UcWords+PcWords ||
        !Op8PcieExitRead(d,&a) || !Op8PcieExitRead(d,&b) || !RtlEqualMemory(&a,&b,sizeof(a))) return;
    EnterSm();
    if (pc.online || pc.failed || pc.debt || !claimed || sm.started || d!=g_Op8PublishedDevice) goto end;
    for (ULONG i=0;i<PcWords;i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r=WdfCmResourceListGetDescriptor(tr,19+UcWords+i);
        ULONG prot=i<2?PAGE_READWRITE:PAGE_READONLY;
        if (!r || !(pc.reg[i]=MmMapIoSpaceEx(r->u.Memory.Start,4,prot|PAGE_NOCACHE))) goto deny;
    }
    pc.base=a;
    if (!PcLive()) goto deny;
    KeMemoryBarrier();
    if (!PcLive()) goto deny;
    KIRQL irql;
    KeAcquireSpinLock(&pc.lock,&irql);
    pc.online=TRUE;pc.mode=PcReady;pc.device=d;
    KeReleaseSpinLock(&pc.lock,irql);
    goto end;
deny:
    pc.mode=PcInvalid;PcUnmap();
end:
    LeaveSm();
}
/* GCC RMWs under pc.lock. Never spin at DISPATCH waiting for a
 * shared vote to decay. A slow HALT is a rollback, never a success.
 * Restore uses the same order as both OnePlus link initializers. */
static BOOLEAN PcSwitch(ULONG i,BOOLEAN on)
{
    if (i>PcDdr || !pc.online) return FALSE;
    ULONG v=READ_REGISTER_ULONG(pc.reg[i]),bit=1u<<i,ref=pc.base.after[i];
    if (v==MAXULONG || ((v^ref)&0x0ffffffeu)) return FALSE;
    if (on && !(pc.debt&bit)) return Op8PcieSame(i,v,ref);
    if (!on) {
        if (!PcParents() || !Op8PcieSame(i,v,ref)) return FALSE;
        pc.debt|=bit;
    }
    if (!!(v&1u)!=!!on) {
        WRITE_REGISTER_ULONG(pc.reg[i],(v&~1u)|(on?1u:0u));
        KeMemoryBarrier();
    }
    for (ULONG j=0;j<8;j++) {
        v=READ_REGISTER_ULONG(pc.reg[i]);
        if (v==MAXULONG || ((v^ref)&0x0ffffffeu)) return FALSE;
        if (on?Running(v):Halted(v)) return TRUE;
        if (j<7) KeStallExecutionProcessor(1);
    }
    return FALSE;
}
static BOOLEAN PcRestore(VOID)
{
    if (!pc.debt) return TRUE;
    /* Reassert both owned requests
     * even if the first readback is delayed. Never clear debt until
     * both requests and both effective states match the boot record. */
    BOOLEAN agg=PcSwitch(PcAgg,TRUE);
    BOOLEAN ddr=PcSwitch(PcDdr,TRUE);
    if (!agg || !ddr || !PcLive()) {
        pc.mode=PcFailed;pc.faults++;pc.failed=TRUE;
        return FALSE;
    }
    pc.debt=0;pc.mode=PcRestored;pc.recovered++;
    return TRUE;
}
static VOID PcResetEdge(ULONG i)
{
    pc.down&=~(1u<<i);pc.left&=~(1u<<i);pc.pending[i]=0;
    if (pc.serial!=MAXULONGLONG) pc.serial++;
    else pc.failed=TRUE;
}
static VOID PcAttach(ULONG role,ULONG64 key)
{
    if (role>=DmaClients || !g_Op8Features.UfsBranch) return;
    KIRQL old;
    KeAcquireSpinLock(&pc.lock,&old);
    BusForget(role);busEdge.ticket[role]=key;
    if (pc.online && PcRole(role)) {
        ULONG i=role-DmaWifi;
        PcResetEdge(i);pc.ticket[i]=key;
        (void)PcRestore();
    }
    KeReleaseSpinLock(&pc.lock,old);
}
/* Receives pre-forward/cancel and successful lower-stack completion.
 * The client serializes calls at DISPATCH_LEVEL, including detach.
 * An obsolete IRP cannot authorize an edge in a new device lifetime. */
static VOID PcEdge(PVOID context,ULONG role,ULONG64 key,ULONG event,ULONG64 seq)
{
    if (KeGetCurrentIrql()!=DISPATCH_LEVEL || role>=DmaClients || !key) return;
    ULONG bit=1u<<role;
    KeAcquireSpinLockAtDpcLevel(&pc.lock);
    if (context!=g_Op8PublishedDevice || key!=busEdge.ticket[role]) {
        KeReleaseSpinLockFromDpcLevel(&pc.lock);
        return;
    }
    BOOLEAN complete=event==PcEndD3 && seq && seq==busEdge.pending[role] &&
                     (busEdge.left&bit);
    BOOLEAN warm=event==PcDemand && seq && role!=DmaDisk &&
        seq==busEdge.retired[role] && (busEdge.down&busEdge.left&bit);
    if (complete) {
        busEdge.retired[role]=seq;
        busEdge.pending[role]=0;busEdge.down|=bit;busEdge.confirmed++;
    } else {
        BusForget(role);
        if (warm) {busEdge.returning[role]=seq;busEdge.requested++;}
        else if (event==PcBeginD3 && seq) {busEdge.pending[role]=seq;busEdge.starts++;}
        else if (event!=PcDemand) busEdge.ignored++;
        /* Reject in-flight root idle before reasserting any vote. */
        Op8LpiResumeBoundary();
    }
    if (pc.online && pc.device==context && PcRole(role)) {
        ULONG i=role-DmaWifi;
        if (pc.ticket[i]==key && complete && seq==pc.pending[i] && (pc.left&(1u<<i))) {
            pc.pending[i]=0;pc.down|=1u<<i;pc.complete++;
            if (!pc.debt) pc.mode=PcObserved;
        } else {
            PcResetEdge(i);
            if (event==PcBeginD3 && seq) {
                pc.pending[i]=seq;pc.begins++;
            } else pc.revoked++;
            /* Bring the branches back before PCI may restore mastering.
             * D0Entry rechecks before the driver may access its BAR. */
            /* A paired V2 D0 restores
             * DRV2 and MMU0 first, then both branches before dispatch.
             * For a cancellation or unpaired demand restore now. */
            if (!warm) (void)PcRestore();
        }
    }
    KeReleaseSpinLockFromDpcLevel(&pc.lock);
    Op8StorageChanged();
}
/* The retained SN12 floor is permanent.
 * Votes above it follow successful per-endpoint power transitions.
 * Serialize this mask with the existing master lifetime (smLock).
 * Never call the RSC from the IRP completion or under pc.lock. */
static BOOLEAN PcHeld(VOID);
static ULONG radioDemand;
static ULONG64 radioEpoch;
static BOOLEAN PcRaiseBus(ULONG role)
{
    if (!PcRole(role)) return TRUE;
    ULONG next=radioDemand|(1u<<(role-DmaWifi));
    /* Preserve a simultaneous wake at
     * the other endpoint even before its D0Entry has been called. */
    KIRQL old;
    KeAcquireSpinLock(&pc.lock,&old);
    for (ULONG r=DmaWifi;r<=DmaModem;r++)
        if (busEdge.returning[r]) next|=1u<<(r-DmaWifi);
    KeReleaseSpinLock(&pc.lock,old);
    if (!Op8RadioBandwidth(next)) return FALSE;
    radioDemand=next;radioEpoch=Op8LpiCheckEpoch();
    return TRUE;
}
static VOID PcLowerBus(VOID)
{
    if (!g_Op8Features.UfsBranch || !claimed || !sm.started ||
        !sm.rail || sm.fault || dma.reservation || tcu.active || tcu.epoch ||
        !(traffic.live&AppsBus) || routes.epoch || Op8FabricFrozen()) return;
    ULONG effective=Op8RadioEffective(radioDemand);
    ULONG next=effective;
    for (ULONG r=DmaWifi;r<=DmaModem;r++) {
        ULONG bit=1u<<r;
        if ((dma.down&dma.seen&dma.joined&bit) && !(dma.awake&bit) &&
            BusCompleted(bit)) next&=~(1u<<(r-DmaWifi));
    }
    /* Root wake provisionally restores
     * the two-client vote. Recompute even if neither device woke. */
    ULONG64 epoch=Op8LpiCheckEpoch();
    if ((next==radioDemand && next==effective && radioEpoch==epoch) ||
        (!next && (!PcHeld() || !BusCompleted((1u<<DmaWifi)|(1u<<DmaModem))))) return;
    if (!Op8RadioBandwidth(next)) {
        if (Op8MmuBusBroken()) {sm.reason=21;sm.fault=TRUE;}
        return;
    }
    ULONG retired=(effective&~next)<<DmaWifi;
    if (!BusCompleted(retired)) {
        if (!Op8RadioBandwidth(PcBoth)) {sm.reason=21;sm.fault=TRUE;}
        else radioDemand=PcBoth;
    } else {radioDemand=next;radioEpoch=epoch;}
}
static BOOLEAN PcMasterEnter(ULONG role,ULONG64 key)
{
    if (role>=DmaClients || !g_Op8Features.UfsBranch) return TRUE;
    if (!PcRaiseBus(role)) return FALSE;
    KIRQL old;
    KeAcquireSpinLock(&pc.lock,&old);
    BOOLEAN ok=TRUE;
    if (busEdge.ticket[role]==key) {
        if (busEdge.returning[role]) {
            ok=!!(busEdge.ready&(1u<<role));
            if (ok) busEdge.consumed++;
        }
        if (ok) BusForget(role);
    }
    if (pc.online && PcRole(role)) {
        ULONG i=role-DmaWifi;
        PcResetEdge(i);
        ok=ok && pc.ticket[i]==key && PcRestore() && (!pc.tries || PcLive());
        if (!ok) pc.failed=TRUE;
    }
    KeReleaseSpinLock(&pc.lock,old);
    return ok;
}
static VOID PcMasterLeave(ULONG role,ULONG64 key,BOOLEAN quiet)
{
    if (role>=DmaClients || !g_Op8Features.UfsBranch) return;
    KIRQL old;
    KeAcquireSpinLock(&pc.lock,&old);
    if (busEdge.ticket[role]==key) {
        if (quiet && busEdge.pending[role]) busEdge.left|=1u<<role;
        else BusForget(role);
    }
    if (pc.online && PcRole(role) && pc.ticket[role-DmaWifi]==key) {
        ULONG i=role-DmaWifi;
        if (quiet && pc.pending[i]) pc.left|=1u<<i;
        else {PcResetEdge(i);(void)PcRestore();}
    }
    KeReleaseSpinLock(&pc.lock,old);
}
static BOOLEAN PcReadyLocked(VOID)
{
    const ULONG need=(1u<<DmaWifi)|(1u<<DmaModem);
    return pc.online && pc.device==g_Op8PublishedDevice && !pc.failed &&
        (busEdge.left&busEdge.down&need)==need &&
        pc.left==PcBoth && pc.down==PcBoth && !pc.pending[0] && !pc.pending[1] &&
        pc.ticket[0] && pc.ticket[1] && pc.ticket[0]==dma.ticket[DmaWifi] &&
        pc.ticket[1]==dma.ticket[DmaModem] && !(dma.awake&need) &&
        (dma.joined&dma.down&dma.seen&need)==need;
}
static BOOLEAN PcHeld(VOID)
{
    KIRQL old;
    KeAcquireSpinLock(&pc.lock,&old);
    BOOLEAN ok=!pc.online || (PcReadyLocked() && pc.serial==pc.tried &&
        ((pc.debt==PcBoth && pc.mode==PcParked) || (!pc.debt && pc.mode==PcRetained)));
    KeReleaseSpinLock(&pc.lock,old);
    return ok;
}
/* Called after both D3 completions. No whole-platform DMA or
 * translation protection is implied. USB and storage do not use
 * either branch, and HLOS1 TCU/domain votes remain pinned. */
static VOID PcReconcile(VOID)
{
    if (!pc.online || !claimed || !sm.started || sm.fault || !sm.rail ||
        dma.reservation || tcu.epoch || tcu.active || routes.epoch ||
        !(traffic.live&AppsBus) || !TcuOn() || !Op8TcuBusHeld() || Op8FabricFrozen()) return;
    KIRQL old;
    KeAcquireSpinLock(&pc.lock,&old);
    BOOLEAN attempt=PcReadyLocked() && !pc.debt && pc.serial!=pc.tried;
    KeReleaseSpinLock(&pc.lock,old);
    if (!attempt || !Op8ExitEnter()) return;
    /* Route capture may map two
     * coherent banks and therefore runs before taking pc.lock. */
    if (!HrPrepare(NULL,HrRadios)) {Op8ExitLeave();return;}
    KeAcquireSpinLock(&pc.lock,&old);
    if (PcReadyLocked() && !pc.debt && pc.tried!=pc.serial) {
        pc.tried=pc.serial;
        if (!PcLive()) {
            pc.failed=TRUE;pc.mode=PcInvalid;
        } else {
            pc.tries++;
            if (PcSwitch(PcDdr,FALSE) && PcSwitch(PcAgg,FALSE) && PcParents() &&
                Halted(READ_REGISTER_ULONG(pc.reg[PcDdr])) &&
                Halted(READ_REGISTER_ULONG(pc.reg[PcAgg]))) {
                pc.mode=PcParked;pc.halts++;
                HrArm(HrRadios);
            } else if (PcRestore()) {
                pc.shared++;pc.mode=PcRetained;
            }
        }
    }
    KeReleaseSpinLock(&pc.lock,old);
    Op8ExitLeave();
}
static VOID PcStopLocked(VOID)
{
    if (g_Op8Features.UfsBranch && radioDemand && Op8TcuBusHeld())
        (void)Op8RadioBandwidth(PcBoth);
    radioDemand=0;radioEpoch=0;
    KIRQL old;
    KeAcquireSpinLock(&pc.lock,&old);
    if (pc.online) {
        if (!PcRestore()) sm.fault=TRUE;
        PcResetEdge(0);PcResetEdge(1);
        pc.ticket[0]=pc.ticket[1]=0;pc.online=FALSE;pc.device=NULL;
    }
    RtlZeroMemory(&busEdge,sizeof(busEdge));
    KeReleaseSpinLock(&pc.lock,old);
    PcUnmap();
}
VOID Op8PcieTbuReport(ULONG *out)
{
    KIRQL old;
    KeAcquireSpinLock(&pc.lock,&old);
    ULONG r[16]={1,pc.online,pc.mode,pc.left,pc.down,pc.debt,pc.begins,pc.complete,
        pc.revoked,pc.tries,pc.halts,pc.recovered,pc.shared,pc.faults,pc.failed,pc.base.attempt};
    RtlCopyMemory(out,r,sizeof(r));
    KeReleaseSpinLock(&pc.lock,old);
}
VOID Op8BusEdgeReport(ULONG *out)
{
    KIRQL old;
    KeAcquireSpinLock(&pc.lock,&old);
    ULONG bound=0,pending=0;
    for (ULONG i=0;i<DmaClients;i++) {
        if (busEdge.ticket[i]) bound|=1u<<i;
        if (busEdge.pending[i]) pending|=1u<<i;
    }
    ULONG r[8]={1,bound,pending,busEdge.left,busEdge.down,busEdge.starts,busEdge.confirmed,busEdge.ignored};
    RtlCopyMemory(out,r,sizeof(r));
    KeReleaseSpinLock(&pc.lock,old);
}
/* PCIe may restore mastering
 * below EvtDeviceD0Entry. Complete the MMU, rail, and bus phases
 * while the IRP is still above the bus. Never query another PnP
 * stack, send a power IRP or wait for another stack's D0 here.
 * Initial startup and the paging disk stay on their original path. */
static NTSTATUS PcBeforePower(PVOID ctx,ULONG role,ULONG64 key,ULONG64 seq)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || role>=DmaClients || role==DmaDisk ||
        !seq || !key || !ctx || !g_Op8Features.UfsBranch) return STATUS_INVALID_PARAMETER;
    EnterSm();
    ULONG bit=1u<<role;
    KIRQL old;
    KeAcquireSpinLock(&pc.lock,&old);
    BOOLEAN valid=ctx==g_Op8PublishedDevice && MasterBound(ctx,role,key) &&
        busEdge.ticket[role]==key && busEdge.returning[role]==seq && !(busEdge.ready&bit);
    KeReleaseSpinLock(&pc.lock,old);
    if (!valid) {LeaveSm();return STATUS_INVALID_DEVICE_STATE;}
    Op8ExitWakeBus();
    BOOLEAN ok=ResumeBeforeAccessLocked() && MasterBound(ctx,role,key) &&
        !dma.reservation && !tcu.active && !tcu.epoch && !routes.epoch &&
        !sm.fault && claimed && sm.started && sm.rail && !Op8FabricFrozen() &&
        TcuEnsure() && TcuOn() &&
        ((traffic.enrolled&AppsBus)?Op8TcuBusHeld():(!hr.pending && !tcReq.debt));
    if (ok) ok=role==DmaUsb?Op8UsbBandwidth(TRUE):PcRaiseBus(role);
    if (ok) ok=HrCheck(bit,NULL,FALSE);
    KeAcquireSpinLock(&pc.lock,&old);
    if (busEdge.ticket[role]!=key || busEdge.returning[role]!=seq ||
        ctx!=g_Op8PublishedDevice) {
        busEdge.stale++;ok=FALSE;
    } else {
        if (pc.online && PcRole(role)) {
            /* A failed readback must not strand an owned clock
             * request. Keep the early attempt separate from admission. */
            BOOLEAN restored=PcRestore();
            ok=ok && restored && !pc.failed && pc.ticket[role-DmaWifi]==key &&
                (!pc.tries || PcLive());
        }
        if (ok) {busEdge.ready|=bit;busEdge.prepared++;}
        else busEdge.rejected++;
    }
    KeReleaseSpinLock(&pc.lock,old);
    LeaveSm();
    Op8StorageChanged();
    return ok?STATUS_SUCCESS:STATUS_DEVICE_HARDWARE_ERROR;
}
VOID Op8BusReturnReport(ULONG *out)
{
    KIRQL old;
    KeAcquireSpinLock(&pc.lock,&old);
    ULONG waiting=0,retired=0;
    for (ULONG i=0;i<DmaClients;i++) {
        if (busEdge.retired[i]) retired|=1u<<i;
        if (busEdge.returning[i]) waiting|=1u<<i;
    }
    ULONG r[]={1,retired,waiting,busEdge.ready,busEdge.requested,busEdge.prepared,
        busEdge.consumed,busEdge.rejected,busEdge.stale};
    RtlCopyMemory(out,r,sizeof(r));
    KeReleaseSpinLock(&pc.lock,old);
}
/* The first D0 returns before
 * late binding. Only the modem thread waits for a complete lease.
 * An inherited PCIe clock need not be transferable to be usable. */
static NTSTATUS PcMhiPermit(PVOID ctx,ULONG role,ULONG64 key)
{
    if (role!=DmaModem || !ctx || !key || KeGetCurrentIrql()!=PASSIVE_LEVEL ||
        !HrEnabled()) return STATUS_INVALID_PARAMETER;
    EnterSm();
    NTSTATUS st=STATUS_DEVICE_NOT_READY;
    ULONG bit=1u<<role;
    if (!MasterBound(ctx,role,key) || ctx!=g_Op8PublishedDevice || sm.fault ||
        !claimed || !sm.started || !sm.rail || !((dma.awake&dma.seen)&bit) ||
        (dma.down&bit) || dma.revoked || dma.restarting || dma.reservation) {
        st=STATUS_INVALID_DEVICE_STATE;
    } else if (UfsPaired() && appsD0 && tcu.entered && storageCb.online && Op8LpiAcquire()) {
        st=STATUS_DEVICE_HARDWARE_ERROR;
        if (!tcu.active && !tcu.epoch && !routes.epoch && !tcReq.debt &&
            !Op8FabricFrozen() && Op8ResumeFabric() && TcuOn() && Op8TcuBusHeld() &&
            PcRaiseBus(role) && HrCollect(NULL,TRUE)) {
            KIRQL old;
            KeAcquireSpinLock(&pc.lock,&old);
            if (busEdge.ticket[role]==key && !busEdge.pending[role] &&
                !busEdge.returning[role] && !(busEdge.down&bit) && !pc.failed &&
                !pc.debt && (!pc.online || (pc.ticket[1]==key && PcLive())))
                st=STATUS_SUCCESS;
            KeReleaseSpinLock(&pc.lock,old);
        }
        Op8LpiRelease();
    }
    LeaveSm();
    return st;
}
static NTSTATUS PcPublish(WDFDEVICE d,const INTERFACE *header)
{
    OP8_BUS_EDGE_V2 v={0};
    v.notify.header=*header;v.notify.header.Size=sizeof(v);v.notify.header.Version=2;
    v.notify.edge=PcEdge;v.before=PcBeforePower;v.permit=PcMhiPermit;
    WDF_QUERY_INTERFACE_CONFIG cfg;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&cfg,&v.notify.header,&Op8BusEdgeV2Guid,NULL);
    return WdfDeviceAddQueryInterface(d,&cfg);
}
