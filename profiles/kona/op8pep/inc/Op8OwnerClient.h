/* SPDX-License-Identifier: MIT
 *  For a cooperating KMDF owner.
 * Owner holds the remote target through disconnect. Never call from ISR,
 * the PoFx notification path or under an owner lock used by open/close.
 */
#pragma once
#include "Op8Handoff.h"
typedef struct {
    OP8_HANDOFF api;
    OP8_OWNER_PORT port;
    BOOLEAN joined;
} OP8_OWNER_CLIENT;

static inline NTSTATUS Op8CopyGrant(WDFCMRESLIST raw,WDFCMRESLIST translated,
    ULONG index,OP8_NATIVE_REQUEST *window)
{
    if (!window || !raw || !translated || KeGetCurrentIrql()!=PASSIVE_LEVEL ||
        WdfCmResourceListGetCount(raw)!=WdfCmResourceListGetCount(translated) ||
        index>=WdfCmResourceListGetCount(raw)) return STATUS_INVALID_PARAMETER;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR a=WdfCmResourceListGetDescriptor(raw,index);
    PCM_PARTIAL_RESOURCE_DESCRIPTOR b=WdfCmResourceListGetDescriptor(translated,index);
    if (!a || !b || a->Type!=CmResourceTypeMemory || b->Type!=CmResourceTypeMemory ||
        a->ShareDisposition!=CmResourceShareDeviceExclusive ||
        b->ShareDisposition!=CmResourceShareDeviceExclusive) return STATUS_ACCESS_DENIED;
    window->raw=*a;window->translated=*b;
    return STATUS_SUCCESS;
}
static inline NTSTATUS Op8ConnectOwner(OP8_OWNER_CLIENT *c,WDFIOTARGET target,
    const OP8_OWNER_PORT *port)
{
    if (!c || !target || !port || c->joined || KeGetCurrentIrql()!=PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    OP8_HANDOFF *v=&c->api;
    RtlZeroMemory(v,sizeof(*v));
    NTSTATUS st=WdfIoTargetQueryForInterface(target,&Op8HandoffGuid,&v->header,
        (USHORT)sizeof(*v),1,NULL);
    if (st!=STATUS_SUCCESS) return st;
    if (v->header.Version!=1 || v->header.Size!=sizeof(*v) || !v->header.InterfaceDereference ||
        !v->join || !v->leave || !v->reconcile || !v->storage) st=STATUS_NOT_SUPPORTED;
    else {
        c->port=*port;
        st=v->join(v->header.Context,&c->port);
    }
    if (st==STATUS_SUCCESS) c->joined=TRUE;
    else {
        if (v->header.InterfaceDereference) v->header.InterfaceDereference(v->header.Context);
        RtlZeroMemory(c,sizeof(*c));
    }
    return st;
}
static inline NTSTATUS Op8DisconnectOwner(OP8_OWNER_CLIENT *c)
{
    if (!c || !c->joined || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    OP8_HANDOFF *v=&c->api;
    NTSTATUS st=v->leave(v->header.Context,c->port.role,c->port.pdo,c->port.generation);
    if (st==STATUS_SUCCESS) {
        v->header.InterfaceDereference(v->header.Context);
        RtlZeroMemory(c,sizeof(*c));
    }
    return st;
}
static inline NTSTATUS Op8OwnerSync(OP8_OWNER_CLIENT *c,ULONG idleUs)
{
    if (!c || !c->joined) return STATUS_DEVICE_NOT_READY;
    ULONG mask=c->port.role==HoStorage ? (1u<<KnUfs) : ((1u<<KnMdss)-1);
    return c->api.reconcile(c->api.header.Context,mask,idleUs);
}
static inline NTSTATUS Op8OwnerPhy(OP8_OWNER_CLIENT *c,const OP8_STORAGE_WINDOW *w,BOOLEAN down)
{
    if (!c || !c->joined || c->port.role!=HoStorage) return STATUS_DEVICE_NOT_READY;
    return c->api.storage(c->api.header.Context,c->port.pdo,c->port.generation,w,down);
}
