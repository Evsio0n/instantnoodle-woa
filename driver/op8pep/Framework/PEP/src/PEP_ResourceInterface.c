/* 2026-12-12: Stage 2 resource registration only.
 * The v1 client passes a kernel buffer without an independent size. Snapshot a
 * fixed upper bound with MmCopyMemory and validate the complete board schema. */
#include "../../../inc/op8pep.h"

typedef struct {
    INTERFACE Header;
    NTSTATUS (*RegisterResources)(const VOID *Buffer);
} OP8_RESOURCE_INTERFACE;
C_ASSERT(sizeof(OP8_RESOURCE_INTERFACE) == 40);
C_ASSERT(FIELD_OFFSET(OP8_RESOURCE_INTERFACE, RegisterResources) == 32);

static const GUID ResourceType = {
    0xa0e1dd36, 0xdfb9, 0x4c0e, {0xbb, 0xaa, 0x78, 0xf0, 0x74, 0x6b, 0xe1, 0x81}
};

#include "PEP_SmmcGate.inc"
#include "PEP_InterfaceTrace.inc"
static NTSTATUS RegisterResources(const VOID *Buffer)
{
    UCHAR snapshot[OP8_SMMC_BYTES];
    MM_COPY_ADDRESS source;
    SIZE_T copied = 0;
    NTSTATUS status = STATUS_INVALID_PARAMETER;

    ULONG64 token=Op8SmmcState();
    if (!SmmcAccepting(token) || KeGetCurrentIrql() > APC_LEVEL || !g_Op8Registered || !g_Op8Features.AcceptDevices)
        return STATUS_INVALID_DEVICE_STATE;
    if ((ULONG_PTR)Buffer >= (ULONG_PTR)MmSystemRangeStart &&
        (ULONG_PTR)Buffer <= MAXULONG_PTR - sizeof(snapshot)) {
        source.VirtualAddress = (PVOID)Buffer;
        status = MmCopyMemory(snapshot, source, sizeof(snapshot), MM_COPY_MEMORY_VIRTUAL, &copied);
        if (NT_SUCCESS(status))
            status = copied==sizeof(snapshot) ? Op8ValidateSmmc(snapshot,(ULONG)copied) : STATUS_INVALID_BUFFER_SIZE;
    }
    if (!SmmcCommit(token, NT_SUCCESS(status))) status=STATUS_INVALID_DEVICE_STATE;
    Op8Log(OP8EV_SMMC_REGISTER, status, copied, Op8SmmcState());
    return status;
}

static EVT_WDF_DEVICE_PROCESS_QUERY_INTERFACE_REQUEST ResourceQuery;
static NTSTATUS ResourceQuery(WDFDEVICE Device, LPGUID Type, PINTERFACE Exposed, PVOID Data)
{
    NTSTATUS status = STATUS_NOT_SUPPORTED;
    if (!Device || !Type || !Exposed) return STATUS_INVALID_PARAMETER;
    UNREFERENCED_PARAMETER(Data);
    if (Op8PepContext(Device)->Prepared && SmmcAccepting(Op8SmmcState()) &&
        g_Op8Registered && g_Op8Features.AcceptDevices &&
        RtlEqualMemory(Type, &ResourceType, sizeof(GUID)) &&
        Exposed->Size == sizeof(OP8_RESOURCE_INTERFACE) && Exposed->Version == 1)
        status = STATUS_SUCCESS;
    Op8Log(OP8EV_SMMC_QUERY, status, Exposed->Size, Exposed->Version);
    return status;
}

NTSTATUS Op8AddResourceInterface(WDFDEVICE Device)
{
    WDF_QUERY_INTERFACE_CONFIG config;
    OP8_RESOURCE_INTERFACE iface = {0};
    iface.Header.Size = sizeof(iface);
    iface.Header.Version = 1;
    iface.Header.InterfaceReference = WdfDeviceInterfaceReferenceNoOp;
    iface.Header.InterfaceDereference = WdfDeviceInterfaceDereferenceNoOp;
    iface.RegisterResources = RegisterResources;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&config, &iface.Header, &ResourceType, ResourceQuery);
    return WdfDeviceAddQueryInterface(Device, &config);
}
