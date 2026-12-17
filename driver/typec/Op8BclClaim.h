/* SPDX-License-Identifier: MIT */
/* 2026-12-14: cross-driver exclusion
 * for the two SM8250 BCL channels. This does not confer ownership.
 * Hold the unique object handle over all affected transactions. No
 * OBJ_OPENIF, signal, wait, or user-mode handle. Fail closed on collision.
 * Namespace is shared only by participating builds on this Windows boot. */
#pragma once
#ifdef OP8_DECLARE_ZW_CREATE_EVENT
NTSYSAPI NTSTATUS NTAPI ZwCreateEvent(PHANDLE,ACCESS_MASK,POBJECT_ATTRIBUTES,EVENT_TYPE,BOOLEAN);
#endif
static __inline BOOLEAN Op8BclChannel(ULONG ppid,ULONG apid)
{
    return ppid==0x21d || ppid==0x43d || apid==42 || apid==78;
}
static __inline NTSTATUS Op8BclTryClaim(HANDLE *out)
{
    UNICODE_STRING name;RtlInitUnicodeString(&name,L"\\BaseNamedObjects\\IN2010.Spmi.Bcl.v1");
    OBJECT_ATTRIBUTES oa;
    HANDLE h=NULL;
    if(!out || *out || KeGetCurrentIrql()!=PASSIVE_LEVEL)return STATUS_INVALID_DEVICE_STATE;
    InitializeObjectAttributes(&oa,&name,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE|OBJ_EXCLUSIVE,NULL,NULL);
    NTSTATUS status=ZwCreateEvent(&h,SYNCHRONIZE,&oa,NotificationEvent,FALSE);
    if(status!=STATUS_SUCCESS || !h){
        if(h && NT_SUCCESS(status))ZwClose(h);
        return status<0?status:STATUS_DEVICE_BUSY;
    }
    *out=h;return STATUS_SUCCESS;
}
static __inline NTSTATUS Op8BclDropClaim(HANDLE *h)
{
    if(!h || !*h || KeGetCurrentIrql()!=PASSIVE_LEVEL)return STATUS_INVALID_DEVICE_STATE;
    NTSTATUS status=ZwClose(*h);
    if(status==STATUS_SUCCESS)*h=NULL;
    return status;
}
