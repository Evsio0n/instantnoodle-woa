/* SPDX-License-Identifier: MIT */
/*
 * The interface qcsmmu uses to describe the SMMUs' power resources.
 *
 * The description is compared with the known one (Acpi_SmmuResources.c) and nothing else happens: the firmware holds
 * those resources. Its acceptance is what opens the bandwidth interface in PEP_Bcm.c.
 */
#include "op8pep.h"
#include "PEP_Links.h"
#include "PEP_Utilities.h"
#include "PEP_Feature.h"
#include "PEP_Main.h"
#include "PEP_ResourceInterface.h"

typedef struct {
    INTERFACE Header;
    NTSTATUS (*RegisterResources)(const VOID *Buffer);
} OP8_RESOURCE_INTERFACE;

C_ASSERT(sizeof(OP8_RESOURCE_INTERFACE) == 40);
C_ASSERT(FIELD_OFFSET(OP8_RESOURCE_INTERFACE, RegisterResources) == 32);

static const GUID ResourceType = { 0xa0e1dd36, 0xdfb9, 0x4c0e, { 0xbb, 0xaa, 0x78, 0xf0, 0x74, 0x6b, 0xe1, 0x81 } };

/* High half: generation, 0 = never opened. Low half: 0 closed, 1 waiting for a description, 2 accepted, 3 rejected. */
static volatile LONG64 g_SmmcGate;

ULONG64 Op8SmmcState(VOID)
{
    return (ULONG64)InterlockedCompareExchange64(&g_SmmcGate, 0, 0);
}

BOOLEAN Op8SmmcBegin(VOID)
{
    ULONG64 token = Op8SmmcState();

    /* The interface has no context argument, so an old caller could not be told from a new one. One opening per
     * boot. */
    if (token != 0)
        return FALSE;
    ULONG64 next = token + 0x100000001ULL;
    return (ULONG64)InterlockedCompareExchange64(&g_SmmcGate, (LONG64)next, (LONG64)token) == token;
}

VOID Op8SmmcEnd(VOID)
{
    InterlockedAnd64(&g_SmmcGate, (LONG64)0xffffffff00000000ULL);
}

static BOOLEAN SmmcAccepting(ULONG64 token)
{
    return (token >> 32) != 0 && ((ULONG)token == 1 || (ULONG)token == 2);
}

static BOOLEAN SmmcCommit(ULONG64 token, BOOLEAN valid)
{
    ULONG64 current = token;
    while (SmmcAccepting(current) && (current >> 32) == (token >> 32)) {
        ULONG64 next = (current & 0xffffffff00000000ULL) | (valid ? 2u : 3u);
        ULONG64 old = (ULONG64)InterlockedCompareExchange64(&g_SmmcGate, (LONG64)next, (LONG64)current);
        if (old == current)
            return TRUE;
        current = old;
    }
    return FALSE;
}

static EVT_WDFDEVICE_WDM_IRP_PREPROCESS Op8TraceRequest;
/* Logs opens and interface queries before the framework answers them. Changes nothing. */
static NTSTATUS Op8TraceRequest(WDFDEVICE device, PIRP irp)
{
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    ULONG event = 0;
    ULONG64 details = 0;
    if (stack->MajorFunction == IRP_MJ_CREATE) {
        event = OP8EV_OPEN_SEEN;
        details = irp->RequestorMode == KernelMode;
    } else if (stack->MajorFunction == IRP_MJ_PNP && stack->MinorFunction == IRP_MN_QUERY_INTERFACE &&
               irp->RequestorMode == KernelMode) {
        const GUID *type = stack->Parameters.QueryInterface.InterfaceType;
        static const GUID bcm = { 0x99f8bbdb, 0x5b65, 0x444b, { 0xad, 0xbe, 0x5b, 0x87, 0xef, 0xed, 0xd7, 0x6c } };
        if (type && RtlEqualMemory(type, &ResourceType, sizeof(*type)))
            event = OP8EV_SMMC_SEEN;
        if (type && RtlEqualMemory(type, &bcm, sizeof(*type)))
            event = OP8EV_BCM_SEEN;
        details = ((ULONG64)stack->Parameters.QueryInterface.Size << 32) | stack->Parameters.QueryInterface.Version;
    }
    if (event)
        Op8Log(event, STATUS_SUCCESS, details, Op8SmmcState());
    IoSkipCurrentIrpStackLocation(irp);
    return WdfDeviceWdmDispatchPreprocessedIrp(device, irp);
}

NTSTATUS Op8TraceInit(PWDFDEVICE_INIT init)
{
    UCHAR minor = IRP_MN_QUERY_INTERFACE;
    NTSTATUS st = WdfDeviceInitAssignWdmIrpPreprocessCallback(init, Op8TraceRequest, IRP_MJ_PNP, &minor, 1);
    if (!NT_SUCCESS(st))
        return st;
    return WdfDeviceInitAssignWdmIrpPreprocessCallback(init, Op8TraceRequest, IRP_MJ_CREATE, NULL, 0);
}

/* The buffer comes without a size. A fixed number of bytes is copied, then checked as a whole. */
static NTSTATUS RegisterResources(const VOID *Buffer)
{
    UCHAR snapshot[OP8_SMMC_BYTES];
    MM_COPY_ADDRESS source;
    SIZE_T copied = 0;
    NTSTATUS status = STATUS_INVALID_PARAMETER;

    ULONG64 token = Op8SmmcState();
    if (!SmmcAccepting(token) || KeGetCurrentIrql() > APC_LEVEL || !g_Op8Registered || !g_Op8Features.AcceptDevices)
        return STATUS_INVALID_DEVICE_STATE;
    if ((ULONG_PTR)Buffer >= (ULONG_PTR)MmSystemRangeStart && (ULONG_PTR)Buffer <= MAXULONG_PTR - sizeof(snapshot)) {
        source.VirtualAddress = (PVOID)Buffer;
        status = MmCopyMemory(snapshot, source, sizeof(snapshot), MM_COPY_MEMORY_VIRTUAL, &copied);
        if (NT_SUCCESS(status))
            status = copied == sizeof(snapshot) ? Op8ValidateSmmc(snapshot, (ULONG)copied) : STATUS_INVALID_BUFFER_SIZE;
    }
    if (!SmmcCommit(token, NT_SUCCESS(status)))
        status = STATUS_INVALID_DEVICE_STATE;
    Op8Log(OP8EV_SMMC_REGISTER, status, copied, Op8SmmcState());
    return status;
}

static EVT_WDF_DEVICE_PROCESS_QUERY_INTERFACE_REQUEST ResourceQuery;

static NTSTATUS ResourceQuery(WDFDEVICE Device, LPGUID Type, PINTERFACE Exposed, PVOID Data)
{
    NTSTATUS status = STATUS_NOT_SUPPORTED;
    if (!Device || !Type || !Exposed)
        return STATUS_INVALID_PARAMETER;
    UNREFERENCED_PARAMETER(Data);
    if (Op8PepContext(Device)->Prepared && SmmcAccepting(Op8SmmcState()) && g_Op8Registered &&
        g_Op8Features.AcceptDevices && RtlEqualMemory(Type, &ResourceType, sizeof(GUID)) &&
        Exposed->Size == sizeof(OP8_RESOURCE_INTERFACE) && Exposed->Version == 1)
        status = STATUS_SUCCESS;
    Op8Log(OP8EV_SMMC_QUERY, status, Exposed->Size, Exposed->Version);
    return status;
}

NTSTATUS Op8AddResourceInterface(WDFDEVICE Device)
{
    WDF_QUERY_INTERFACE_CONFIG config;
    OP8_RESOURCE_INTERFACE iface = { 0 };
    iface.Header.Size = sizeof(iface);
    iface.Header.Version = 1;
    iface.Header.InterfaceReference = WdfDeviceInterfaceReferenceNoOp;
    iface.Header.InterfaceDereference = WdfDeviceInterfaceDereferenceNoOp;
    iface.RegisterResources = RegisterResources;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&config, &iface.Header, &ResourceType, ResourceQuery);
    return WdfDeviceAddQueryInterface(Device, &config);
}
