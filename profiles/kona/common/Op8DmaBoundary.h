/* SPDX-License-Identifier: MIT
 *  A lower device can veto a TCU loan,
 * never grant one. One binding lives from Prepare through Release.
 * All calls at PASSIVE, outside miniport and adapter locks.
 */
#pragma once
enum { DmaDisk, DmaUsb, DmaWifi, DmaModem, DmaClients, DmaAll=(1u<<DmaClients)-1 };
enum { DmaRuntimeD3=1, DmaNoMaster=2, DmaNoPending=4, DmaMhiStopped=8, DmaNoAudioLoan=16 };
typedef struct {
    INTERFACE header;
    NTSTATUS (*join)(PVOID,PDEVICE_OBJECT,ULONG,ULONG64 *);
    NTSTATUS (*enter)(PVOID,ULONG,ULONG64);
    VOID (*leave)(PVOID,ULONG,ULONG64,ULONG);
    VOID (*drop)(PVOID,ULONG,ULONG64);
} OP8_DMA_GATE;
static const GUID Op8DmaGateGuid={0xc932d680,0x4dbf,0x4295,{0x82,0xde,0x66,0x13,0x7c,0x9a,0x90,0x68}};
/* A client of the MMU0 upper edge is
 * not a fifth DMA master. Keep its token and notification ABI separate
 * from the four-master mask, including the DmaClients sentinel. */
enum { DmaAfterMmu=16 };
static const GUID Op8AfterMmuGuid={0xc5630e38,0x3ab2,0x474b,{0x9b,0x00,0x45,0x1f,0xa0,0x28,0x08,0x65}};
static inline BOOLEAN Op8DmaRole(ULONG role)
{
    return role<DmaClients || role==DmaAfterMmu;
}
/* Optional query. The two descriptors
 * remain valid only for the duration of bind. No PEP-owned HBA writes. */
typedef struct {
    INTERFACE header;
    NTSTATUS (*bind)(PVOID,PDEVICE_OBJECT,ULONG64,
        const CM_PARTIAL_RESOURCE_DESCRIPTOR *,const CM_PARTIAL_RESOURCE_DESCRIPTOR *);
} OP8_UFS_OBSERVER;
static const GUID Op8UfsObserverGuid={0xdba26a3d,0x7991,0x4936,{0x9a,0x0e,0x29,0xd5,0x6f,0x16,0xb1,0x23}};
#ifdef OP8_DMA_CLIENT
typedef struct {
    WDFIOTARGET target;
    OP8_DMA_GATE gate;
    ULONG role;
    ULONG64 key;
} OP8_DMA_CLIENT_STATE;
static inline VOID Op8DmaDisconnect(OP8_DMA_CLIENT_STATE *p)
{
    if (p->key) p->gate.drop(p->gate.header.Context,p->role,p->key);
    if (p->gate.header.InterfaceDereference)
        p->gate.header.InterfaceDereference(p->gate.header.Context);
    if (p->target) {
        WdfIoTargetClose(p->target);
        WdfObjectDelete(p->target);
    }
    RtlZeroMemory(p,sizeof(*p));
}
/* If PEP is absent the client retains its existing path. No client
 * that never obtained a key counts toward platform quiescence. */
static inline BOOLEAN Op8DmaConnect(OP8_DMA_CLIENT_STATE *p,WDFDEVICE d,ULONG role)
{
    if (!d || !Op8DmaRole(role) || p->target || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    DECLARE_CONST_UNICODE_STRING(name,L"\\Device\\QCOM_PEPDriver");
    WDF_IO_TARGET_OPEN_PARAMS params;
    if (!NT_SUCCESS(WdfIoTargetCreate(d,WDF_NO_OBJECT_ATTRIBUTES,&p->target))) {
        p->target=NULL;
        return FALSE;
    }
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&params,&name,GENERIC_READ);
    params.ShareAccess=FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE;
    if (!NT_SUCCESS(WdfIoTargetOpen(p->target,&params))) {
        WdfObjectDelete(p->target);
        p->target=NULL;
        return FALSE;
    }
    OP8_DMA_GATE *v=&p->gate;
    const GUID *id=role==DmaAfterMmu?&Op8AfterMmuGuid:&Op8DmaGateGuid;
    NTSTATUS s=WdfIoTargetQueryForInterface(p->target,id,&v->header,sizeof(*v),1,NULL);
    if (s!=STATUS_SUCCESS) RtlZeroMemory(v,sizeof(*v));
    if (s==STATUS_SUCCESS && v->header.Size==sizeof(*v) && v->header.Version==1 &&
        v->header.Context && v->header.InterfaceDereference && v->header.InterfaceReference &&
        v->join && v->enter && v->leave && v->drop) {
        ULONG64 key=0;
        if (v->join(v->header.Context,WdfDeviceWdmGetPhysicalDevice(d),role,&key)==STATUS_SUCCESS && key) {
            p->role=role;p->key=key;
            return TRUE;
        }
    }
    Op8DmaDisconnect(p);
    return FALSE;
}
static inline NTSTATUS Op8DmaEnter(OP8_DMA_CLIENT_STATE *p)
{
    return p->key?p->gate.enter(p->gate.header.Context,p->role,p->key):STATUS_SUCCESS;
}
static inline VOID Op8DmaLeave(OP8_DMA_CLIENT_STATE *p,ULONG evidence)
{
    if (p->key) p->gate.leave(p->gate.header.Context,p->role,p->key,evidence);
}
#endif
