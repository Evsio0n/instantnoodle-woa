/* SPDX-License-Identifier: MIT */
#pragma once
#include <ntifs.h>

/* The callback object's pointer and its kernel handle have different jobs.
 * The pointer protects the object; the handle keeps its name discoverable
 * after the temporary directory entry would otherwise lose its last handle. */
typedef struct {
    PCALLBACK_OBJECT Object;
    HANDLE Handle;
} OP8_DP_BUS_LEASE;

_IRQL_requires_(PASSIVE_LEVEL) static VOID Op8DpBusClose(OP8_DP_BUS_LEASE *lease)
{
    if (lease->Handle) {
        ZwClose(lease->Handle);
        lease->Handle = NULL;
    }
    if (lease->Object) {
        ObDereferenceObject(lease->Object);
        lease->Object = NULL;
    }
}

_IRQL_requires_(PASSIVE_LEVEL) static NTSTATUS Op8DpBusOpen(PCWSTR name, OP8_DP_BUS_LEASE *lease)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !name || !lease)
        return STATUS_INVALID_PARAMETER;
    if (lease->Handle || lease->Object)
        return STATUS_DEVICE_BUSY;
    SECURITY_DESCRIPTOR sd;
    SID sid;
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;

    union {
        ULONG alignment;
        UCHAR bytes[sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + sizeof(SID)];
    } acl;

    NTSTATUS s = RtlInitializeSid(&sid, &nt, 1);
    if (!NT_SUCCESS(s))
        return s;
    *RtlSubAuthoritySid(&sid, 0) = SECURITY_LOCAL_SYSTEM_RID;
    s = RtlCreateAcl((PACL)&acl, sizeof(acl), ACL_REVISION);
    if (!NT_SUCCESS(s))
        return s;
    s = RtlAddAccessAllowedAce((PACL)&acl, ACL_REVISION, GENERIC_ALL, &sid);
    if (!NT_SUCCESS(s))
        return s;
    s = RtlCreateSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
    if (!NT_SUCCESS(s))
        return s;
    s = RtlSetDaclSecurityDescriptor(&sd, TRUE, (PACL)&acl, FALSE);
    if (!NT_SUCCESS(s))
        return s;

    UNICODE_STRING path;
    RtlInitUnicodeString(&path, name);
    OBJECT_ATTRIBUTES create, lookup;
    InitializeObjectAttributes(&create, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, &sd);
    InitializeObjectAttributes(&lookup, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    for (ULONG attempt = 0; attempt < 3; ++attempt) {
        OP8_DP_BUS_LEASE tmp = {0};
        s = ExCreateCallback(&tmp.Object, &create, TRUE, TRUE);
        if (s == STATUS_OBJECT_NAME_COLLISION)
            continue;
        if (!NT_SUCCESS(s))
            return s;
        s = ObOpenObjectByPointer(tmp.Object, OBJ_KERNEL_HANDLE, NULL, READ_CONTROL, NULL, KernelMode, &tmp.Handle);
        /* On failure, do not strand a newly created permanent object. Existing
           peers retain their own handle and pointer. */
        ObMakeTemporaryObject(tmp.Object);
        if (!NT_SUCCESS(s)) {
            Op8DpBusClose(&tmp);
            return s;
        }
        PCALLBACK_OBJECT check = NULL;
        s = ExCreateCallback(&check, &lookup, FALSE, TRUE);
        if (NT_SUCCESS(s)) {
            BOOLEAN same = (check == tmp.Object);
            ObDereferenceObject(check);
            if (same) {
                *lease = tmp;
                return STATUS_SUCCESS;
            }
            s = STATUS_OBJECT_NAME_COLLISION;
        }
        Op8DpBusClose(&tmp);
        if (s != STATUS_OBJECT_NAME_NOT_FOUND && s != STATUS_OBJECT_NAME_COLLISION)
            return s;
    }
    return s;
}
