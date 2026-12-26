/* SPDX-License-Identifier: MIT */
/* ROOT\OP8DPPORT has no hardware registers and does not negotiate PD.
 * Queue port-0 callback events for passive delivery to qcdx and write
 * Op8DpSnapshotV1 under the device key. The ACPI keeper sends no such events. */
#include <ntifs.h>
#include <wdf.h>
#include "portbus.h"
#include "op8dpnative.h"

#define STATE_TAG      0x38504431u
#define EVENT_CAPACITY 32

typedef struct {
    OP8_DP_NATIVE Native;
    EX_RUNDOWN_REF Queries;
    BOOLEAN QueriesDrained;
    volatile LONG Ready;
    KSPIN_LOCK Lock;
    ULONG Pending[EVENT_CAPACITY];
    ULONG Head, Count;
    volatile LONG Received, Overflow, LastEvent, LastDeliveryStatus;
    KMUTEX StatsLock;
    WDFKEY StatsKey;
    BOOLEAN Scheduled, ResyncNeeded;
    WDFWORKITEM Worker;
    OP8_DP_BUS_LEASE State, Resync;
    PVOID Registration;
} PORT_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(PORT_CONTEXT, PortContext)
static PVOID volatile ActiveProvider;

static BOOLEAN ValidEvent(ULONG_PTR bits)
{
    if (!bits)
        return TRUE;
    if ((bits & ~(ULONG_PTR)0x000f0307) || !(bits & 1))
        return FALSE;
    ULONG cc = (ULONG)(bits >> 8) & 3, pin = (ULONG)(bits >> 16) & 15;
    return (cc == 1 || cc == 2) && (pin == 3 || pin == 4 || pin == 5) && (!(bits & 4) || (bits & 2));
}

/* Each update replaces the entire snapshot in one registry write. */
static VOID SaveStats(PORT_CONTEXT *port)
{
    if (!port->StatsKey)
        return;
    KeWaitForSingleObject(&port->StatsLock, Executive, KernelMode, FALSE, NULL);
    OP8_DP_NATIVE_STATS v = {0};
    if (NT_SUCCESS(Op8DpNativeSnapshot(&port->Native, &v))) {
        LARGE_INTEGER utc;
        KeQuerySystemTimePrecise(&utc);
        ULONG values[] = {1,
                          utc.LowPart,
                          (ULONG)utc.HighPart,
                          (ULONG)port->Ready,
                          v.Queries,
                          v.References,
                          v.StateCalls,
                          v.IrqCalls,
                          v.State,
                          (ULONG)v.LastStateStatus,
                          (ULONG)v.LastIrqStatus,
                          (ULONG)port->Received,
                          (ULONG)port->Overflow,
                          (ULONG)port->LastEvent,
                          (ULONG)port->LastDeliveryStatus};
        UNICODE_STRING label = RTL_CONSTANT_STRING(L"Op8DpSnapshotV1");
        WdfRegistryAssignValue(port->StatsKey, &label, REG_BINARY, sizeof(values), values);
    }
    KeReleaseMutex(&port->StatsLock, FALSE);
}

static CALLBACK_FUNCTION ReceiveState;

static VOID ReceiveState(PVOID context, PVOID argument1, PVOID argument2)
{
    PORT_CONTEXT *port = context;
    ULONG_PTR bits = (ULONG_PTR)argument1;
    BOOLEAN schedule = FALSE;
    if ((ULONG_PTR)argument2 != STATE_TAG || !ValidEvent(bits))
        return;
    KIRQL irql;
    KeAcquireSpinLock(&port->Lock, &irql);
    InterlockedIncrement(&port->Received);
    if (port->Count == EVENT_CAPACITY) {
        InterlockedIncrement(&port->Overflow);
        /* Drop the stale queue and the new event. Deliver idle before requesting a fresh snapshot. */
        port->Head = 0;
        port->Pending[0] = 0;
        port->Count = 1;
        port->ResyncNeeded = TRUE;
    } else {
        port->Pending[(port->Head + port->Count) % EVENT_CAPACITY] = (ULONG)bits;
        ++port->Count;
    }
    if (!port->Scheduled) {
        port->Scheduled = TRUE;
        schedule = TRUE;
    }
    KeReleaseSpinLock(&port->Lock, irql);
    if (schedule)
        WdfWorkItemEnqueue(port->Worker);
}

static EVT_WDF_WORKITEM Deliver;

static VOID Deliver(WDFWORKITEM work)
{
    PORT_CONTEXT *port = PortContext((WDFDEVICE)WdfWorkItemGetParentObject(work));
    for (;;) {
        KIRQL irql;
        KeAcquireSpinLock(&port->Lock, &irql);
        if (!port->Count) {
            BOOLEAN resync = port->ResyncNeeded;
            port->ResyncNeeded = FALSE;
            if (!resync)
                port->Scheduled = FALSE;
            KeReleaseSpinLock(&port->Lock, irql);
            if (!resync)
                return;
            ExNotifyCallback(port->Resync.Object, NULL, NULL);
            continue;
        }
        ULONG bits = port->Pending[port->Head];
        port->Head = (port->Head + 1) % EVENT_CAPACITY;
        --port->Count;
        KeReleaseSpinLock(&port->Lock, irql);
        NTSTATUS s = Op8DpNativeReport(&port->Native, (bits & 1) != 0, (bits >> 8) & 3, (bits >> 16) & 15,
                                       (bits & 2) != 0, (bits & 4) != 0);
        InterlockedExchange(&port->LastDeliveryStatus, (LONG)s);
        InterlockedExchange(&port->LastEvent, (LONG)bits);
        SaveStats(port);
    }
}

static VOID StopPort(PORT_CONTEXT *port)
{
    InterlockedExchange(&port->Ready, 0);
    if (port->Registration) {
        ExUnregisterCallback(port->Registration);
        port->Registration = NULL;
    }
    WdfWorkItemFlush(port->Worker);
    ExWaitForRundownProtectionRelease(&port->Queries);
    port->QueriesDrained = TRUE;
    Op8DpNativeReport(&port->Native, FALSE, 0, 0, FALSE, FALSE);
    SaveStats(port);
    Op8DpNativeStop(&port->Native);
    if (port->StatsKey) {
        WdfRegistryClose(port->StatsKey);
        port->StatsKey = NULL;
    }
    Op8DpBusClose(&port->Resync);
    Op8DpBusClose(&port->State);
    InterlockedCompareExchangePointer(&ActiveProvider, NULL, port);
}

static EVT_WDF_DEVICE_PREPARE_HARDWARE Prepare;

static NTSTATUS Prepare(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(raw);
    UNREFERENCED_PARAMETER(translated);
    PORT_CONTEXT *port = PortContext(device);
    if (InterlockedCompareExchangePointer(&ActiveProvider, port, NULL) != NULL)
        return STATUS_DEVICE_BUSY;
    PWSTR links = NULL;
    NTSTATUS s = IoGetDeviceInterfaces(&Op8DpNativeGuid, NULL, 0, &links);
    if (NT_SUCCESS(s) && *links)
        s = STATUS_OBJECT_NAME_COLLISION;
    if (links)
        ExFreePool(links);
    if (!NT_SUCCESS(s))
        goto failClaim;
    if (port->QueriesDrained) {
        ExReInitializeRundownProtection(&port->Queries);
        port->QueriesDrained = FALSE;
    }
    s = Op8DpNativeInit(&port->Native, WdfDeviceWdmGetDeviceObject(device));
    if (!NT_SUCCESS(s))
        goto failClaim;
    port->Received = port->Overflow = port->LastEvent = 0;
    port->LastDeliveryStatus = (LONG)STATUS_NOT_FOUND;
    s = WdfDeviceOpenRegistryKey(device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES,
                                 &port->StatsKey);
    if (NT_SUCCESS(s))
        s = Op8DpBusOpen(L"\\Callback\\Op8DpPort0StateV1", &port->State);
    if (NT_SUCCESS(s))
        s = Op8DpBusOpen(L"\\Callback\\Op8DpPort0ResyncV1", &port->Resync);
    if (NT_SUCCESS(s)) {
        port->Registration = ExRegisterCallback(port->State.Object, ReceiveState, port);
        if (!port->Registration)
            s = STATUS_INSUFFICIENT_RESOURCES;
    }
    if (!NT_SUCCESS(s)) {
        StopPort(port);
        return s;
    }
    InterlockedExchange(&port->Ready, 1);
    SaveStats(port);
    ExNotifyCallback(port->Resync.Object, NULL, NULL);
    return STATUS_SUCCESS;
failClaim:
    InterlockedCompareExchangePointer(&ActiveProvider, NULL, port);
    return s;
}

static EVT_WDF_DEVICE_RELEASE_HARDWARE Release;

static NTSTATUS Release(WDFDEVICE device, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(translated);
    PORT_CONTEXT *port = PortContext(device);
    if (InterlockedCompareExchange(&port->Ready, 0, 0))
        StopPort(port);
    return STATUS_SUCCESS;
}

static EVT_WDFDEVICE_WDM_IRP_PREPROCESS QueryInterface;

static NTSTATUS QueryInterface(WDFDEVICE device, PIRP irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    const GUID *id = sp->Parameters.QueryInterface.InterfaceType;
    if (!id || !RtlEqualMemory(id, &Op8DpNativeGuid, sizeof(*id))) {
        IoSkipCurrentIrpStackLocation(irp);
        return WdfDeviceWdmDispatchPreprocessedIrp(device, irp);
    }
    PORT_CONTEXT *port = PortContext(device);
    NTSTATUS s = STATUS_DEVICE_NOT_READY;
    if (irp->RequestorMode != KernelMode)
        s = STATUS_ACCESS_DENIED;
    else if (InterlockedCompareExchange(&port->Ready, 0, 0) && ExAcquireRundownProtection(&port->Queries)) {
        if (InterlockedCompareExchange(&port->Ready, 0, 0)) {
            s = Op8DpNativeQuery(&port->Native, irp);
            if (NT_SUCCESS(s))
                SaveStats(port);
        }
        ExReleaseRundownProtection(&port->Queries);
    }
    irp->IoStatus.Status = s;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return s;
}

static EVT_WDF_DEVICE_FILE_CREATE OpenFile;

static VOID OpenFile(WDFDEVICE device, WDFREQUEST req, WDFFILEOBJECT file)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(file);
    /* Kernel clients open the interface to query it. There is no per-file state. */
    WdfRequestComplete(req, WdfRequestGetRequestorMode(req) == KernelMode ? STATUS_SUCCESS : STATUS_ACCESS_DENIED);
}

static EVT_WDF_DRIVER_DEVICE_ADD AddPort;

static NTSTATUS AddPort(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    UNREFERENCED_PARAMETER(driver);
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = Prepare;
    pnp.EvtDeviceReleaseHardware = Release;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    WDF_FILEOBJECT_CONFIG files;
    WDF_FILEOBJECT_CONFIG_INIT(&files, OpenFile, NULL, NULL);
    WdfDeviceInitSetFileObjectConfig(init, &files, WDF_NO_OBJECT_ATTRIBUTES);
    UCHAR minor = IRP_MN_QUERY_INTERFACE;
    NTSTATUS s = WdfDeviceInitAssignWdmIrpPreprocessCallback(init, QueryInterface, IRP_MJ_PNP, &minor, 1);
    if (!NT_SUCCESS(s))
        return s;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, PORT_CONTEXT);
    WDFDEVICE device;
    s = WdfDeviceCreate(&init, &attr, &device);
    if (!NT_SUCCESS(s))
        return s;
    PORT_CONTEXT *port = PortContext(device);
    KeInitializeSpinLock(&port->Lock);
    KeInitializeMutex(&port->StatsLock, 0);
    ExInitializeRundownProtection(&port->Queries);
    WDF_WORKITEM_CONFIG work;
    WDF_WORKITEM_CONFIG_INIT(&work, Deliver);
    work.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = device;
    s = WdfWorkItemCreate(&work, &attr, &port->Worker);
    if (!NT_SUCCESS(s))
        return s;
    return WdfDeviceCreateDeviceInterface(device, &Op8DpNativeGuid, NULL);
}

DRIVER_INITIALIZE DriverEntry;

NTSTATUS DriverEntry(PDRIVER_OBJECT object, PUNICODE_STRING registryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, AddPort);
    return WdfDriverCreate(object, registryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
