/* SPDX-License-Identifier: MIT
 *  Return only a temporary APSS clock
 * request introduced by this boot. Never force HW_CTL or a TCU
 * power transition. Existing XBL requests and the active XO floor
 * remain pinned. A stable original clock without our vote is required.
 *
 * The passive path holds smLock. The early D0 path uses just the
 * spin lock and the existing always-on GCC word. No SMMU registers
 * are accessed until the complete passive restore has succeeded.
 */
enum { TcMissing,TcPinned,TcSoftware,TcAvailable,TcForeign,TcShared,
       TcEarly,TcRestored,TcRollback,TcVeto,TcFailed };
static struct {
    OP8_TCU_EXIT boot;
    KSPIN_LOCK fast;
    volatile LONG64 seq,issued,arcToken;
    volatile LONG debt,early,rescan;
    BOOLEAN sent;
    ULONG valid,canReturn,reason,tries,returned,reasserted,restores,raced;
    ULONG blocked,unexpectedHalt,unknown,faults,lastClock,lastGds;
    ULONG64 route;
} tcReq;
static VOID TcInit(VOID) {KeInitializeSpinLock(&tcReq.fast);}
static ULONG64 TcSequence(VOID) {return (ULONG64)InterlockedCompareExchange64(&tcReq.seq,0,0);}
static VOID TcAttach(const OP8_TCU_EXIT *grant)
{
    if (!grant || !claimed || !sm.rail || !TcuOn() || !Op8XoCurrent()) return;
    tcReq.boot=*grant;
    tcReq.valid=1;
    if (grant->flags&TcInherited) {tcReq.reason=TcPinned;return;}
    if (!Op8TcuMayReturn(grant)) {tcReq.reason=TcSoftware;return;}
    if (!Op8TcuSame(Sample(MgTcu),grant->after) || Sample(MgTcuDomain)!=grant->domain) {
        tcReq.reason=TcForeign;return;
    }
    tcReq.reason=TcAvailable;tcReq.canReturn=1;
}
static BOOLEAN TcDomainPresent(VOID)
{
    tcReq.lastGds=READ_REGISTER_ULONG((volatile ULONG *)sm.map[MgTcuDomain]);
    return tcReq.lastGds==tcReq.boot.domain;
}
/* Caller holds fast. Set only CLK_ENABLE, preserving all other bits.
 * A bounded fast attempt cannot discharge the passive owner's debt. */
static BOOLEAN TcSetLocal(ULONG limit)
{
    if (!claimed || !tcReq.valid || !tcReq.debt || !TcDomainPresent()) return FALSE;
    volatile ULONG *reg=(volatile ULONG *)sm.map[MgTcu];
    ULONG v=READ_REGISTER_ULONG(reg);
    if (v==MAXULONG || ((v^tcReq.boot.after)&0x0ffffffeu)) return FALSE;
    if (!(v&1u) && !tcReq.sent) {
        /* Never submit a second restore
         * while a prior write to this same bit is unconfirmed. */
        tcReq.sent=TRUE;
        WRITE_REGISTER_ULONG(reg,v|1u);
        KeMemoryBarrier();
        tcReq.reasserted++;
    }
    for (ULONG step=0;step<limit;step++) {
        v=READ_REGISTER_ULONG(reg);
        tcReq.lastClock=v;
        if (v==MAXULONG || ((v^tcReq.boot.after)&0x0ffffffeu)) return FALSE;
        if (Op8TcuSame(v,tcReq.boot.after)) return TcDomainPresent();
        if (step+1<limit) KeStallExecutionProcessor(1);
    }
    return FALSE;
}
/* Invalidate a pending grant even if the wake races the last check.
 * The high-level processor notification only publishes a sequence. */
VOID Op8TcuEarlyDemand(VOID)
{
    if (!g_Op8Features.RootSets) return;
    InterlockedIncrement64(&tcReq.seq);
    InterlockedExchange64(&tcReq.arcToken,0);
    if (!InterlockedCompareExchange(&tcReq.debt,0,0) ||
        KeGetCurrentIrql()>DISPATCH_LEVEL) return;
    KIRQL old;
    KeAcquireSpinLock(&tcReq.fast,&old);
    if (tcReq.debt && !tcReq.early && TcSetLocal(5)) {
        InterlockedExchange(&tcReq.early,1);tcReq.reason=TcEarly;
    }
    KeReleaseSpinLock(&tcReq.fast,old);
}
BOOLEAN Op8TcuIdleSequence(VOID)
{
    if (!InterlockedCompareExchange(&tcReq.debt,0,0)) return TRUE;
    return !tcReq.early && TcSequence()==(ULONG64)InterlockedCompareExchange64(&tcReq.issued,0,0);
}
/* A shared TCU is not a release
 * grant. This token additionally requires a specific completed handback,
 * never takes smLock under railLock and is safe at the root PRE edge. */
ULONG64 Op8TcuArcToken(VOID)
{
    LONG64 t=InterlockedCompareExchange64(&tcReq.arcToken,0,0);
    if (!t || !InterlockedCompareExchange(&tcReq.debt,0,0) ||
        !Op8TcuIdleSequence() || t!=InterlockedCompareExchange64(&tcReq.arcToken,0,0))
        return 0;
    return (ULONG64)t;
}
static BOOLEAN TcUnwind(BOOLEAN rollback)
{
    InterlockedExchange64(&tcReq.arcToken,0);
    if (!tcReq.debt) return TRUE;
    BOOLEAN restored=FALSE;
    for (ULONG us=0;us<500;us++) {
        KIRQL old;
        KeAcquireSpinLock(&tcReq.fast,&old);
        if (TcSetLocal(1)) {
            KeMemoryBarrier();
            restored=TcDomainPresent() &&
                Op8TcuSame(READ_REGISTER_ULONG((volatile ULONG *)sm.map[MgTcu]),tcReq.boot.after);
            if (restored) {
                InterlockedExchange(&tcReq.debt,0);
                InterlockedExchange(&tcReq.early,0);
                tcReq.route=0;tcReq.restores++;tcReq.sent=FALSE;
                tcReq.reason=rollback?TcRollback:TcRestored;
            }
        }
        KeReleaseSpinLock(&tcReq.fast,old);
        if (restored) return TRUE;
        KeStallExecutionProcessor(1);
    }
    tcReq.faults++;tcReq.reason=TcFailed;tcReq.canReturn=0;
    sm.fault=TRUE;sm.reason=23;
    return FALSE;
}
/* A lost readiness check can occur
 * after the last regular reconcile. Wake exactly once per loan. */
static VOID TcAbortIdle(VOID)
{
    if (!tcReq.debt) return;
    Op8TcuEarlyDemand();
    if (!InterlockedExchange(&tcReq.rescan,1)) Op8StorageChanged();
}
static BOOLEAN TcRestore(VOID)
{
    if (!tcReq.debt) return TRUE;
    if (!claimed || !sm.started || !sm.rail || !Op8ExitEnter()) {
        TcAbortIdle();return FALSE;
    }
    /* XO and both active bus votes must be available before GR0.
     * The early request above is not a replacement for this sequence. */
    BOOLEAN ok=!Op8FabricFrozen() && Op8ResumeFabric() && Op8XoCurrent() &&
        TrafficUp(GateApps) && Op8TcuBusHeld() && TcUnwind(FALSE) && TcuOn();
    Op8ExitLeave();
    if (!ok) TcAbortIdle();
    return ok;
}
static BOOLEAN TcRetained(ULONG64 route)
{
    if (!tcReq.debt) return TcuOn();
    if (!route || !claimed || !tcReq.valid || !tcReq.canReturn || route!=tcReq.route ||
        !Op8TcuIdleSequence() || !Op8XoCurrent()) {
        TcAbortIdle();return FALSE;
    }
    KIRQL old;
    KeAcquireSpinLock(&tcReq.fast,&old);
    BOOLEAN ok=Op8TcuIdleSequence() && TcDomainPresent() &&
        Op8TcuSame(READ_REGISTER_ULONG((volatile ULONG *)sm.map[MgTcu]),tcReq.boot.initial);
    KeReleaseSpinLock(&tcReq.fast,old);
    if (!ok) TcAbortIdle();
    return ok;
}
/* The caller owns the DMA, route, D3, IPCC and root demand checks.
 * Do not issue another MMU read between this handback and restoration.
 * Reject a change of effective state, including HALT. */
static BOOLEAN TcLend(ULONG64 route,ULONG64 guard,BOOLEAN sharedArc)
{
    if (!tcReq.canReturn) return !tcReq.debt && TcuOn();
    if (!route || tcReq.debt || !claimed || sm.fault || !sm.rail ||
        guard!=TcSequence() || !Op8XoCurrent() || !Op8TcuBusHeld() ||
        !Op8IpccHeld() || !Op8ExitEnter()) return FALSE;
    KIRQL old;
    KeAcquireSpinLock(&tcReq.fast,&old);
    BOOLEAN ok=FALSE;
    volatile ULONG *reg=(volatile ULONG *)sm.map[MgTcu];
    ULONG v=READ_REGISTER_ULONG(reg);
    if (!TcDomainPresent() || !Op8TcuSame(v,tcReq.boot.after)) {
        tcReq.canReturn=0;tcReq.reason=TcForeign;
    } else if (guard==TcSequence() && Op8IpccHeld()) {
        tcReq.tries++;tcReq.route=route;
        tcReq.sent=FALSE;InterlockedExchange(&tcReq.rescan,0);
        InterlockedExchange64(&tcReq.issued,(LONG64)guard);
        InterlockedExchange(&tcReq.debt,1);
        /* Serialize the final request
         * with the D0/abort notifications from all three filters. */
        if (guard==TcSequence() && Op8IpccHeld() && MpReleaseWord(MgTcu,v,v&~1u)) {
            KeMemoryBarrier();
            ULONG first=READ_REGISTER_ULONG(reg);
            KeMemoryBarrier();KeStallExecutionProcessor(1);
            ULONG last=READ_REGISTER_ULONG(reg);
            tcReq.lastClock=last;
            if (Op8TcuSame(first,tcReq.boot.initial) && Op8TcuSame(last,tcReq.boot.initial) &&
                TcDomainPresent() && guard==TcSequence() && Op8IpccHeld()) {
                tcReq.reason=TcShared;tcReq.returned++;ok=TRUE;
                if (sharedArc) InterlockedExchange64(&tcReq.arcToken,(LONG64)route);
                if (guard!=TcSequence()) {
                    InterlockedExchange64(&tcReq.arcToken,0);tcReq.raced++;ok=FALSE;
                }
            } else {
                if (Op8BranchHalted(first) || Op8BranchHalted(last)) tcReq.unexpectedHalt++;
                else if (guard!=TcSequence()) tcReq.raced++;
                else tcReq.unknown++;
                tcReq.canReturn=0;
            }
        } else tcReq.raced++;
        if (!ok) (void)TcSetLocal(2);
    } else tcReq.raced++;
    KeReleaseSpinLock(&tcReq.fast,old);
    if (!ok) {
        tcReq.blocked++;
        if (!tcReq.debt) tcReq.reason=TcVeto;
        else (void)TcUnwind(TRUE);
    }
    Op8ExitLeave();
    return ok;
}
static VOID TcDetach(VOID)
{
    if (tcReq.debt) (void)TcUnwind(TRUE);
    KIRQL old;
    KeAcquireSpinLock(&tcReq.fast,&old);
    tcReq.canReturn=0;tcReq.valid=0;
    KeReleaseSpinLock(&tcReq.fast,old);
}
VOID Op8TcuRequestReport(ULONG *out)
{
    EnterSm();
    KIRQL old;
    KeAcquireSpinLock(&tcReq.fast,&old);
    ULONG row[20]={1,tcReq.valid,tcReq.boot.flags,tcReq.canReturn,tcReq.reason,
        (ULONG)tcReq.debt,(ULONG)tcReq.early,tcReq.tries,tcReq.returned,tcReq.reasserted,
        tcReq.restores,tcReq.raced,tcReq.blocked,tcReq.unexpectedHalt,tcReq.unknown,tcReq.faults,
        tcReq.boot.initial,tcReq.boot.after,tcReq.lastClock,tcReq.lastGds};
    RtlCopyMemory(out,row,sizeof(row));
    KeReleaseSpinLock(&tcReq.fast,old);
    LeaveSm();
}
