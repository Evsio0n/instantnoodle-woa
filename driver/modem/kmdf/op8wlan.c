/* SPDX-License-Identifier: MIT */
/*
 * The access point's address for Wi-Fi calling (DSD 0x20 cannot do without it), asked of the Wi-Fi adapter in the
 * kernel: OID_DOT11_ENUM_ASSOCIATION_INFO on NDIS's documented IOCTL_NDIS_QUERY_GLOBAL_STATS.
 */
#define NDIS_SUPPORT_NDIS6 1
#include "op8wlan.h"
#include <ntddndis.h>
#include <windot11.h>

#define WLAN_ANSWER 4096u
#define WLAN_TAG    'lw8O'

/* the connected access point out of the adapter's answer of n bytes */
static NTSTATUS AccessPoint(const DOT11_ASSOCIATION_INFO_LIST *list, ULONG_PTR n, UCHAR ap[6])
{
    const ULONG first = FIELD_OFFSET(DOT11_ASSOCIATION_INFO_LIST, dot11AssocInfo);
    if (n < first || list->Header.Type != NDIS_OBJECT_TYPE_DEFAULT ||
        list->Header.Revision != DOT11_ASSOCIATION_INFO_LIST_REVISION_1)
        return STATUS_INVALID_NETWORK_RESPONSE;
    for (ULONG i = 0; i < list->uNumOfEntries && (i + 1ull) * sizeof(DOT11_ASSOCIATION_INFO_EX) <= n - first; i++) {
        const DOT11_ASSOCIATION_INFO_EX *a = &list->dot11AssocInfo[i];
        const UCHAR *b = a->BSSID;
        if (a->dot11AssociationState != dot11_assoc_state_auth_assoc || (b[0] & 1) ||
            !(b[0] | b[1] | b[2] | b[3] | b[4] | b[5]))
            continue;
        RtlCopyMemory(ap, b, 6);
        return STATUS_SUCCESS;
    }
    return STATUS_NETWORK_UNREACHABLE; /* (not associated) */
}

NTSTATUS Op8WlanAccessPoint(const GUID *adapter, UCHAR ap[6])
{
    static const WCHAR prefix[] = L"\\Device\\";
    WCHAR text[ARRAYSIZE(prefix) + 39];
    ULONG oid = OID_DOT11_ENUM_ASSOCIATION_INFO;
    UNICODE_STRING name, guid;
    OBJECT_ATTRIBUTES object;
    IO_STATUS_BLOCK io;
    HANDLE file;
    NTSTATUS s;
    void *answer;

    RtlZeroMemory(ap, 6);
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_DEVICE_BUSY;
    s = RtlStringFromGUID(adapter, &guid);
    if (!NT_SUCCESS(s))
        return s;
    RtlInitEmptyUnicodeString(&name, text, sizeof(text));
    s = RtlAppendUnicodeToString(&name, prefix);
    if (NT_SUCCESS(s))
        s = RtlAppendUnicodeStringToString(&name, &guid);
    RtlFreeUnicodeString(&guid);
    if (!NT_SUCCESS(s))
        return s;
    InitializeObjectAttributes(&object, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    s = ZwCreateFile(&file, SYNCHRONIZE | FILE_READ_ATTRIBUTES, &object, &io, NULL, 0,
                     FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(s))
        return s;
    answer = ExAllocatePoolZero(NonPagedPoolNx, WLAN_ANSWER, WLAN_TAG);
    if (!answer) {
        ZwClose(file);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    s = ZwDeviceIoControlFile(file, NULL, NULL, NULL, &io, IOCTL_NDIS_QUERY_GLOBAL_STATS, &oid, sizeof(oid), answer,
                              WLAN_ANSWER);
    if (NT_SUCCESS(s))
        s = AccessPoint(answer, io.Information, ap);
    RtlSecureZeroMemory(answer, WLAN_ANSWER);
    ExFreePoolWithTag(answer, WLAN_TAG);
    ZwClose(file);
    return s;
}
