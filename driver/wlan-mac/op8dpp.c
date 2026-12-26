/* SPDX-License-Identifier: MIT */
/* No general DPP store. Serve only QCOM\WLAN.PROVISION to kernel callers of
   \DosDevices\QcSOCPartitionDevice. Read qca6390/wlan_mac.bin from the GPT
   persist partition on demand. Cache the item in memory and write status and
   counters, never addresses, to the service key. No registry settings.

   qcwlan6800sc81.sys get_macaddress_from_DPP (sub_140125920) opens the link
   via sub_140126CC0. Both requests carry a GUID and UTF-16 path in 296 bytes.
   ol_ath_dpp_item_size (sub_140126710) reads status at +4 and size at +20.
   ol_ath_dpp_item_read (sub_140126430) reads status at +4, length at +16
   and the item at +20. */
#include <ntddk.h>
#include <ntdddisk.h>
#include <initguid.h>
#include <ntddstor.h>
#include "persist_ext4.h"

/* Device type 0xECAF, functions 0xCB0 and 0xCB1, METHOD_OUT_DIRECT, FILE_ANY_ACCESS. */
#define IOCTL_SOCP_READ 0xECAF32C2u
#define IOCTL_SOCP_SIZE 0xECAF32C6u
#define REQ_LEN         296u
#define TAG             'pdp8'
static const UCHAR ReqGuid[16] = {0x93, 0x87, 0x7B, 0xF9, 0xBF, 0x3A, 0x19, 0x47,
                                  0x89, 0x6B, 0x7C, 0x3E, 0x9B, 0x85, 0xE1, 0x04};
static const WCHAR ItemName[] = L"QCOM\\WLAN.PROVISION";

static PDEVICE_OBJECT Dev;
static BOOLEAN Linked;
static UNICODE_STRING DevName, LinkName; /* set in DriverEntry */
static WCHAR KeyBuf[512];
static KMUTEX Lock;
static LONG State, Requests, Served, Opens, Ioctls;
static ULONG Tries;
static LARGE_INTEGER LastTry;
static UCHAR Item[32];
static ULONG ItemLen;

static VOID SaveValue(PCWSTR n, ULONG v)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, KeyBuf, n, REG_DWORD, &v, sizeof(v));
}

typedef struct {
    HANDLE h;
    ULONGLONG base;
    PUCHAR win;
} RD;

static int ReadCb(void *ctx, p4_u64 off, void *buf, p4_u32 len) /* 4 KB-aligned window (UFS sectors are 4 KB) */
{
    RD *r = (RD *)ctx;
    ULONGLONG a = off & ~4095ull, e = (off + len + 4095) & ~4095ull;
    IO_STATUS_BLOCK io;
    LARGE_INTEGER pos;
    if (e - a > 8192)
        return -1;
    pos.QuadPart = (LONGLONG)(r->base + a);
    if (!NT_SUCCESS(ZwReadFile(r->h, NULL, NULL, NULL, &io, r->win, (ULONG)(e - a), &pos, NULL)) ||
        io.Information != e - a)
        return -1;
    RtlCopyMemory(buf, r->win + (off - a), len);
    return 0;
}

static BOOLEAN NameIs(const WCHAR *n, ULONG max, const WCHAR *want)
{
    ULONG i = 0;
    for (; want[i]; i++)
        if (i >= max || RtlDowncaseUnicodeChar(n[i]) != want[i])
            return FALSE;
    return i == max || n[i] == 0;
}

static NTSTATUS FindPersist(HANDLE *ph, ULONGLONG *base, ULONGLONG *len)
{
    PWSTR list = NULL, p;
    PDRIVE_LAYOUT_INFORMATION_EX lay;
    NTSTATUS st;
    st = IoGetDeviceInterfaces(&GUID_DEVINTERFACE_DISK, NULL, 0, &list);
    if (!NT_SUCCESS(st))
        return st;
    lay = (PDRIVE_LAYOUT_INFORMATION_EX)ExAllocatePool2(POOL_FLAG_PAGED, 0x10000, TAG);
    st = STATUS_NOT_FOUND;
    for (p = list; lay && *p; p += wcslen(p) + 1) {
        UNICODE_STRING u;
        OBJECT_ATTRIBUTES oa;
        IO_STATUS_BLOCK io;
        HANDLE h;
        RtlInitUnicodeString(&u, p);
        InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
        if (!NT_SUCCESS(ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, 0,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
                                     FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0)))
            continue;
        if (NT_SUCCESS(ZwDeviceIoControlFile(h, NULL, NULL, NULL, &io, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, NULL, 0, lay,
                                             0x10000)) &&
            lay->PartitionStyle == PARTITION_STYLE_GPT) {
            for (ULONG i = 0; i < lay->PartitionCount; i++) {
                PPARTITION_INFORMATION_EX pi = &lay->PartitionEntry[i];
                if (pi->PartitionStyle == PARTITION_STYLE_GPT && NameIs(pi->Gpt.Name, 36, L"persist")) {
                    *ph = h;
                    *base = (ULONGLONG)pi->StartingOffset.QuadPart;
                    *len = (ULONGLONG)pi->PartitionLength.QuadPart;
                    st = STATUS_SUCCESS;
                    goto done;
                }
            }
        }
        ZwClose(h);
    }
done:
    if (lay)
        ExFreePoolWithTag(lay, TAG);
    ExFreePool(list);
    return st;
}

static VOID LoadAddresses(VOID)
{
    HANDLE h = NULL;
    ULONGLONG base = 0, len = 0;
    RD r;
    PUCHAR mem;
    p4_u32 n = 0, count = 0;
    int rc;
    NTSTATUS st;
    Tries++;
    KeQuerySystemTimePrecise(&LastTry);
    SaveValue(L"Tries", Tries);
    st = FindPersist(&h, &base, &len);
    SaveValue(L"FindStatus", (ULONG)st);
    if (!NT_SUCCESS(st)) {
        State = 2;
        SaveValue(L"State", 2);
        return;
    }
    mem = (PUCHAR)ExAllocatePool2(POOL_FLAG_PAGED, P4_SCRATCH + 8192 + 4096, TAG); /* scratch | window | file */
    if (!mem) {
        ZwClose(h);
        State = 2;
        SaveValue(L"State", 2);
        return;
    }
    r.h = h;
    r.base = base;
    r.win = mem + P4_SCRATCH;
    rc = p4_read_file(ReadCb, &r, len, "qca6390/wlan_mac.bin", mem + P4_SCRATCH + 8192, 4096, &n, mem);
    SaveValue(L"Ext4Result", (ULONG)rc);
    SaveValue(L"FileBytes", n);
    if (rc == 0) {
        int il = p4_wlan_provision(mem + P4_SCRATCH + 8192, n, Item, sizeof(Item), &count);
        SaveValue(L"ProvisionCount", count);
        if (il > 0) {
            ItemLen = (ULONG)il;
            State = 1;
        } else
            State = 3;
    } else
        State = rc == P4_E_IO ? 2 : 3;
    SaveValue(L"State", (ULONG)State);
    RtlSecureZeroMemory(mem, P4_SCRATCH + 8192 + 4096);
    ExFreePoolWithTag(mem, TAG);
    ZwClose(h);
}

static VOID Ensure(VOID)
{
    LARGE_INTEGER now;
    KeWaitForSingleObject(&Lock, Executive, KernelMode, FALSE, NULL);
    KeQuerySystemTimePrecise(&now);
    if (State == 0 || (State == 2 && Tries < 6 && now.QuadPart - LastTry.QuadPart > 2 * 10000000LL))
        LoadAddresses();
    KeReleaseMutex(&Lock, FALSE);
}

static BOOLEAN IsProvisionItem(const UCHAR *in, ULONG inLen)
{
    const ULONG n = sizeof(ItemName) / sizeof(WCHAR); /* includes the terminating 0 */
    for (ULONG off = 16; off + n * 2 <= inLen; off += 2) {
        ULONG i = 0;
        for (; i < n; i++) {
            WCHAR c = (WCHAR)(in[off + 2 * i] | in[off + 2 * i + 1] << 8);
            if (RtlUpcaseUnicodeChar(c) != RtlUpcaseUnicodeChar(ItemName[i]))
                break;
        }
        if (i == n) {
            static LONG noted;
            if (!InterlockedExchange(&noted, 1))
                SaveValue(L"ItemOffset", off);
            return TRUE;
        }
    }
    return FALSE;
}

static NTSTATUS Complete(PIRP irp, NTSTATUS st, ULONG_PTR info)
{
    irp->IoStatus.Status = st;
    irp->IoStatus.Information = info;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return st;
}

static NTSTATUS Create(PDEVICE_OBJECT d, PIRP irp)
{
    UNREFERENCED_PARAMETER(d);
    if (IoGetCurrentIrpStackLocation(irp)->MajorFunction == IRP_MJ_CREATE) {
        if (irp->RequestorMode != KernelMode)
            return Complete(irp, STATUS_ACCESS_DENIED, 0);
        SaveValue(L"Opens", (ULONG)InterlockedIncrement(&Opens));
    }
    /* No per-open state to allocate, clean up or close. */
    return Complete(irp, STATUS_SUCCESS, 0);
}

static NTSTATUS Ioctl(PDEVICE_OBJECT d, PIRP irp)
{
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(irp);
    ULONG code = s->Parameters.DeviceIoControl.IoControlCode, inLen = s->Parameters.DeviceIoControl.InputBufferLength,
          outLen = s->Parameters.DeviceIoControl.OutputBufferLength;
    PUCHAR in = (PUCHAR)irp->AssociatedIrp.SystemBuffer, out = NULL;
    UNREFERENCED_PARAMETER(d);
    SaveValue(L"Ioctls", (ULONG)InterlockedIncrement(&Ioctls));
    SaveValue(L"LastIoctl", code);
    if (code != IOCTL_SOCP_SIZE && code != IOCTL_SOCP_READ)
        return Complete(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    SaveValue(L"Requests", (ULONG)InterlockedIncrement(&Requests));
    if (irp->MdlAddress)
        out = (PUCHAR)MmGetSystemAddressForMdlSafe(irp->MdlAddress, NormalPagePriority | MdlMappingNoExecute);
    if (!in || inLen < REQ_LEN || RtlCompareMemory(in, ReqGuid, 16) != 16)
        return Complete(irp, STATUS_INVALID_PARAMETER, 0);
    if (!out || outLen < 24)
        return Complete(irp, STATUS_BUFFER_TOO_SMALL, 0);
    if (!IsProvisionItem(in, inLen))
        return Complete(irp, STATUS_NOT_FOUND, 0);
    Ensure();
    if (State != 1)
        return Complete(irp, STATUS_NOT_FOUND, 0);
    if (code == IOCTL_SOCP_SIZE) {
        *(ULONG *)(out + 4) = 0;
        *(ULONG *)(out + 20) = ItemLen;
        return Complete(irp, STATUS_SUCCESS, 24);
    }
    if (outLen < 20 + ItemLen)
        return Complete(irp, STATUS_BUFFER_TOO_SMALL, 0);
    *(ULONG *)(out + 4) = 0;
    *(ULONG *)(out + 16) = ItemLen;
    RtlCopyMemory(out + 20, Item, ItemLen);
    SaveValue(L"Served", (ULONG)InterlockedIncrement(&Served));
    return Complete(irp, STATUS_SUCCESS, 20 + ItemLen);
}

static VOID Unload(PDRIVER_OBJECT drv)
{
    UNREFERENCED_PARAMETER(drv);
    if (Linked)
        IoDeleteSymbolicLink(&LinkName);
    if (Dev)
        IoDeleteDevice(Dev);
    RtlSecureZeroMemory(Item, sizeof(Item));
}

DRIVER_INITIALIZE DriverEntry;

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING path)
{
    NTSTATUS st;
    if (path->Length >= sizeof(KeyBuf))
        return STATUS_INVALID_PARAMETER;
    RtlCopyMemory(KeyBuf, path->Buffer, path->Length);
    KeyBuf[path->Length / sizeof(WCHAR)] = 0;
    KeInitializeMutex(&Lock, 0);
    RtlInitUnicodeString(&DevName, L"\\Device\\Op8Dpp");
    RtlInitUnicodeString(&LinkName, L"\\DosDevices\\QcSOCPartitionDevice");
    st = IoCreateDevice(drv, 0, &DevName, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &Dev);
    SaveValue(L"CreateStatus", (ULONG)st);
    if (!NT_SUCCESS(st))
        return st;
    st = IoCreateSymbolicLink(&LinkName, &DevName);
    SaveValue(L"LinkStatus", (ULONG)st);
    if (!NT_SUCCESS(st)) {
        IoDeleteDevice(Dev);
        Dev = NULL;
        return st;
    }
    Linked = TRUE;
    drv->MajorFunction[IRP_MJ_CREATE] = Create;
    drv->MajorFunction[IRP_MJ_CLOSE] = Create;
    drv->MajorFunction[IRP_MJ_CLEANUP] = Create;
    drv->MajorFunction[IRP_MJ_DEVICE_CONTROL] = Ioctl;
    drv->DriverUnload = Unload;
    Dev->Flags &= ~DO_DEVICE_INITIALIZING;
    State = 0;
    Requests = 0;
    Served = 0;
    Opens = 0;
    Ioctls = 0;
    SaveValue(L"State", 0);
    SaveValue(L"Requests", 0);
    SaveValue(L"Served", 0);
    SaveValue(L"Opens", 0);
    SaveValue(L"Ioctls", 0);
    return STATUS_SUCCESS;
}
