/* SPDX-License-Identifier: MIT
 *  Native OS retained idle, independent of
 * the full platform provider. The AP and both Q6s keep their mappings
 * and rails. Only the host workers and their live streams are paused.
 * The transition mutex serializes the two callback channels. Neither
 * PRE_EXECUTE nor the screen/key callbacks can block on a DSP.
 */
static struct {
    WDFTIMER timer;
    volatile LONG active,online;
    volatile LONG64 pulse,wake,ready,accepted;
    ULONG64 key,attempt,interrupt,until;
    ULONG requests,disarmed,failures,isolated;
    BOOLEAN poisoned;
} idleDsp;
#include "PEP_DspEdge.inc"
static EVT_WDF_TIMER DspDeadline;
BOOLEAN Op8DspIdleStarted(VOID) {return !!idleDsp.active;}
static ULONG64 DspRead(volatile LONG64 *p)
{
    return (ULONG64)InterlockedCompareExchange64(p,0,0);
}
static VOID DspDeadline(WDFTIMER timer)
{
    UNREFERENCED_PARAMETER(timer);
    if (idleDsp.active) Op8QueueReconcile();
}
static VOID DspEnable(WDFDEVICE device)
{
    if (!Op8DspBrokerReady() || !device || !Op8MmuBound()) return;
    DspChannels(TRUE);
    if (!peers.channel[0] || !peers.channel[1]) {DspChannels(FALSE);return;}
    WDF_TIMER_CONFIG timer;
    WDF_TIMER_CONFIG_INIT(&timer,DspDeadline);
    timer.AutomaticSerialization=FALSE;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);attr.ParentObject=device;
    if (!NT_SUCCESS(WdfTimerCreate(&timer,&attr,&idleDsp.timer))) {
        DspChannels(FALSE);return;
    }
    KeInitializeDpc(&dspEdge.cancel,DspCancelDpc,NULL);
    InterlockedExchange(&idleDsp.active,1);
}
static BOOLEAN DspAllowed(ULONG64 key,ULONG64 wake)
{
    return key && idleDsp.active && idleDsp.online && Op8IpccOnline() && Op8DisplayDark() &&
        Op8KeyToken()==key && wake==DspRead(&idleDsp.wake) && g_Op8PublishedDevice &&
        !Op8FabricFrozen() && !Op8VideoPinned() && !Op8GraphicsPinned();
}
BOOLEAN Op8DspIdleReady(VOID)
{
    if (!g_Op8Features.DspIdle) return TRUE;
    ULONG64 key=DspRead(&idleDsp.ready);
    return key && idleDsp.active && idleDsp.online && Op8IpccHeld() && key==Op8KeyToken() &&
        DspRead(&idleDsp.accepted)==DspRead(&idleDsp.wake) &&
        key==DspRead(&idleDsp.ready);
}
/* Called at PASSIVE outside the DSP spin locks. A wave-start or
 * removal cancels the proof before waking the passive worker. */
VOID Op8DspIdleEvent(ULONG tag)
{
    if (!idleDsp.active) return;
    if (tag==OP8_WAKE_TAG) {
        Op8TcuEarlyDemand();
        InterlockedIncrement64(&idleDsp.wake);
        InterlockedExchange64(&idleDsp.ready,0);
        Op8StorageChanged();
    } else if (tag==OP8_QUIET_TAG) {
        InterlockedIncrement64(&idleDsp.pulse);
        Op8QueueReconcile();
    } else if (tag==OP8_PARK_ACK_TAG) Op8QueueReconcile();
}
static VOID DspDisarm(VOID)
{
    InterlockedExchange64(&idleDsp.ready,0);
    DspUnpublish();
    Q6DropViews();
    WdfTimerStop(idleDsp.timer,FALSE);
    if (peers.epoch) {
        /* Never hand a lost MMU mapping
         * back to a sleeping worker. The platform must recover first. */
        if (g_Op8Features.ExitFence && peers.held==3 && !Op8DspRestoreAccess()) {
            if (!idleDsp.poisoned) idleDsp.failures++;
            idleDsp.poisoned=TRUE;
            /* Never release the streams
             * into a changed translation. Unblock both owner threads
             * for local teardown and retain all remote allocations. */
            for (ULONG i=0;i<2;i++) {
                ULONG bit=1u<<i;
                if (!(idleDsp.isolated&bit) && ParkSend(i,ParkIsolate)==ParkBusy)
                    idleDsp.isolated|=bit;
            }
            if (idleDsp.isolated==3) {peers.owned=peers.held=0;peers.epoch=0;}
            idleDsp.until=0;
            return;
        }
        idleDsp.disarmed++;
        if (!ReleasePeers()) {idleDsp.poisoned=TRUE;idleDsp.failures++;}
    }
    idleDsp.until=0;
}
VOID Op8DspIdlePower(BOOLEAN online)
{
    if (!idleDsp.active) return;
    InterlockedExchange(&idleDsp.online,online?1:0);
    if (!online) {
        InterlockedIncrement64(&idleDsp.wake);
        InterlockedExchange64(&idleDsp.ready,0);
        KeWaitForSingleObject(&transition,Executive,KernelMode,FALSE,NULL);
        if (idleDsp.active) DspDisarm();
        KeReleaseMutex(&transition,FALSE);
    } else Op8DspIdleEvent(OP8_QUIET_TAG);
}
static VOID DspDisable(VOID)
{
    if (!InterlockedExchange(&idleDsp.active,0)) return;
    KeWaitForSingleObject(&transition,Executive,KernelMode,FALSE,NULL);
    DspDisarm();
    WdfTimerStop(idleDsp.timer,TRUE);
    DspUnmapViews();
    (void)KeRemoveQueueDpc(&dspEdge.cancel);
    DspChannels(FALSE);
    KeReleaseMutex(&transition,FALSE);
}
VOID Op8DspIdleRun(VOID)
{
    if (!idleDsp.active || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    KeWaitForSingleObject(&transition,Executive,KernelMode,FALSE,NULL);
    if (!idleDsp.active) goto done;
    ULONG64 key=Op8KeyToken(),wake=DspRead(&idleDsp.wake);
    /* No expensive SensorsPD restart
     * merely because the display went dark. Wait for the actual
     * storage and DMA boundaries, and unwind on the first client D0. */
    if (g_Op8Features.ExitFence && (!Op8DmaClientsIdle() || !Op8UfsIdleReady())) {
        DspDisarm();idleDsp.key=0;goto done;
    }
    if (!DspAllowed(key,wake) || idleDsp.poisoned) {
        DspDisarm();
        if (!Op8DisplayDark() || !key) idleDsp.key=0;
        goto done;
    }
    if (peers.epoch && (key!=idleDsp.key || wake!=idleDsp.interrupt)) {
        DspDisarm();
        if (idleDsp.poisoned) goto done;
    }
    if (!peers.epoch) {
        ULONG64 pulse=DspRead(&idleDsp.pulse);
        if ((idleDsp.key==key && idleDsp.attempt==pulse) || peers.serial==MAXULONGLONG) goto done;
        idleDsp.key=key;idleDsp.attempt=pulse;idleDsp.interrupt=wake;
        peers.epoch=++peers.serial;peers.tries++;
        /* In the retained profile the
         * 190 ms SEE disable and 800 ms listener release are serial.
         * Bound the entire window, including the Q6 observation. */
        ULONG limit=g_Op8Features.ExitFence?1500u:400u;
        idleDsp.until=KeQueryInterruptTime()+(ULONG64)limit*10000u;
        WdfTimerStart(idleDsp.timer,WDF_REL_TIMEOUT_IN_MS(limit));
    }
    if (!idleDsp.until) {
        if (!ParkBoth() || !DspAllowed(key,wake) || !Op8DspEdgeReady()) DspDisarm();
        goto done;
    }
    /* Ask audio first. Never tear down sensors for an active call. */
    for (ULONG i=0;i<2;i++) {
        if (KeQueryInterruptTime()>=idleDsp.until) {peers.expired++;goto reject;}
        if (!DspAllowed(key,wake)) goto reject;
        ULONG bit=1u<<i;
        if (!(peers.owned&bit)) {
            idleDsp.requests++;
            ULONG op=g_Op8Features.RootSets?ParkIpcc:g_Op8Features.ExitFence?ParkReclaim:ParkDrain;
            if (ParkSend(i,op)!=ParkPending) goto reject;
            peers.owned|=bit;
        }
        ULONG state=ParkSend(i,ParkPoll);
        if (state==ParkPending) {
            /* Handle timer granularity without
             * extending the original absolute deadline. */
            ULONG64 now=KeQueryInterruptTime();
            if (now>=idleDsp.until) {peers.expired++;goto reject;}
            WdfTimerStart(idleDsp.timer,-(LONGLONG)(idleDsp.until-now));
            goto done;
        }
        if (state!=ParkHeld) goto reject;
        peers.held|=bit;
    }
    if (!DspAllowed(key,wake) || !ParkBoth() || KeQueryInterruptTime()>=idleDsp.until) goto reject;
    ULONG remote=DspPublishEdge();
    if (remote==RemoteLater) {
        ULONG64 now=KeQueryInterruptTime();
        if (now>=q6.deadline || !DspAllowed(key,wake)) goto reject;
        /* Service cancel and audio wake
         * immediately. No timer remains active after the grant. */
        ULONG64 interval=q6.candidate?20000ULL:100000ULL;
        WdfTimerStart(idleDsp.timer,-(LONGLONG)min(interval,q6.deadline-now));
        goto done;
    }
    if (remote!=RemoteStable || KeQueryInterruptTime()>=idleDsp.until) goto reject;
    WdfTimerStop(idleDsp.timer,FALSE);
    idleDsp.until=0;
    InterlockedExchange64(&idleDsp.accepted,(LONG64)wake);
    InterlockedExchange64(&idleDsp.ready,(LONG64)key);
    if (!DspAllowed(key,wake)) goto reject;
    peers.success++;
    /* Config retirement precedes this worker
     * in Reconcile, so schedule one pass with both receipts in hand. */
    if (g_Op8Features.ExitFence) Op8QueueReconcile();
    goto done;
reject:
    peers.refused++;DspDisarm();
done:
    KeReleaseMutex(&transition,FALSE);
}
VOID Op8DspIdleReport(ULONG *out)
{
    RtlZeroMemory(out,13*sizeof(*out));
    out[0]=1;out[1]=g_Op8Features.DspIdle;
    if (!idleDsp.active || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    KeWaitForSingleObject(&transition,Executive,KernelMode,FALSE,NULL);
    ULONG record[]={1,g_Op8Features.DspIdle,(ULONG)idleDsp.active,(ULONG)idleDsp.online,
        peers.owned,peers.held,Op8DspIdleReady(),idleDsp.poisoned,idleDsp.requests,
        idleDsp.disarmed,idleDsp.failures,(ULONG)DspRead(&idleDsp.wake),idleDsp.isolated};
    RtlCopyMemory(out,record,sizeof(record));
    KeReleaseMutex(&transition,FALSE);
}
