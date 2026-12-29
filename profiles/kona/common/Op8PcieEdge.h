/* SPDX-License-Identifier: MIT
 *  This additional contract is for the two
 * PCIe clients only. D0Exit happens BEFORE pci.sys completes the IRP.
 * Missing the matching completion must keep the common branches on.
 */
/* The same transport now reports
 * UFS0 and URS0 completions for DRV2. Only PCIe borrows TBU clocks. */
#pragma once
#include "Op8DmaBoundary.h"
enum { PcBeginD3=1,PcEndD3,PcDemand,PcCancel };
typedef struct {
    INTERFACE header;
    VOID (*edge)(PVOID,ULONG,ULONG64,ULONG,ULONG64);
} OP8_PCIE_EDGE;
static const GUID Op8PcieEdgeGuid={0x06c5492f,0x65c9,0x45fe,{0xa9,0x82,0xec,0xe3,0x57,0x60,0x88,0x12}};
/* Share the IRP transport only. A GPU
 * gate ticket can never satisfy an I/O master or vice versa. */
static const GUID Op8MmuEdgeGuid={0xcb4c4871,0x60bb,0x454f,{0x92,0x04,0x92,0x63,0xae,0x2e,0x94,0x31}};
/* Use a distinct query for the
 * pre-bus restore. V1-only drivers cannot donate either PCIe
 * clock. Keep GPU0 and qcsmmu on their original observation ABI. */
typedef NTSTATUS (*OP8_BUS_RESUME)(PVOID,ULONG,ULONG64,ULONG64);
/* Validate the current D0 lease
 * before a new MHI start. Never return mappings or bank addresses. */
typedef NTSTATUS (*OP8_BUS_PERMIT)(PVOID,ULONG,ULONG64);
typedef struct {
    OP8_PCIE_EDGE notify;
    OP8_BUS_RESUME before;
    OP8_BUS_PERMIT permit;
} OP8_BUS_EDGE_V2;
static const GUID Op8BusEdgeV2Guid={0xc9806817,0x6c0c,0x4054,{0x8d,0x22,0x1f,0x86,0x67,0x3c,0xeb,0x9a}};
#ifdef OP8_DMA_CLIENT
typedef struct {
    INTERFACE ref;
    OP8_BUS_RESUME before;
    ULONG role;
    ULONG64 key,seq;
    PIRP irp;
} OP8_BUS_RETURN;
#endif
#if defined(OP8_DMA_CLIENT) || defined(OP8_MMU_EDGE_CLIENT)
/* The containing device context outlives
 * Prepare/Release. Only a callback under this spin lock can reference
 * the interface. Never retain an IRP or wait for work under the lock. */
typedef struct {
    KSPIN_LOCK lock;
    OP8_PCIE_EDGE api;
    ULONG role;
    ULONG64 key,serial,pending;
    WDFDEVICE device;
    PIRP observed;
#ifdef OP8_DMA_CLIENT
    OP8_BUS_RESUME before;
    OP8_BUS_PERMIT permit;
    ULONG64 retired;
    WDFWORKITEM restore;
    OP8_BUS_RETURN job;
#endif
} OP8_PCIE_CLIENT;
#ifdef OP8_DMA_CLIENT
typedef struct {OP8_PCIE_CLIENT *client;} OP8_BUS_WORK;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(OP8_BUS_WORK,Op8BusWork)
static EVT_WDF_WORKITEM Op8BusReturnWork;
#endif
static inline VOID Op8PcieClientInit(OP8_PCIE_CLIENT *c,WDFDEVICE d)
{
    KeInitializeSpinLock(&c->lock);
    c->device=d;
#ifdef OP8_DMA_CLIENT
    /* No allocation on the power path.
     * Without this object the device keeps the original power floor. */
    WDF_WORKITEM_CONFIG cfg;
    WDF_WORKITEM_CONFIG_INIT(&cfg,Op8BusReturnWork);
    cfg.AutomaticSerialization=FALSE;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr,OP8_BUS_WORK);
    attr.ParentObject=d;
    if (NT_SUCCESS(WdfWorkItemCreate(&cfg,&attr,&c->restore)))
        Op8BusWork(c->restore)->client=c;
    else c->restore=NULL;
#endif
}
static inline VOID Op8PcieUnlink(OP8_PCIE_CLIENT *c)
{
    if (!c) return;
    KIRQL old;
    KeAcquireSpinLock(&c->lock,&old);
    INTERFACE v=c->api.header;
    if (c->key) c->api.edge(v.Context,c->role,c->key,PcCancel,0);
    c->key=c->pending=0;
#ifdef OP8_DMA_CLIENT
    c->before=NULL;c->permit=NULL;c->retired=0;
#endif
    RtlZeroMemory(&c->api,sizeof(c->api));
    KeReleaseSpinLock(&c->lock,old);
    if (v.InterfaceDereference) v.InterfaceDereference(v.Context);
}
#ifdef OP8_MMU_EDGE_CLIENT
static inline VOID Op8EdgeAdopt(OP8_PCIE_CLIENT *c,OP8_PCIE_EDGE *v,ULONG role,ULONG64 key)
{
    KIRQL old;
    KeAcquireSpinLock(&c->lock,&old);
    if (!c->key && !c->observed && key) {
        c->role=role;c->api=*v;c->key=key;
        RtlZeroMemory(v,sizeof(*v));
    }
    KeReleaseSpinLock(&c->lock,old);
}
#endif
#ifdef OP8_DMA_CLIENT
static inline VOID Op8PcieLink(OP8_PCIE_CLIENT *c,OP8_DMA_CLIENT_STATE *p)
{
    if (!c || !p->key || p->role>=DmaClients || !c->restore) return;
    OP8_BUS_EDGE_V2 v={0};
    INTERFACE *ref=&v.notify.header;
    if (WdfIoTargetQueryForInterface(p->target,&Op8BusEdgeV2Guid,ref,
                                    sizeof(v),2,NULL)!=STATUS_SUCCESS) return;
    if (ref->Size==sizeof(v) && ref->Version==2 && ref->Context==p->gate.header.Context &&
        ref->InterfaceReference && ref->InterfaceDereference && v.notify.edge && v.before && v.permit) {
        KIRQL old;
        KeAcquireSpinLock(&c->lock,&old);
        if (!c->key && !c->observed && !c->job.irp) {
            c->role=p->role;c->api=v.notify;c->key=p->key;c->before=v.before;c->permit=v.permit;
            ref->InterfaceDereference=NULL;
        }
        KeReleaseSpinLock(&c->lock,old);
    }
    if (ref->InterfaceDereference) ref->InterfaceDereference(ref->Context);
}
/* The callback owns no device, stack or
 * client lock. Its separately referenced interface survives unlink.
 * A rejected prewarm is latched in the provider for D0Entry. Do not
 * fail, complete, or fabricate a result for the system power IRP. */
static inline VOID Op8BusReturnRun(OP8_BUS_RETURN *job)
{
    (void)job->before(job->ref.Context,job->role,job->key,job->seq);
    job->ref.InterfaceDereference(job->ref.Context);
}
static IO_COMPLETION_ROUTINE Op8BusResumeComplete;
static NTSTATUS Op8BusResumeComplete(PDEVICE_OBJECT unused,PIRP irp,PVOID context)
{
    UNREFERENCED_PARAMETER(unused);
    if (irp->PendingReturned) IoMarkIrpPending(irp);
    WdfObjectDereference((WDFDEVICE)context);
    return STATUS_CONTINUE_COMPLETION;
}
static VOID Op8BusReturnWork(WDFWORKITEM work)
{
    OP8_PCIE_CLIENT *c=Op8BusWork(work)->client;
    WDFDEVICE d=c->device;
    KIRQL old;
    KeAcquireSpinLock(&c->lock,&old);
    OP8_BUS_RETURN job=c->job;
    RtlZeroMemory(&c->job,sizeof(c->job));
    KeReleaseSpinLock(&c->lock,old);
    if (!job.irp) return;
    Op8BusReturnRun(&job);
    /* The current location was marked pending. Passing it down
     * with IoSkip would let the next driver erase that indication. */
    IoCopyCurrentIrpStackLocationToNext(job.irp);
    IoSetCompletionRoutine(job.irp,Op8BusResumeComplete,d,TRUE,TRUE,TRUE);
    NTSTATUS forward=WdfDeviceWdmDispatchPreprocessedIrp(d,job.irp);
    UNREFERENCED_PARAMETER(forward);
}
#endif
static IO_COMPLETION_ROUTINE Op8PciePowerComplete;
static NTSTATUS Op8PciePowerComplete(PDEVICE_OBJECT ignored,PIRP irp,PVOID context)
{
    UNREFERENCED_PARAMETER(ignored);
    OP8_PCIE_CLIENT *c=context;
    if (irp->PendingReturned) IoMarkIrpPending(irp);
    KIRQL old;
    KeAcquireSpinLock(&c->lock,&old);
    if (c->observed==irp) {
        ULONG64 pending=c->pending;
        c->observed=NULL;c->pending=0;
        if (pending && c->key) {
            BOOLEAN ok=!irp->Cancel && irp->IoStatus.Status==STATUS_SUCCESS;
#ifdef OP8_DMA_CLIENT
            c->retired=ok?pending:0;
#endif
            c->api.edge(c->api.header.Context,c->role,c->key,ok?PcEndD3:PcCancel,pending);
        }
    }
    KeReleaseSpinLock(&c->lock,old);
    WdfObjectDereference(c->device);
    return STATUS_CONTINUE_COMPLETION;
}
static inline NTSTATUS Op8PciePowerIrp(WDFDEVICE d,OP8_PCIE_CLIENT *c,PIRP irp)
{
    PIO_STACK_LOCATION s=IoGetCurrentIrpStackLocation(irp);
    BOOLEAN watch=FALSE;
#ifdef OP8_DMA_CLIENT
    OP8_BUS_RETURN job={0};
    BOOLEAN defer=FALSE,canRun=KeGetCurrentIrql()==PASSIVE_LEVEL && !KeAreAllApcsDisabled();
#endif
    if (c->device && s->MinorFunction==IRP_MN_SET_POWER &&
        s->Parameters.Power.Type==DevicePowerState) {
        KIRQL old;
        KeAcquireSpinLock(&c->lock,&old);
        if (c->key) {
            if (s->Parameters.Power.State.DeviceState==PowerDeviceD3 &&
                s->Parameters.Power.ShutdownType==PowerActionNone && !c->observed &&
                c->serial!=MAXULONGLONG) {
                WdfObjectReference(d);
                c->observed=irp;c->pending=++c->serial;watch=TRUE;
#ifdef OP8_DMA_CLIENT
                c->retired=0;
#endif
                c->api.edge(c->api.header.Context,c->role,c->key,PcBeginD3,c->pending);
            } else {
                /* Invalidate before forwarding the power-up IRP. Do
                 * not let a racing old completion park the next D0. */
                c->pending=0;
                ULONG64 wake=0;
#ifdef OP8_DMA_CLIENT
                if (s->Parameters.Power.State.DeviceState==PowerDeviceD0 &&
                    c->role!=DmaDisk && c->before && c->retired && !c->job.irp) {
                    wake=c->retired;
                    job=(OP8_BUS_RETURN){c->api.header,c->before,c->role,c->key,wake,irp};
                    job.ref.InterfaceReference(job.ref.Context);
                    if (!canRun) {
                        WdfObjectReference(d);
                        IoMarkIrpPending(irp);
                        c->job=job;defer=TRUE;
                    }
                }
                c->retired=0;
#endif
                c->api.edge(c->api.header.Context,c->role,c->key,PcDemand,wake);
            }
        }
        KeReleaseSpinLock(&c->lock,old);
    }
#ifdef OP8_DMA_CLIENT
    if (defer) {WdfWorkItemEnqueue(c->restore);return STATUS_PENDING;}
    if (job.irp) Op8BusReturnRun(&job);
#endif
    if (watch) {
        IoCopyCurrentIrpStackLocationToNext(irp);
        IoSetCompletionRoutine(irp,Op8PciePowerComplete,c,TRUE,TRUE,TRUE);
    } else IoSkipCurrentIrpStackLocation(irp);
    return WdfDeviceWdmDispatchPreprocessedIrp(d,irp);
}
#endif
