/* SPDX-License-Identifier: MIT
 *  IN2010 host branch loan on retained MMU0.
 * UFS0 supplies the HCI aperture for read-only D0Exit sampling. PEP0
 * owns the two separate GCC CBCR requests. No commands, PHY, reset,
 * SMMU register, queue bases or descriptor memory are written or saved.
 * Normal paths are serialized with the D0 gate under smLock.
 */
enum { UbNoOffer,UbInvalid,UbReady,UbNoDma,UbBusy,UbNoFloor,UbTransition,
       UbWithdrew,UbRetracted,UbOn,UbLost,UbVeto };
static struct {
    volatile ULONG *gcc[UcWords],*hci;
    OP8_UFS_EXIT grant;
    ULONG64 ticket,epoch,attempt,revoking;
    ULONG reason,samples,passes,parks,restores,undo,failures;
    BOOLEAN quiet;
    volatile LONG active,readers,veto,debt;
} ub;
static BOOLEAN UbParents(VOID)
{
    for (ULONG i=0;i<UcWords;i++)
        if (!(UcVotes&(1u<<i)) &&
            !Op8UfsSame(i,READ_REGISTER_ULONG(ub.gcc[i]),ub.grant.after[i])) return FALSE;
    return TRUE;
}
static BOOLEAN UbLive(VOID)
{
    for (ULONG i=0;i<UcWords;i++)
        if (!ub.gcc[i] || !Op8UfsSame(i,READ_REGISTER_ULONG(ub.gcc[i]),ub.grant.after[i]))
            return FALSE;
    return TRUE;
}
static VOID UbRelease(VOID)
{
    InterlockedExchange(&ub.active,0);
    while (InterlockedCompareExchange(&ub.readers,0,0)) KeStallExecutionProcessor(1);
    if (ub.hci) MmUnmapIoSpace((PVOID)ub.hci,PAGE_SIZE);
    ub.hci=NULL;ub.quiet=FALSE;ub.ticket=ub.epoch=ub.attempt=ub.revoking=0;
    for (ULONG i=UcWords;i;i--) {
        if (ub.gcc[i-1]) MmUnmapIoSpace((PVOID)ub.gcc[i-1],sizeof(ULONG));
        ub.gcc[i-1]=NULL;
    }
}
VOID Op8UfsBranchStart(WDFDEVICE d,WDFCMRESLIST raw,WDFCMRESLIST tr)
{
    OP8_UFS_EXIT a,b;
    if (!g_Op8Features.UfsBranch || KeGetCurrentIrql()!=PASSIVE_LEVEL ||
        !g_Op8Features.RootSets || !g_Op8Features.ExitFence ||
        !Op8MmuList(raw,tr) || !Op8UfsExitRead(d,&a) || !Op8UfsExitRead(d,&b) ||
        !RtlEqualMemory(&a,&b,sizeof(a))) return;
    EnterSm();
    if (!claimed || ub.active || ub.debt || ub.veto || sm.started || d!=g_Op8PublishedDevice)
        goto done;
    ub.reason=UbInvalid;
    for (ULONG i=0;i<UcWords;i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc=WdfCmResourceListGetDescriptor(tr,i+19);
        ULONG flags=(UcVotes&(1u<<i))?PAGE_READWRITE:PAGE_READONLY;
        if (!desc || !(ub.gcc[i]=MmMapIoSpaceEx(desc->u.Memory.Start,sizeof(ULONG),
                                                flags|PAGE_NOCACHE))) goto failed;
    }
    ub.grant=a;
    if (!UbLive()) goto failed;
    KeMemoryBarrier();
    if (!UbLive()) goto failed;
    ub.reason=UbReady;
    InterlockedExchange(&ub.active,1);
    goto done;
failed:
    UbRelease();
done:
    LeaveSm();
}
static BOOLEAN UbDiskRange(const CM_PARTIAL_RESOURCE_DESCRIPTOR *r)
{
    return r && r->Type==CmResourceTypeMemory && r->Flags==CM_RESOURCE_MEMORY_READ_WRITE &&
        r->ShareDisposition==CmResourceShareDeviceExclusive &&
        r->u.Memory.Start.QuadPart==0x1d84000 && r->u.Memory.Length==0x14000;
}
static NTSTATUS UbBind(PVOID ctx,PDEVICE_OBJECT pdo,ULONG64 key,
        const CM_PARTIAL_RESOURCE_DESCRIPTOR *raw,const CM_PARTIAL_RESOURCE_DESCRIPTOR *tr)
{
    if (!pdo || !key || KeGetCurrentIrql()!=PASSIVE_LEVEL ||
        !UbDiskRange(raw) || !UbDiskRange(tr) || !DmaIdentity(pdo,DmaDisk)) return STATUS_INVALID_PARAMETER;
    NTSTATUS st=STATUS_DEVICE_NOT_READY;
    EnterSm();
    if (ub.active && !ub.veto && !ub.hci && !ub.debt && claimed && sm.started &&
        ctx==g_Op8PublishedDevice && dma.diskPdo==pdo && MasterBound(ctx,DmaDisk,key) &&
        !dma.reservation && !sm.fault && !tcu.epoch && !tcu.active) {
        ub.hci=MmMapIoSpaceEx(tr->u.Memory.Start,PAGE_SIZE,PAGE_READONLY|PAGE_NOCACHE);
        if (ub.hci) {ub.ticket=key;st=STATUS_SUCCESS;}
        else st=STATUS_INSUFFICIENT_RESOURCES;
    }
    LeaveSm();
    return st;
}
static ULONG UbRead(ULONG off) {return READ_REGISTER_ULONG(ub.hci+(off>>2));}
static BOOLEAN UbStopped(VOID)
{
    /* CAP and VER come from this board's
     * UFSHCI. A command doorbell at zero alone does not stop a list. */
    /* UFSHCI IS: reset, UIC error, test,
     * link loss, device/UTP/controller/bus/crypto faults. Successful
     * command completion and Hibern8 status are not errors. */
    return UbRead(0)==0x1587031fu && UbRead(8)==0x300u && UbRead(0x34)==0 &&
        UbRead(0x30)!=MAXULONG && !(UbRead(0x20)&0x7188eu) &&
        !UbRead(0x58) && !UbRead(0x60) && !UbRead(0x78) && !UbRead(0x80) &&
        UbRead(0x34)==0;
}
static VOID UbD0Exit(ULONG64 key,ULONG proof)
{
    ub.quiet=FALSE;
    if (!ub.active || !ub.hci || ub.ticket!=key || ub.debt || ub.veto ||
        proof!=DmaRuntimeD3 || !(dma.awake&(1u<<DmaDisk))) return;
    ub.reason=UbNoFloor;
    if (!claimed || !sm.started || sm.fault || dma.reservation || tcu.active || tcu.epoch ||
        routes.epoch || !(traffic.live&AppsBus) || !Op8UfsBandwidthHeld() || !Op8ExitEnter()) return;
    /* Still inside the lower D0Exit. Never read the HCI on the later
     * idle worker, on removal, or when the HBA has already lost AXI. */
    ub.reason=UbBusy;ub.samples++;
    if (!ub.veto && UbLive() && TcuOn() && UbStopped()) {
        KeMemoryBarrier();
        if (!ub.veto && UbLive() && UbStopped() && UbLive()) {
            ub.quiet=TRUE;ub.passes++;ub.reason=UbReady;
        }
    }
    Op8ExitLeave();
}
static BOOLEAN UbSet(ULONG i,BOOLEAN up)
{
    if ((i!=UcAggWord && i!=UcAxiWord) || !ub.active || !UbParents()) return FALSE;
    ULONG mask=1u<<i,ref=ub.grant.after[i],v=READ_REGISTER_ULONG(ub.gcc[i]);
    if (v==MAXULONG || ((v^ref)&0x0ffffffeu)) return FALSE;
    if (!up) {
        if (!Op8UfsSame(i,v,ref) || ub.veto) return FALSE;
        InterlockedOr(&ub.debt,(LONG)mask);
        if (ub.veto) return FALSE;
    } else if (!(ub.debt&mask)) return Op8UfsSame(i,v,ref);
    if (!!(v&1u)!=!!up) {
        WRITE_REGISTER_ULONG(ub.gcc[i],(v&~1u)|(up?1u:0u));
        KeMemoryBarrier();
    }
    for (ULONG n=0;n<500;n++) {
        ULONG got=READ_REGISTER_ULONG(ub.gcc[i]);
        if (got==MAXULONG || ((got^ref)&0x0ffffffeu) || (!up && ub.veto)) return FALSE;
        if (up?Running(got):Halted(got)) return TRUE;
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}
/* Registration permanently vetoes further
 * loans. No blocking lock, no UFS reads, no high-IRQL PowerOn promise.
 * Only reassert requests already borrowed by this instance. The
 * normal passive owner verifies them again and retires the debt. */
VOID Op8UfsDumpReclaim(VOID)
{
    if (!g_Op8Features.UfsBranch) return;
    InterlockedExchange(&ub.veto,1);
    InterlockedIncrement(&ub.readers);
    if (InterlockedCompareExchange(&ub.active,0,0) && ub.debt) {
        const ULONG order[]={UcAxiWord,UcAggWord};
        for (ULONG k=0;k<2;k++) {
            ULONG i=order[k];
            if (!(ub.debt&(1u<<i))) continue;
            ULONG v=READ_REGISTER_ULONG(ub.gcc[i]);
            if (v!=MAXULONG && !((v^ub.grant.after[i])&0x0ffffffeu) && !(v&1u)) {
                WRITE_REGISTER_ULONG(ub.gcc[i],v|1u);
                KeMemoryBarrier();
            }
        }
    }
    InterlockedDecrement(&ub.readers);
}
static BOOLEAN UbRestore(VOID)
{
    if (!ub.debt) return TRUE;
    if (UbSet(UcAxiWord,TRUE) && UbSet(UcAggWord,TRUE) && UbLive()) {
        InterlockedExchange(&ub.debt,0);
        ub.revoking=ub.epoch=0;ub.restores++;ub.reason=UbOn;
        return TRUE;
    }
    ub.failures++;ub.reason=UbLost;
    sm.fault=TRUE;sm.reason=20;
    return FALSE;
}
static BOOLEAN UbWake(VOID)
{
    ub.quiet=FALSE;
    if (!ub.debt) return TRUE;
    if (!Op8ExitEnter()) return FALSE;
    BOOLEAN ok=UbRestore();
    Op8ExitLeave();
    return ok;
}
static BOOLEAN UbValid(ULONG64 stamp)
{
    ULONG bit=1u<<DmaDisk;
    return stamp && ub.active && ub.quiet && !ub.veto && BusCompleted(bit) &&
           ub.ticket && ub.ticket==CurrentDiskTicket() &&
           (dma.down&dma.seen&bit) && !(dma.awake&bit) && !dma.reservation &&
           !dma.restarting && !sm.fault && claimed && sm.started && sm.rail &&
           !Op8FabricFrozen() && !tcu.active && !tcu.epoch && Op8UfsIdleEpoch()==stamp;
}
static BOOLEAN UbPark(ULONG64 stamp)
{
    if (!ub.active) return !ub.debt;
    if (ub.veto) {ub.reason=UbVeto;return FALSE;}
    if (ub.debt) return ub.debt==UcVotes && ub.epoch==stamp && UbValid(stamp);
    if (!ub.hci || !ub.ticket) {ub.reason=UbNoDma;return FALSE;}
    if (!UbValid(stamp) || ub.attempt==stamp || routes.epoch || !(traffic.live&AppsBus) ||
        !TcuOn() || !Op8UfsBandwidthHeld() || !Op8ExitEnter()) return FALSE;
    ub.attempt=stamp;ub.reason=UbTransition;
    BOOLEAN ok=UbLive() && UbValid(stamp) && UbSet(UcAggWord,FALSE) &&
        UbValid(stamp) && Halted(READ_REGISTER_ULONG(ub.gcc[UcAggWord])) &&
        UbSet(UcAxiWord,FALSE) && UbValid(stamp) && UbParents() &&
        Halted(READ_REGISTER_ULONG(ub.gcc[UcAggWord])) &&
        Halted(READ_REGISTER_ULONG(ub.gcc[UcAxiWord]));
    if (ok) {
        ub.epoch=stamp;ub.parks++;ub.reason=UbWithdrew;
    } else {
        ub.undo++;
        if (UbRestore()) ub.reason=UbRetracted;
    }
    Op8ExitLeave();
    return ok;
}
static BOOLEAN UbRetained(VOID)
{
    if (!ub.active) return !ub.debt;
    return ub.debt==UcVotes && UbValid(ub.epoch) && UbParents() &&
        Halted(READ_REGISTER_ULONG(ub.gcc[UcAggWord])) &&
        Halted(READ_REGISTER_ULONG(ub.gcc[UcAxiWord]));
}
static VOID UbDetach(VOID)
{
    if (ub.debt && !UbRestore()) InterlockedExchange(&ub.veto,1);
    if (ub.hci) MmUnmapIoSpace((PVOID)ub.hci,PAGE_SIZE);
    ub.hci=NULL;ub.ticket=ub.epoch=ub.attempt=ub.revoking=0;ub.quiet=FALSE;
}
static VOID UfsGccStopLocked(VOID)
{
    if (ub.debt) {
        (void)Op8StorageBandwidth(TRUE);
        if (!UbRestore()) InterlockedExchange(&ub.veto,1);
    }
    UbRelease();
}
VOID Op8UfsBranchReport(ULONG *out)
{
    EnterSm();
    ULONG row[16]={1,g_Op8Features.UfsBranch,(ULONG)ub.active,!!ub.hci,ub.reason,
        ub.quiet,(ULONG)ub.debt,(ULONG)ub.veto,ub.samples,ub.passes,ub.parks,
        ub.restores,ub.undo,ub.failures,!!ub.epoch,ub.grant.attempt};
    RtlCopyMemory(out,row,sizeof(row));
    LeaveSm();
}
