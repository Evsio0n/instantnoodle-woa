/* SPDX-License-Identifier: MIT
 *  The AP's temporary MMU0 clock and GDS
 * loan is separate from the GPU SMMU lease. Called under smLock.
 * Do not change any SMR, translation register, SMMU control or UFS word.
 * The platform owns the DMA fence and the saved translation context.
 */
static struct {
    ULONG64 epoch,word,owner;
    ULONG entered,down,kind,active,changed,preClock,preGds;
    ULONG entries,success,aborts,restores,faults,wake;
} tcu;
#include "PEP_TcuRoutes.inc"

static BOOLEAN TcuIdleEdge(ULONG64 word)
{
    Op8Demand demand=Op8DescribeDemand(word);
    return claimed && sm.started && sm.rail && !sm.fault && sm.publisher && !Op8VideoPinned() &&
        MpCheck(MpApps,TRUE) && tcu.owner && sm.ticket[GateApps]==tcu.owner && tcu.entered && tcu.down &&
        sm.tcuState==(0x100u|PowerDeviceD3) && demand.complete && !demand.clients &&
        Op8DemandCode((ULONG)word,GateApps,0)==2 && word==Op8DemandSnapshot() &&
        !sm.awake && ReadyToRetire() && Quiet() && Op8FabricFrozen();
}
/* A transition may temporarily borrow an existing floor. Do not move its
 * ownership into sm.own, and always restore the exact initial request. */
static BOOLEAN TcuSet(ULONG reg,BOOLEAN up)
{
    BOOLEAN domain=reg==MgTcuDomain;
    /* Preserve every non-FSM clock bit,
     * including HW_CTL. Domain status has different semantics. */
    ULONG mask=domain?(ACTIVE|1u):0xf0000001u;
    ULONG expected=domain?tcu.preGds:tcu.preClock;
    ULONG v=Sample(reg);
    if (v==MAXULONG || ((v^expected)&~mask)!=0) return FALSE;
    ULONG low=(ULONG)(up!=domain);
    if ((v&1u)!=low) {
        if (!up && (!MastersHeldLocked(tcu.epoch) || !TcuIdleEdge(tcu.word) ||
                    Sample(reg)!=v)) return FALSE;
        tcu.changed|=1u<<reg;
        /* A release requires three live
         * completion tokens. Restores must also work after revocation. */
        if (!up) {
            if (!MpReleaseWord(reg,v,(v&~1u)|low)) return FALSE;
        } else WRITE_REGISTER_ULONG((volatile ULONG *)sm.map[reg],(v&~1u)|low);
        KeMemoryBarrier();
        KeStallExecutionProcessor(1);
    }
    for (ULONG i=0;i<500;i++) {
        ULONG got=Sample(reg);
        if (got==MAXULONG || ((got^expected)&~mask)) return FALSE;
        /* Clock bit 31 means halted. GDS bit 31 means powered. */
        if ((got&1u)==low && (domain?(!!(got&ACTIVE)==!!up):
            (up?Op8BranchOn(got):Op8BranchHalted(got)))) return TRUE;
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}
static BOOLEAN TcuRestoreLocked(VOID)
{
    if (!tcu.active) return TRUE;
    if (!claimed || !sm.started || !sm.rail ||
        ((tcu.changed&(1u<<MgTcuDomain)) && !TcuSet(MgTcuDomain,TRUE)) ||
        ((tcu.changed&(1u<<MgTcu)) && !TcuSet(MgTcu,TRUE)) || !TcuOn()) {
        sm.reason=11;sm.fault=TRUE;tcu.faults++;
        return FALSE;
    }
    tcu.active=0;tcu.changed=0;tcu.restores++;
    return TRUE;
}
static BOOLEAN TcuInterruptLocked(VOID)
{
    if (!tcu.active) return TRUE;
    tcu.wake=1;
    return TcuRestoreLocked();
}
NTSTATUS Op8TcuPrepare(ULONG64 epoch,ULONG64 word,ULONG grants)
{
    ULONG kind=g_Op8Features.TcuRetention;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !epoch || !word ||
        (kind!=1 && kind!=2) || !g_Op8Features.SleepTcs ||
        (grants!=TcuClockRights && grants!=TcuDomainRights) ||
        (kind==2 && grants!=TcuDomainRights)) return STATUS_ACCESS_DENIED;
    if (!Op8StorageTcuWindow(epoch,kind) || !Op8SleepCanEnter(word))
        return STATUS_DEVICE_BUSY;
    EnterSm();
    NTSTATUS st=STATUS_DEVICE_BUSY;
    /* Catch a D0 race even between grant
     * validation and the first TCU write. */
    if (tcu.epoch || tcu.active || !MastersHeldLocked(epoch) ||
        !TcuIdleEdge(word) || !TcuOn()) goto done;
    tcu.preGds=Sample(MgTcuDomain);tcu.preClock=Sample(MgTcu);
    if ((tcu.preGds&(ACTIVE|7u))!=ACTIVE || !Running(tcu.preClock)) goto done;
    /* No full collapse if the firmware did not retain the domain's flops. */
    if (kind==2 && !(tcu.preGds&(1u<<11))) {st=STATUS_NOT_SUPPORTED;goto done;}
    /* Double collect only under the platform
     * DMA fence. Verify again after restoration, even on a partial entry. */
    if (!CaptureRoutes(epoch)) {st=STATUS_DEVICE_NOT_READY;goto done;}
    if (!MastersHeldLocked(epoch) || !TcuIdleEdge(word)) goto done;
    tcu.entries++;tcu.kind=kind;tcu.epoch=epoch;tcu.word=word;
    tcu.wake=0;tcu.active=1;tcu.changed=0;
    if (!TcuSet(MgTcu,FALSE) || !MastersHeldLocked(epoch) || !TcuIdleEdge(word) ||
        (kind==2 && (!TcuSet(MgTcuDomain,FALSE) || !MastersHeldLocked(epoch) || !TcuIdleEdge(word)))) {
        tcu.aborts++;
        if (TcuRestoreLocked()) {tcu.epoch=0;st=STATUS_TRANSACTION_ABORTED;}
        else st=STATUS_DEVICE_HARDWARE_ERROR;
        goto done;
    }
    tcu.success++;st=STATUS_SUCCESS;
done:
    LeaveSm();
    return st;
}
BOOLEAN Op8TcuConfirm(ULONG64 epoch,ULONG64 word)
{
    if (!epoch || KeGetCurrentIrql()!=PASSIVE_LEVEL ||
        !Op8StorageTcuWindow(epoch,g_Op8Features.TcuRetention)) return FALSE;
    EnterSm();
    BOOLEAN ok=tcu.active && tcu.epoch==epoch && MastersHeldLocked(epoch) && tcu.word==word && !tcu.wake &&
        TcuIdleEdge(word) && Halted(Sample(MgTcu)) &&
        (Sample(MgTcuDomain)&(ACTIVE|7u))==(tcu.kind==2?1:ACTIVE);
    LeaveSm();
    return ok;
}
BOOLEAN Op8TcuResume(ULONG64 epoch)
{
    if (!epoch || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    EnterSm();
    BOOLEAN ok=epoch==tcu.epoch && TcuRestoreLocked() && claimed && TcuOn();
    if (ok) tcu.epoch=0;
    LeaveSm();
    return ok;
}
VOID Op8TcuIdleReport(ULONG *out)
{
    EnterSm();
    ULONG a[14]={1,tcu.entered,tcu.down,tcu.kind,tcu.active,tcu.changed,tcu.preClock,
        tcu.preGds,tcu.entries,tcu.success,tcu.aborts,tcu.restores,tcu.faults,tcu.wake};
    RtlCopyMemory(out,a,sizeof(a));LeaveSm();
}
