/* SPDX-License-Identifier: MIT */
/* op8dpp.sys -- OnePlus 8 (IN2010) Windows: the phone's own Wi-Fi MAC through Qualcomm's DPP interface.
   Written 2026-12-09 so that the Wi-Fi MAC address no longer changes at every boot:
   no per-unit value is copied anywhere; every phone reads its own persist partition at boot.

   qcwlan6800sc81.sys (QCA6390 on PCIe0) calls get_macaddress_from_DPP (sub_140125920) from ol_ath_open on every load.
   It opens \DosDevices\QcSOCPartitionDevice by name (WdfIoTargetOpen, sub_140126CC0) and sends, with
   WdfIoTargetSendIoctlSynchronously and buffer descriptors:
     0xECAF32C6 ol_ath_dpp_item_size (sub_140126710): in 296 bytes, out 300 bytes; reads out+4 (status, negative =
       error) and out+20 (item size);
     0xECAF32C2 ol_ath_dpp_item_read (sub_140126430): in 296 bytes, out size+296 (out+16 = size on entry); reads
       out+4 (status), out+16 (length) and the item at out+20.
   The 296-byte request starts with GUID {F97B8793-3ABF-4719-896B-7C3E9B85E104} and carries the item path as
   UTF-16 "QCOM\WLAN.PROVISION" (snwprintf "%s\%s"). On Qualcomm laptops QcSOCPartition.sys (ACPI QCOM25AA) serves
   these from the factory DPP partition. A phone has no DPP; Android keeps the addresses in persist
   qca6390/wlan_mac.bin ("Intf0MacAddress=..." .. Intf3). This driver answers only WLAN.PROVISION, built from that
   file (persist_ext4.c); every other item (WLAN_CLPC.PROVISION, WLAN_SAR2CFG.PROVISION) fails with
   STATUS_NOT_FOUND, which takes qcwlan down the same fallback as when the device does not exist.
   With a valid item qcwlan logs "At wlan load use Mac Address in DPP" in ol_ath_wmi_ready_event; NetworkAddress
   (locally administered only) still wins over it.

   The persist partition is found by GPT name "persist" on any disk (IOCTL_DISK_GET_DRIVE_LAYOUT_EX) and read raw,
   4 KB aligned, on the first request (storage is long up by then; qcwlan loads its firmware files before
   ol_ath_open). Results go to the service key as DWORDs (never the addresses): Opens, Ioctls, LastIoctl, Requests,
   Served, FindStatus, Ext4Result, FileBytes, ProvisionCount, State (1 ok, 2 retry, 3 no usable file), Tries, ItemOffset.
   Opens from user mode are refused, so only kernel components can read the addresses.
   Legacy driver, service type 1, Start 1 (system), ErrorControl 0; sc stop works (DriverUnload). */
#include <ntddk.h>
#include <ntdddisk.h>
#include <initguid.h>
#include <ntddstor.h>
#include "persist_ext4.h"

/* qcwlan passes 3970904770 / 3970904774 (decimal in the decompile): device type 0xECAF, functions 0xCB0 / 0xCB1,
   METHOD_OUT_DIRECT, FILE_ANY_ACCESS. The first build of 12-09 had 0xECAFC0C2/C6 here and refused every request. */
#define IOCTL_SOCP_READ 0xECAF32C2u
#define IOCTL_SOCP_SIZE 0xECAF32C6u
#define REQ_LEN 296u
#define TAG 'pdp8'
static const UCHAR ReqGuid[16] = {0x93, 0x87, 0x7B, 0xF9, 0xBF, 0x3A, 0x19, 0x47, 0x89, 0x6B, 0x7C, 0x3E, 0x9B, 0x85, 0xE1, 0x04};
static const WCHAR ItemName[] = L"QCOM\\WLAN.PROVISION";

static PDEVICE_OBJECT Dev; static BOOLEAN Linked;
static UNICODE_STRING DevName, LinkName;   /* set in DriverEntry */
static WCHAR KeyBuf[512];
static KMUTEX Lock;
static LONG State, Requests, Served, Opens, Ioctls; static ULONG Tries; static LARGE_INTEGER LastTry;
static UCHAR Item[32]; static ULONG ItemLen;

static VOID PutV(PCWSTR n, ULONG v) { RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, KeyBuf, n, REG_DWORD, &v, sizeof(v)); }

typedef struct { HANDLE h; ULONGLONG base; PUCHAR win; } RD;
static int ReadCb(void *ctx, p4_u64 off, void *buf, p4_u32 len)   /* 4 KB-aligned window (UFS sectors are 4 KB) */
{
    RD *r = (RD *)ctx; ULONGLONG a = off & ~4095ull, e = (off + len + 4095) & ~4095ull; IO_STATUS_BLOCK io; LARGE_INTEGER pos;
    if (e - a > 8192) return -1;
    pos.QuadPart = (LONGLONG)(r->base + a);
    if (!NT_SUCCESS(ZwReadFile(r->h, NULL, NULL, NULL, &io, r->win, (ULONG)(e - a), &pos, NULL)) || io.Information != e - a) return -1;
    RtlCopyMemory(buf, r->win + (off - a), len);
    return 0;
}

static BOOLEAN NameIs(const WCHAR *n, ULONG max, const WCHAR *want)
{
    ULONG i = 0;
    for (; want[i]; i++) if (i >= max || RtlDowncaseUnicodeChar(n[i]) != want[i]) return FALSE;
    return i == max || n[i] == 0;
}

static NTSTATUS FindPersist(HANDLE *ph, ULONGLONG *base, ULONGLONG *len)
{
    PWSTR list = NULL, p; PDRIVE_LAYOUT_INFORMATION_EX lay; NTSTATUS st;
    st = IoGetDeviceInterfaces(&GUID_DEVINTERFACE_DISK, NULL, 0, &list);
    if (!NT_SUCCESS(st)) return st;
    lay = (PDRIVE_LAYOUT_INFORMATION_EX)ExAllocatePool2(POOL_FLAG_PAGED, 0x10000, TAG);
    st = STATUS_NOT_FOUND;
    for (p = list; lay && *p; p += wcslen(p) + 1) {
        UNICODE_STRING u; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
        RtlInitUnicodeString(&u, p);
        InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
        if (!NT_SUCCESS(ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                     FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) continue;
        if (NT_SUCCESS(ZwDeviceIoControlFile(h, NULL, NULL, NULL, &io, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, NULL, 0, lay, 0x10000)) &&
            lay->PartitionStyle == PARTITION_STYLE_GPT) {
            for (ULONG i = 0; i < lay->PartitionCount; i++) {
                PPARTITION_INFORMATION_EX pi = &lay->PartitionEntry[i];
                if (pi->PartitionStyle == PARTITION_STYLE_GPT && NameIs(pi->Gpt.Name, 36, L"persist")) {
                    *ph = h; *base = (ULONGLONG)pi->StartingOffset.QuadPart; *len = (ULONGLONG)pi->PartitionLength.QuadPart;
                    st = STATUS_SUCCESS; goto done;
                }
            }
        }
        ZwClose(h);
    }
done:
    if (lay) ExFreePoolWithTag(lay, TAG);
    ExFreePool(list);
    return st;
}

static VOID Load(VOID)
{
    HANDLE h = NULL; ULONGLONG base = 0, len = 0; RD r; PUCHAR mem; p4_u32 n = 0, count = 0; int rc; NTSTATUS st;
    Tries++; KeQuerySystemTimePrecise(&LastTry); PutV(L"Tries", Tries);
    st = FindPersist(&h, &base, &len);
    PutV(L"FindStatus", (ULONG)st);
    if (!NT_SUCCESS(st)) { State = 2; PutV(L"State", 2); return; }
    mem = (PUCHAR)ExAllocatePool2(POOL_FLAG_PAGED, P4_SCRATCH + 8192 + 4096, TAG);   /* scratch | window | file */
    if (!mem) { ZwClose(h); State = 2; PutV(L"State", 2); return; }
    r.h = h; r.base = base; r.win = mem + P4_SCRATCH;
    rc = p4_read_file(ReadCb, &r, len, "qca6390/wlan_mac.bin", mem + P4_SCRATCH + 8192, 4096, &n, mem);
    PutV(L"Ext4Result", (ULONG)rc); PutV(L"FileBytes", n);
    if (rc == 0) {
        int il = p4_wlan_provision(mem + P4_SCRATCH + 8192, n, Item, sizeof(Item), &count);
        PutV(L"ProvisionCount", count);
        if (il > 0) { ItemLen = (ULONG)il; State = 1; } else State = 3;
    } else State = rc == P4_E_IO ? 2 : 3;
    PutV(L"State", (ULONG)State);
    RtlSecureZeroMemory(mem, P4_SCRATCH + 8192 + 4096);
    ExFreePoolWithTag(mem, TAG);
    ZwClose(h);
}

static VOID Ensure(VOID)
{
    LARGE_INTEGER now;
    KeWaitForSingleObject(&Lock, Executive, KernelMode, FALSE, NULL);
    KeQuerySystemTimePrecise(&now);
    if (State == 0 || (State == 2 && Tries < 6 && now.QuadPart - LastTry.QuadPart > 2 * 10000000LL)) Load();
    KeReleaseMutex(&Lock, FALSE);
}

static BOOLEAN IsProvisionItem(const UCHAR *in, ULONG inLen)
{
    const ULONG n = sizeof(ItemName) / sizeof(WCHAR);   /* includes the terminating 0 */
    for (ULONG off = 16; off + n * 2 <= inLen; off += 2) {
        ULONG i = 0;
        for (; i < n; i++) {
            WCHAR c = (WCHAR)(in[off + 2 * i] | in[off + 2 * i + 1] << 8);
            if (RtlUpcaseUnicodeChar(c) != RtlUpcaseUnicodeChar(ItemName[i])) break;
        }
        if (i == n) { static LONG noted; if (!InterlockedExchange(&noted, 1)) PutV(L"ItemOffset", off); return TRUE; }
    }
    return FALSE;
}

static NTSTATUS Complete(PIRP irp, NTSTATUS st, ULONG_PTR info)
{
    irp->IoStatus.Status = st; irp->IoStatus.Information = info;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return st;
}

static NTSTATUS Create(PDEVICE_OBJECT d, PIRP irp)
{
    UNREFERENCED_PARAMETER(d);
    if (IoGetCurrentIrpStackLocation(irp)->MajorFunction == IRP_MJ_CREATE) {
        if (irp->RequestorMode != KernelMode) return Complete(irp, STATUS_ACCESS_DENIED, 0);
        PutV(L"Opens", (ULONG)InterlockedIncrement(&Opens));
    }
    return Complete(irp, STATUS_SUCCESS, 0);
}

static NTSTATUS Ioctl(PDEVICE_OBJECT d, PIRP irp)
{
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(irp);
    ULONG code = s->Parameters.DeviceIoControl.IoControlCode, inLen = s->Parameters.DeviceIoControl.InputBufferLength,
          outLen = s->Parameters.DeviceIoControl.OutputBufferLength;
    PUCHAR in = (PUCHAR)irp->AssociatedIrp.SystemBuffer, out = NULL;
    UNREFERENCED_PARAMETER(d);
    PutV(L"Ioctls", (ULONG)InterlockedIncrement(&Ioctls)); PutV(L"LastIoctl", code);
    if (code != IOCTL_SOCP_SIZE && code != IOCTL_SOCP_READ) return Complete(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    PutV(L"Requests", (ULONG)InterlockedIncrement(&Requests));
    if (irp->MdlAddress) out = (PUCHAR)MmGetSystemAddressForMdlSafe(irp->MdlAddress, NormalPagePriority | MdlMappingNoExecute);
    if (!in || inLen < REQ_LEN || RtlCompareMemory(in, ReqGuid, 16) != 16) return Complete(irp, STATUS_INVALID_PARAMETER, 0);
    if (!out || outLen < 24) return Complete(irp, STATUS_BUFFER_TOO_SMALL, 0);
    if (!IsProvisionItem(in, inLen)) return Complete(irp, STATUS_NOT_FOUND, 0);
    Ensure();
    if (State != 1) return Complete(irp, STATUS_NOT_FOUND, 0);
    if (code == IOCTL_SOCP_SIZE) {
        *(ULONG *)(out + 4) = 0; *(ULONG *)(out + 20) = ItemLen;
        return Complete(irp, STATUS_SUCCESS, 24);
    }
    if (outLen < 20 + ItemLen) return Complete(irp, STATUS_BUFFER_TOO_SMALL, 0);
    *(ULONG *)(out + 4) = 0; *(ULONG *)(out + 16) = ItemLen;
    RtlCopyMemory(out + 20, Item, ItemLen);
    PutV(L"Served", (ULONG)InterlockedIncrement(&Served));
    return Complete(irp, STATUS_SUCCESS, 20 + ItemLen);
}

static VOID Unload(PDRIVER_OBJECT drv)
{
    UNREFERENCED_PARAMETER(drv);
    if (Linked) IoDeleteSymbolicLink(&LinkName);
    if (Dev) IoDeleteDevice(Dev);
    RtlSecureZeroMemory(Item, sizeof(Item));
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING path)
{
    NTSTATUS st;
    if (path->Length >= sizeof(KeyBuf)) return STATUS_INVALID_PARAMETER;
    RtlCopyMemory(KeyBuf, path->Buffer, path->Length); KeyBuf[path->Length / sizeof(WCHAR)] = 0;
    KeInitializeMutex(&Lock, 0);
    RtlInitUnicodeString(&DevName, L"\\Device\\Op8Dpp");
    RtlInitUnicodeString(&LinkName, L"\\DosDevices\\QcSOCPartitionDevice");
    st = IoCreateDevice(drv, 0, &DevName, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &Dev);
    PutV(L"CreateStatus", (ULONG)st);
    if (!NT_SUCCESS(st)) return st;
    st = IoCreateSymbolicLink(&LinkName, &DevName);
    PutV(L"LinkStatus", (ULONG)st);
    if (!NT_SUCCESS(st)) { IoDeleteDevice(Dev); Dev = NULL; return st; }   /* the real QcSOCPartition is present */
    Linked = TRUE;
    drv->MajorFunction[IRP_MJ_CREATE] = Create;
    drv->MajorFunction[IRP_MJ_CLOSE] = Create;
    drv->MajorFunction[IRP_MJ_CLEANUP] = Create;
    drv->MajorFunction[IRP_MJ_DEVICE_CONTROL] = Ioctl;
    drv->DriverUnload = Unload;
    Dev->Flags &= ~DO_DEVICE_INITIALIZING;
    State = 0; Requests = 0; Served = 0; Opens = 0; Ioctls = 0;
    PutV(L"State", 0); PutV(L"Requests", 0); PutV(L"Served", 0); PutV(L"Opens", 0); PutV(L"Ioctls", 0);
    return STATUS_SUCCESS;
}
