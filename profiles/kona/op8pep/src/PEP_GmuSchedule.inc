/* SPDX-License-Identifier: MIT */
/* The owner calls govern on its passive scheduler
 * thread after the native governor and the HFI reply consumer have stopped.
 * This call owns the lease until it returns. The caller must keep callbacks,
 * mappings, clocks and the stop event valid during the final downvote.
 */
static NTSTATUS Govern(PVOID ctx,const OP8_GMU_CONFIG *config,const OP8_GMU_WINDOW *w,OP8_GMU_RESULT *result)
{
    if (!result || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(result,sizeof(*result));
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !ctx || !config || !w || !w->stop ||
        !w->counters || !w->bandwidthReady || !w->owner || !w->measureKHz ||
        !w->held || config->epoch!=w->generation || !w->exclusive || !w->noncached ||
        w->until<=KeQueryInterruptTime()+2000000ULL || KeReadStateEvent(w->stop) || !w->held(w->owner,w->generation))
        return STATUS_INVALID_PARAMETER;
    Enter();
    if (ctx!=g_Op8PublishedDevice || online!=REQUIRED_D0 || pendingDrains || scheduler || gmu.active || gmu.blocked) {
        Leave();return STATUS_DEVICE_BUSY;
    }
    InterlockedExchangePointer(&scheduler,KeGetCurrentThread());
    KeClearEvent(&drained);
    KeClearEvent(&drainRequest);
    Leave();
    NTSTATUS status=Start(ctx,config);
    if (status!=STATUS_SUCCESS) goto leave;
    result->generation=config->epoch;result->entered=TRUE;
    PVOID events[2]={&drainRequest,w->stop};
    ULONG64 previousBusy=0,previousTotal=0,lastTick=KeQueryInterruptTime();
    OP8_GMU_SAMPLE s={0};
    s.active=TRUE;s.epoch=config->epoch;
    if (!HfiValid(w,s.epoch) || !w->counters(w->owner,&previousBusy,&previousTotal) ||
        !HfiLive(w,s.epoch) || w->measureKHz(w->owner)!=config->currentKHz) goto fault;
    for (;;) {
        ULONG64 now=KeQueryInterruptTime();
        if (w->until<=now || !HfiLive(w,s.epoch)) goto fault;
        BOOLEAN stop=w->until-now<=1500000ULL || KeReadStateEvent(w->stop) || KeReadStateEvent(&drainRequest);
        if (!stop) {
            LARGE_INTEGER interval;
            interval.QuadPart=-166667;
            NTSTATUS wait=KeWaitForMultipleObjects(2,events,WaitAny,Executive,KernelMode,FALSE,&interval,NULL);
            if (wait!=STATUS_TIMEOUT && wait!=STATUS_WAIT_0 && wait!=STATUS_WAIT_0+1) goto fault;
            now=KeQueryInterruptTime();
            if (w->until<=now || !HfiLive(w,s.epoch)) goto fault;
            stop=wait!=STATUS_TIMEOUT || w->until-now<=1500000ULL;
        }
        ULONG64 busy=0,total=0;
        s.observedKHz=w->measureKHz(w->owner);
        if (!s.observedKHz) goto fault;
        if (!stop && (!w->counters(w->owner,&busy,&total) ||
            busy<previousBusy || total<previousTotal || busy-previousBusy>total-previousTotal)) stop=TRUE;
        if (stop || total==previousTotal || now-lastTick>1000000ULL) {
            /* A missed sample must not extend a boost or divide by zero. */
            s.busy=0;s.total=1;s.bandwidthReady=FALSE;
        } else {
            s.busy=busy-previousBusy;s.total=total-previousTotal;
            s.bandwidthReady=w->bandwidthReady(w->owner);
        }
        previousBusy=busy;previousTotal=total;lastTick=now;
        if (!HfiLive(w,s.epoch)) goto fault;
        status=Transfer(ctx,&s,w);
        if (status!=STATUS_SUCCESS && status!=STATUS_ALREADY_COMPLETE) goto fault;
        if (stop) {
            if (!HfiLive(w,s.epoch) || w->measureKHz(w->owner)!=305000) goto fault;
            status=End(ctx,s.epoch);
            if (status==STATUS_SUCCESS) goto leave;
            goto fault;
        }
    }
fault:
    Enter();
    if (gmu.active && gmu.cfg.epoch==s.epoch && !gmu.blocked) (void)Block();
    Leave();
    status=STATUS_DEVICE_HARDWARE_ERROR;
leave:
    Enter();
    if (result->entered) {
        result->lastSequence=gmu.seq;result->committed=gmu.committed;
        result->returned=status==STATUS_SUCCESS && !gmu.blocked && !gmu.active && !gmu.header;
        result->finalKHz=result->returned?305000:0;
        result->recoveryRequired=!result->returned;
    }
    InterlockedExchangePointer(&scheduler,NULL);
    KeSetEvent(&drained,IO_NO_INCREMENT,FALSE);
    Leave();
    if (result->returned) Op8IslandChanged();
    return status;
}
