/* SPDX-License-Identifier: MIT */
/* No SMMU register access or fault handling. This lower filter on ACPI\OPN0F51
   forwards IRPs and records start, power and removal events in the OP8H page
   when available. No registry settings. */
#include <ntddk.h>

typedef struct {
    PDEVICE_OBJECT Lower;
    IO_REMOVE_LOCK RemoveLock;
} FILTER_EXTENSION;

static volatile UINT64 *Marker;

/* Word 44 allocates sequence numbers. Publish each of the six slots by writing
   its sequence last, after the timestamp and event/status pair. */
static VOID RecordEvent(UINT32 event, UINT32 value)
{
    if (!Marker)
        return;
    LONG64 sequence = InterlockedIncrement64((volatile LONG64 *)&Marker[44]);
    ULONG slot = 45 + (ULONG)((sequence - 1) % 6) * 3;
    Marker[slot] = KeQueryInterruptTime();
    Marker[slot + 1] = ((UINT64)event << 32) | value;
    KeMemoryBarrier();
    Marker[slot + 2] = (UINT64)sequence;
    KeMemoryBarrier();
}

static VOID MapMarker(VOID)
{
    UCHAR table[44] = {0};
    ULONG length = 0;
    if (!NT_SUCCESS(ExGetSystemFirmwareTable('ACPI', 'H8PO', table, sizeof(table), &length)) ||
        length != sizeof(table) || table[0] != 'O' || table[1] != 'P' || table[2] != '8' || table[3] != 'H')
        return;
    UINT64 address;
    RtlCopyMemory(&address, table + 36, sizeof(address));
    if (address < 0x80000000ULL || address > 0xffff0000ULL || (address & 4095))
        return;
    PHYSICAL_ADDRESS physical;
    physical.QuadPart = address;
    volatile UINT64 *candidate = MmMapIoSpaceEx(physical, 4096, PAGE_READWRITE | PAGE_NOCACHE);
    if (!candidate)
        return;
    if (candidate[0] != 0x3033504d41524550ULL) {
        MmUnmapIoSpace((VOID *)candidate, 4096);
        return;
    }
    Marker = candidate;
    for (ULONG i = 44; i < 64; ++i)
        Marker[i] = 0;
    RecordEvent(1, 0);
}

static NTSTATUS Complete(PDEVICE_OBJECT device, PIRP irp, PVOID context)
{
    FILTER_EXTENSION *extension = device->DeviceExtension;
    ULONG event = (ULONG)(ULONG_PTR)context;
    RecordEvent(event, (UINT32)irp->IoStatus.Status);
    if (irp->PendingReturned)
        IoMarkIrpPending(irp);
    IoReleaseRemoveLock(&extension->RemoveLock, irp);
    return STATUS_CONTINUE_COMPLETION;
}

static NTSTATUS Forward(PDEVICE_OBJECT device, PIRP irp)
{
    FILTER_EXTENSION *extension = device->DeviceExtension;
    NTSTATUS status = IoAcquireRemoveLock(&extension->RemoveLock, irp);
    if (!NT_SUCCESS(status)) {
        irp->IoStatus.Status = status;
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return status;
    }
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    ULONG code = 0;
    if (stack->MajorFunction == IRP_MJ_PNP && stack->MinorFunction == IRP_MN_START_DEVICE)
        code = 0x10;
    else if (stack->MajorFunction == IRP_MJ_POWER && stack->MinorFunction == IRP_MN_SET_POWER)
        code = 0x20 | ((ULONG)stack->Parameters.Power.Type << 8) |
               ((ULONG)stack->Parameters.Power.State.DeviceState << 16);
    if (stack->MajorFunction == IRP_MJ_PNP && stack->MinorFunction == IRP_MN_REMOVE_DEVICE) {
        RecordEvent(0x30, 0);
        IoSkipCurrentIrpStackLocation(irp);
        status = IoCallDriver(extension->Lower, irp);
        IoReleaseRemoveLockAndWait(&extension->RemoveLock, irp);
        IoDetachDevice(extension->Lower);
        IoDeleteDevice(device);
        return status;
    }
    if (code) {
        RecordEvent(code, 0);
        IoCopyCurrentIrpStackLocationToNext(irp);
        IoSetCompletionRoutine(irp, Complete, (VOID *)(ULONG_PTR)(code | 0x80), TRUE, TRUE, TRUE);
        return IoCallDriver(extension->Lower, irp);
    }
    IoSkipCurrentIrpStackLocation(irp);
    status = IoCallDriver(extension->Lower, irp);
    IoReleaseRemoveLock(&extension->RemoveLock, irp);
    return status;
}

static NTSTATUS AddDevice(PDRIVER_OBJECT driver, PDEVICE_OBJECT pdo)
{
    if (!Marker)
        MapMarker();
    PDEVICE_OBJECT filter = NULL;
    NTSTATUS status = IoCreateDevice(driver, sizeof(FILTER_EXTENSION), NULL, FILE_DEVICE_UNKNOWN, 0, FALSE, &filter);
    if (!NT_SUCCESS(status)) {
        RecordEvent(2, (UINT32)status);
        return status;
    }
    FILTER_EXTENSION *extension = filter->DeviceExtension;
    IoInitializeRemoveLock(&extension->RemoveLock, 'F8pO', 0, 0);
    status = IoAttachDeviceToDeviceStackSafe(filter, pdo, &extension->Lower);
    if (!NT_SUCCESS(status)) {
        RecordEvent(2, (UINT32)status);
        IoDeleteDevice(filter);
        return status;
    }
    filter->Flags |= extension->Lower->Flags & (DO_BUFFERED_IO | DO_DIRECT_IO | DO_POWER_PAGABLE);
    filter->Flags &= ~DO_DEVICE_INITIALIZING;
    RecordEvent(2, 0);
    return STATUS_SUCCESS;
}

static VOID Unload(PDRIVER_OBJECT driver)
{
    UNREFERENCED_PARAMETER(driver);
    if (Marker)
        MmUnmapIoSpace((VOID *)Marker, 4096);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    UNREFERENCED_PARAMETER(registry);
    MapMarker();
    for (ULONG i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; ++i)
        driver->MajorFunction[i] = Forward;
    driver->DriverExtension->AddDevice = AddDevice;
    driver->DriverUnload = Unload;
    return STATUS_SUCCESS;
}
