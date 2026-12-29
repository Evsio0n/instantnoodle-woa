/* SPDX-License-Identifier: MIT
 *  Boot storage can already be in D0 when the
 * MMU gate starts. A notification schedules the ordinary named query.
 * It conveys neither a device pointer nor any permission to retire DMA.
 */
#pragma once
#include "Op8DmaBoundary.h"
#include "Op8PcieEdge.h"
#define OP8_DMA_ARRIVED ((PVOID)(ULONG_PTR)0x444d4101u)
static inline PCALLBACK_OBJECT Op8DmaReadyChannel(BOOLEAN create)
{
    DECLARE_CONST_UNICODE_STRING(name,L"\\Callback\\IN2010DmaArrivalV1");
    OBJECT_ATTRIBUTES attr;
    PCALLBACK_OBJECT channel=NULL;
    InitializeObjectAttributes(&attr,(PUNICODE_STRING)&name,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,NULL,NULL);
    return NT_SUCCESS(ExCreateCallback(&channel,&attr,create,TRUE))?channel:NULL;
}
#ifndef OP8_DMA_CLIENT
static inline VOID Op8DmaAnnounce(VOID)
{
    PCALLBACK_OBJECT channel=Op8DmaReadyChannel(FALSE);
    if (!channel) return;
    ExNotifyCallback(channel,OP8_DMA_ARRIVED,NULL);
    ObDereferenceObject(channel);
}
#else
typedef struct {
    OP8_DMA_CLIENT_STATE owner;
#ifdef OP8_MDM_GATE_V2
    KEVENT changed;
#endif
    OP8_PCIE_CLIENT *pcie;
    KMUTEX guard;
    WDFDEVICE dev;
    WDFWORKITEM work;
    ULONG role;
    CM_PARTIAL_RESOURCE_DESCRIPTOR raw,translated;
    volatile LONG online;
    ULONGLONG generation;
    PCALLBACK_OBJECT channel;
    PVOID sub;
} OP8_DMA_BINDING;
typedef struct { OP8_DMA_BINDING *binding; } OP8_DMA_WORK;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(OP8_DMA_WORK,Op8DmaContext)
static EVT_WDF_WORKITEM Op8DmaAdopt;
static CALLBACK_FUNCTION Op8DmaAnnounced;

static inline VOID Op8DmaLock(OP8_DMA_BINDING *b)
{
    KeWaitForSingleObject(&b->guard,Executive,KernelMode,FALSE,NULL);
}
static inline VOID Op8DmaUnlock(OP8_DMA_BINDING *b)
{
    KeReleaseMutex(&b->guard,FALSE);
}
static VOID Op8DmaAnnounced(PVOID context,PVOID op,PVOID data)
{
    OP8_DMA_BINDING *b=context;
    if (op==OP8_DMA_ARRIVED && !data && KeGetCurrentIrql()<=DISPATCH_LEVEL &&
        InterlockedCompareExchange(&b->online,0,0)==1) {
#ifdef OP8_MDM_GATE_V2
        KeSetEvent(&b->changed,IO_NO_INCREMENT,FALSE);
#endif
        WdfWorkItemEnqueue(b->work);
    }
}
/* Never block D0Entry waiting for an
 * optional second interface. A failed offer retains the firmware votes. */
static inline VOID Op8DmaOfferDisk(OP8_DMA_BINDING *b,OP8_DMA_CLIENT_STATE *p)
{
    if (p->role!=DmaDisk || !p->key || !p->target) return;
    OP8_UFS_OBSERVER v={0};
    if (WdfIoTargetQueryForInterface(p->target,&Op8UfsObserverGuid,&v.header,
                                    sizeof(v),1,NULL)!=STATUS_SUCCESS) return;
    if (v.header.Size==sizeof(v) && v.header.Version==1 &&
        v.header.Context==p->gate.header.Context && v.header.InterfaceReference &&
        v.header.InterfaceDereference && v.bind)
        (void)v.bind(v.header.Context,WdfDeviceWdmGetPhysicalDevice(b->dev),p->key,
                     &b->raw,&b->translated);
    if (v.header.InterfaceDereference) v.header.InterfaceDereference(v.header.Context);
}
static VOID Op8DmaAdopt(WDFWORKITEM work)
{
    OP8_DMA_BINDING *b=Op8DmaContext(work)->binding;
    /* If D0 turned over during an open, retire the old ticket before
     * the next attempt. Never requeue from the work item during teardown. */
    for (ULONG pass=0;pass<2;pass++) {
        OP8_DMA_CLIENT_STATE local={0};
        Op8DmaLock(b);
        ULONGLONG ticket=b->generation;
        BOOLEAN need=b->online && !b->owner.key;
        Op8DmaUnlock(b);
        /* No device lock across a synchronous open of the PEP stack. Until
         * the consumer enters D0 with the returned key it cannot count as
         * idle, even if the corresponding PCI bus has already stopped. */
        if (!need || !Op8DmaConnect(&local,b->dev,b->role)) return;
        Op8DmaOfferDisk(b,&local);
        Op8PcieLink(b->pcie,&local);
        Op8DmaLock(b);
        BOOLEAN retry=b->online && !b->owner.key && ticket!=b->generation;
        if (b->online && !b->owner.key && ticket==b->generation &&
            Op8DmaEnter(&local)==STATUS_SUCCESS) {
            b->owner=local;
#ifdef OP8_MDM_GATE_V2
            KeSetEvent(&b->changed,IO_NO_INCREMENT,FALSE);
#endif
            RtlZeroMemory(&local,sizeof(local));
        }
        Op8DmaUnlock(b);
        if (local.key) Op8PcieUnlink(b->pcie);
        Op8DmaDisconnect(&local);
        if (!retry) return;
    }
}
static inline VOID Op8DmaWatch(OP8_DMA_BINDING *b,WDFDEVICE d,ULONG role)
{
    KeInitializeMutex(&b->guard,0);
#ifdef OP8_MDM_GATE_V2
    KeInitializeEvent(&b->changed,NotificationEvent,FALSE);
#endif
    b->dev=d;b->role=role;
    if (!Op8DmaRole(role)) return;
    WDF_WORKITEM_CONFIG cfg;
    WDF_WORKITEM_CONFIG_INIT(&cfg,Op8DmaAdopt);
    cfg.AutomaticSerialization=FALSE;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr,OP8_DMA_WORK);
    attr.ParentObject=d;
    if (!NT_SUCCESS(WdfWorkItemCreate(&cfg,&attr,&b->work))) {b->work=NULL;return;}
    Op8DmaContext(b->work)->binding=b;
    b->channel=Op8DmaReadyChannel(TRUE);
    if (b->channel) b->sub=ExRegisterCallback(b->channel,Op8DmaAnnounced,b);
}
static inline NTSTATUS Op8DmaOnline(OP8_DMA_BINDING *b)
{
    if (!b->dev || !Op8DmaRole(b->role)) return STATUS_SUCCESS;
    Op8DmaLock(b);
    /* Keep the synchronous gate for a previously enrolled client,
     * including every resume. A missing first key excludes any loan. */
    b->generation++;
    InterlockedExchange(&b->online,1);
    if (!b->owner.key && b->work) {
        /* No retirement is possible until this client acknowledges.
         * The synchronous open of a possibly late PEP belongs to the
         * passive worker, not to the boot disk's power IRP. */
        WdfWorkItemEnqueue(b->work);
        Op8DmaUnlock(b);
        return STATUS_SUCCESS;
    }
    NTSTATUS st=Op8DmaEnter(&b->owner);
    if (!NT_SUCCESS(st)) InterlockedExchange(&b->online,0);
    Op8DmaUnlock(b);
    return st;
}
static inline VOID Op8DmaOffline(OP8_DMA_BINDING *b,ULONG proof)
{
    if (!b->dev) return;
    Op8DmaLock(b);
    InterlockedExchange(&b->online,0);b->generation++;
    Op8DmaLeave(&b->owner,proof);
    Op8DmaUnlock(b);
}
static inline VOID Op8DmaUnwatch(OP8_DMA_BINDING *b)
{
    if (!b->dev) return;
    Op8DmaLock(b);
    InterlockedExchange(&b->online,0);b->generation++;
    Op8DmaUnlock(b);
    if (b->sub) ExUnregisterCallback(b->sub);
    if (b->channel) ObDereferenceObject(b->channel);
    if (b->work) {
        WdfWorkItemFlush(b->work);
        WdfObjectDelete(b->work);
    }
    Op8PcieUnlink(b->pcie);
    Op8DmaDisconnect(&b->owner);
    RtlZeroMemory(b,sizeof(*b));
}
#endif
