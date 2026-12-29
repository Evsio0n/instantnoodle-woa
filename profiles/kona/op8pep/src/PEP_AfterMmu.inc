/* SPDX-License-Identifier: MIT
 *  MMU0 stack on IN2010
 * op8dma (upper) -> qcsmmu -> op8mdss (lower).
 * The upper edge checks the actual return from the function driver.
 * It never issues an IRP to another stack while holding smLock.
 */
static BOOLEAN AfterValid(PVOID ctx,ULONG role,ULONG64 key)
{
    return ctx && ctx==g_Op8PublishedDevice && role==DmaAfterMmu && key &&
        key==storageCb.ticket && storageCb.pdo && claimed && sm.started;
}
static NTSTATUS AfterJoin(PVOID ctx,PDEVICE_OBJECT pdo,ULONG role,ULONG64 *out)
{
    if (!ctx || !pdo || role!=DmaAfterMmu || !out || KeGetCurrentIrql()!=PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    *out=0;
    if (!g_Op8Features.DmaGuard || (!g_Op8Features.TcuRetention && !g_Op8Features.ExitFence) ||
        !GateTarget(pdo,GateApps)) return STATUS_NOT_SUPPORTED;
    EnterSm();
    NTSTATUS st=STATUS_DEVICE_BUSY;
    if (ctx==g_Op8PublishedDevice && claimed && sm.started && sm.rail &&
        !storageCb.ticket && !storageCb.pending && !sm.fault && !routes.epoch &&
        (!routes.pdo || routes.pdo==pdo) && !dma.reservation && !tcu.active &&
        !Op8FabricFrozen() && dma.serial!=MAXULONGLONG) {
        /* A partial stack is allowed to start, never to authorize a
         * clock transition. Both lower and upper revoke on Release. */
        storageCb.pdo=pdo;storageCb.online=FALSE;
        *out=storageCb.ticket=++dma.serial;
        st=STATUS_SUCCESS;
    }
    LeaveSm();
    return st;
}
static NTSTATUS AfterEnter(PVOID ctx,ULONG role,ULONG64 key)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    EnterSm();
    NTSTATUS st=STATUS_INVALID_DEVICE_STATE;
    if (AfterValid(ctx,role,key)) {
        BOOLEAN ok=TRUE;
        if (storageCb.pending&UcNeedMmu) {
            /* The lower filter must have already restored the clock
             * and GR0. qcsmmu may have touched CBs since that check. */
            ok=UfsPaired() && storageCb.owner==tcu.owner && appsD0 && tcu.entered &&
                !sm.fault && !dma.reservation && !routes.epoch && TcuOn() &&
                QrReturn(QrMmu,NULL) && UfsAfterDriver(UcNeedMmu);
            if (!ok && !sm.fault) UfsLost(UcUnpaired);
        }
        if (ok && (hr.pending&HrUpper)) ok=HrCheck(HrUpper,NULL,TRUE);
        hr.before=FALSE;
        storageCb.online=ok;
        storageCb.prepared=FALSE;
        if (!storageCb.pending) UfsClearView();
        st=ok?STATUS_SUCCESS:STATUS_DEVICE_HARDWARE_ERROR;
    }
    LeaveSm();
    if (st==STATUS_SUCCESS && g_Op8Features.UfsBranch) Op8DmaAnnounce();
    Op8StorageChanged();
    return st;
}
static VOID AfterLeave(PVOID ctx,ULONG role,ULONG64 key,ULONG proof)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    EnterSm();
    if (AfterValid(ctx,role,key)) {
        BOOLEAN valid=storageCb.online && proof==DmaRuntimeD3 && !dma.reservation &&
            !sm.fault && !tcu.active && tcu.entered && UfsPaired();
        storageCb.online=FALSE;storageCb.prepared=FALSE;hr.before=FALSE;
        if (valid && Op8LpiAcquire()) {
            UfsBeforeDriver();
            /* Compare host attributes
             * across the real qcsmmu transition, not only GR0. */
            if (HrEnabled() && storageCb.prepared) {
                hr.before=HrCollect(NULL,TRUE);
                if (hr.before && hr.pending) HrArm(HrUpper);
                if (!hr.before) storageCb.prepared=FALSE;
            }
            Op8LpiRelease();
        }
        if (!storageCb.prepared && !storageCb.pending) UfsClearView();
        if (!storageCb.prepared && dma.reservation) dma.revoked=TRUE;
    }
    LeaveSm();
    Op8StorageChanged();
}
static VOID AfterDrop(PVOID ctx,ULONG role,ULONG64 key)
{
    if (!ctx || role!=DmaAfterMmu || !key || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    EnterSm();
    BOOLEAN wake=FALSE;
    if (storageCb.ticket==key) {
        if (dma.reservation) {dma.revoked=TRUE;dma.lost++;wake=TRUE;}
        HrClear();
        QrClear();
        UfsRevoke();
        storageCb.ticket=0;storageCb.online=FALSE;storageCb.pdo=NULL;
    }
    LeaveSm();
    Op8StorageChanged();
    if (wake) (void)Op8PlatformDmaWake();
}
static NTSTATUS PublishAfter(WDFDEVICE d,const INTERFACE *iface)
{
    OP8_DMA_GATE v={0};
    v.header=*iface;v.header.Size=sizeof(v);
    v.join=AfterJoin;v.enter=AfterEnter;v.leave=AfterLeave;v.drop=AfterDrop;
    WDF_QUERY_INTERFACE_CONFIG cfg;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&cfg,&v.header,&Op8AfterMmuGuid,NULL);
    return WdfDeviceAddQueryInterface(d,&cfg);
}
