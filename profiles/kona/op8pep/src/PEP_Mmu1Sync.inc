/* SPDX-License-Identifier: MIT
 *  OnePlus arm_smmu_arch_write_sync() drains
 * prior MMU register writes with ID0 and a read barrier. The read is
 * never a DMA fence. Require both lower devices to be retired first.
 * Only the two PnP ranges below are mapped, one read-only page each.
 * All use, removal and CX changes in this stack serialize under smLock.
 */
typedef struct {volatile ULONG *page;ULONG64 id;} MMU1_PAGE;
static struct {
    MMU1_PAGE cc,gr;
    ULONG prior,armed,binds,misses,reads,wakes,denied,reason,revoked;
} sync1;
enum { SyncReady,SyncUnbound,SyncParent,SyncCx,SyncAhb,SyncId,
       SyncDifferent,SyncRevoked,SyncBusy,SyncGcc };
static VOID ForgetGpu(ULONG role,ULONG64 id)
{
    MMU1_PAGE *p=role==GateGpu?&sync1.cc:&sync1.gr;
    if (!p->page || (id && id!=p->id)) return;
    MmUnmapIoSpace((PVOID)p->page,PAGE_SIZE);
    p->page=NULL;p->id=0;
    if (sync1.armed) {
        sm.fault=TRUE;sm.reason=17;sync1.reason=SyncRevoked;
        sync1.armed=0;
    }
    sync1.prior=0;
}
static VOID GpuLost(PVOID ctx,ULONG role,ULONG64 id)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || (role!=GateGpu && role!=GateMmu1)) return;
    EnterSm();
    if (ValidGate(ctx,role,id)) {
        sm.fault=TRUE;sm.reason=17;sync1.reason=SyncRevoked;sync1.revoked++;
        ForgetGpu(role,id);
    }
    LeaveSm();
}
static NTSTATUS BindGpu(PVOID ctx,PDEVICE_OBJECT pdo,ULONG role,ULONG64 id,
                        const CM_PARTIAL_RESOURCE_DESCRIPTOR *raw,
                        const CM_PARTIAL_RESOURCE_DESCRIPTOR *tr)
{
    if (!g_Op8Features.ExitFence || KeGetCurrentIrql()!=PASSIVE_LEVEL ||
        !ctx || !pdo || !id || !tr || !raw || (role!=GateGpu && role!=GateMmu1) ||
        !GateTarget(pdo,role) || raw->Flags!=tr->Flags ||
        raw->ShareDisposition!=tr->ShareDisposition || (raw->Flags&CM_RESOURCE_MEMORY_PREFETCHABLE))
        return STATUS_NOT_SUPPORTED;
    PHYSICAL_ADDRESS page;
    if (role==GateGpu) {
        if (!Op8GpuClockResource(raw) || !Op8GpuClockResource(tr)) return STATUS_INVALID_PARAMETER;
        page.QuadPart=tr->u.Memory.Start.QuadPart+0x1000;
    } else {
        if (!Op8IsMmuMemory(raw,role) || !Op8IsMmuMemory(tr,role)) return STATUS_INVALID_PARAMETER;
        page=tr->u.Memory.Start;
    }
    EnterSm();
    MMU1_PAGE *p=role==GateGpu?&sync1.cc:&sync1.gr;
    NTSTATUS st=STATUS_DEVICE_NOT_READY;
    if (ValidGate(ctx,role,id) && !p->page && !p->id && !sync1.armed &&
        !sm.fault && !sm.sleeping && !(sm.entered&(1u<<role)) && !tcu.active) {
        p->page=MmMapIoSpaceEx(page,PAGE_SIZE,PAGE_READONLY|PAGE_NOCACHE);
        if (p->page) {p->id=id;sync1.binds++;st=STATUS_SUCCESS;}
        else st=STATUS_INSUFFICIENT_RESOURCES;
    }
    LeaveSm();
    return st;
}
static ULONG CheckGpuPath(VOID)
{
    if (!claimed || !sm.started || !sm.rail || sm.fault || !sync1.cc.page || !sync1.gr.page ||
        !ValidGate(sm.publisher,GateGpu,sync1.cc.id) || !ValidGate(sm.publisher,GateMmu1,sync1.gr.id) ||
        !(traffic.live&GraphicsBus) || traffic.unknown || Op8FabricFrozen())
        return SyncUnbound;
    /* GCC stays accessible. Check every parent before entering GPU_CC,
     * then require a *software-held* CX, not an autonomous HW transient. */
    if (!Parents() || !Running(Sample(MgDdr))) return SyncParent;
    if ((Sample(MgGpuDomain)&(ACTIVE|7u))!=ACTIVE ||
        !Running(Sample(MgClock))) return SyncGcc;
    KeMemoryBarrier();
    ULONG cx=READ_REGISTER_ULONG(sync1.cc.page+0x6c/4);
    if ((cx&(ACTIVE|7u))!=ACTIVE) return SyncCx;
    ULONG ahb=READ_REGISTER_ULONG(sync1.cc.page+0x78/4);
    if (!Running(ahb)) return SyncAhb;
    KeMemoryBarrier();
    return SyncReady;
}
static ULONG SyncGpuRead(BOOLEAN resume,ULONG64 demand)
{
    ULONG why=CheckGpuPath();
    if (why!=SyncReady) return why;
    if (!resume && (!Quiet() || demand!=Op8DemandSnapshot())) return SyncBusy;
    ULONG id=READ_REGISTER_ULONG(sync1.gr.page+0x20/4);
    KeMemoryBarrier();
    sync1.reads++;
    if (!id || id==MAXULONG || !(id&(3u<<29))) return SyncId;
    if (sync1.prior && id!=sync1.prior) return SyncDifferent;
    if (!resume && (!Quiet() || demand!=Op8DemandSnapshot())) return SyncBusy;
    if ((why=CheckGpuPath())!=SyncReady) return why;
    sync1.prior=id;
    return SyncReady;
}
/* Last action before withdrawing the GPU SMMU branch. The caller
 * carries an LPI reference until the HLOS1 transaction has returned. */
static BOOLEAN GpuLastWrite(ULONG64 demand)
{
    if (!g_Op8Features.ExitFence) return TRUE;
    sync1.reason=SyncGpuRead(FALSE,demand);
    if (sync1.reason!=SyncReady) {
        if (sync1.reason==SyncUnbound) sync1.misses++;
        sync1.denied++;return FALSE;
    }
    if (!ReadyToRetire() || !Quiet() || demand!=Op8DemandSnapshot()) {
        sync1.reason=SyncBusy;sync1.denied++;return FALSE;
    }
    sync1.armed=1;
    return TRUE;
}
static BOOLEAN GpuReadback(VOID)
{
    if (!sync1.armed) return TRUE;
    if (!Op8LpiAcquire()) return FALSE;
    sync1.reason=SyncGpuRead(TRUE,0);
    Op8LpiRelease();
    if (sync1.reason!=SyncReady) {
        sync1.denied++;sm.reason=17;sm.fault=TRUE;return FALSE;
    }
    sync1.armed=0;sync1.wakes++;
    return TRUE;
}
VOID Op8Mmu1SyncReport(ULONG *out)
{
    EnterSm();
    ULONG v[]={1,g_Op8Features.ExitFence,!!sync1.cc.page,!!sync1.gr.page,sync1.binds,
        sync1.misses,sync1.reads,sync1.armed,sync1.wakes,sync1.denied,sync1.reason,sync1.revoked};
    RtlCopyMemory(out,v,sizeof(v));
    LeaveSm();
}
