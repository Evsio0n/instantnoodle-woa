// SPDX-License-Identifier: MIT
// KMDF function driver on the firmware-enumerated ADSP audio DMA requester.
// No hardware registers, DMA mappings or command queues are owned here.
#include <ntddk.h>
#include <wdf.h>

static const GUID AudioRequesterInterface = {
    0xc46acff2, 0x484e, 0x4b5c, {0xb9, 0x0e, 0x41, 0x1d, 0x7f, 0xf8, 0x13, 0x05}};

typedef struct {
    volatile LONG Online;
    volatile LONG Removed;
    volatile LONG Open;
} REQUESTER;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(REQUESTER, GetRequester)

typedef struct {
    BOOLEAN HoldsLease;
} REQUESTER_FILE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(REQUESTER_FILE, GetRequesterFile)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD AddDevice;
EVT_WDF_DEVICE_FILE_CREATE OpenRequester;
EVT_WDF_FILE_CLOSE CloseRequester;
EVT_WDF_DEVICE_D0_ENTRY EnterD0;
EVT_WDF_DEVICE_D0_EXIT LeaveD0;
EVT_WDF_DEVICE_SURPRISE_REMOVAL SurpriseRemoval;

NTSTATUS DriverEntry(PDRIVER_OBJECT Driver, PUNICODE_STRING Registry)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, AddDevice);
    return WdfDriverCreate(Driver, Registry, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}

NTSTATUS AddDevice(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    UNREFERENCED_PARAMETER(Driver);
    WCHAR enumerator[8] = {0};
    ULONG size = 0;
    NTSTATUS status =
        WdfFdoInitQueryProperty(Init, DevicePropertyEnumeratorName, sizeof(enumerator), enumerator, &size);
    if (!NT_SUCCESS(status))
        return status;
    if (size < sizeof(WCHAR) || size > sizeof(enumerator) || size % sizeof(WCHAR) ||
        enumerator[size / sizeof(WCHAR) - 1] != 0)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    UNICODE_STRING actual;
    DECLARE_CONST_UNICODE_STRING(acpi, L"ACPI");
    RtlInitUnicodeString(&actual, enumerator);
    if (!RtlEqualUnicodeString(&actual, &acpi, TRUE))
        return STATUS_NOT_SUPPORTED;

    WDF_PNPPOWER_EVENT_CALLBACKS power;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&power);
    power.EvtDeviceD0Entry = EnterD0;
    power.EvtDeviceD0Exit = LeaveD0;
    power.EvtDeviceSurpriseRemoval = SurpriseRemoval;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &power);
    WdfDeviceInitSetPowerPolicyOwnership(Init, TRUE);
    WdfDeviceInitSetExclusive(Init, TRUE);
    WdfDeviceInitSetCharacteristics(Init, FILE_DEVICE_SECURE_OPEN, TRUE);

    WDF_OBJECT_ATTRIBUTES fileAttributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&fileAttributes, REQUESTER_FILE);
    fileAttributes.ExecutionLevel = WdfExecutionLevelPassive;
    fileAttributes.SynchronizationScope = WdfSynchronizationScopeNone;
    WDF_FILEOBJECT_CONFIG files;
    WDF_FILEOBJECT_CONFIG_INIT(&files, OpenRequester, CloseRequester, WDF_NO_EVENT_CALLBACK);
    WdfDeviceInitSetFileObjectConfig(Init, &files, &fileAttributes);

    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, REQUESTER);
    WDFDEVICE device;
    status = WdfDeviceCreate(&Init, &attributes, &device);
    if (!NT_SUCCESS(status))
        return status;
    WDF_DEVICE_PNP_CAPABILITIES capabilities;
    WDF_DEVICE_PNP_CAPABILITIES_INIT(&capabilities);
    capabilities.Removable = WdfFalse;
    capabilities.SurpriseRemovalOK = WdfFalse;
    WdfDeviceSetPnpCapabilities(device, &capabilities);
    return WdfDeviceCreateDeviceInterface(device, &AudioRequesterInterface, NULL);
}

NTSTATUS EnterD0(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Previous)
{
    UNREFERENCED_PARAMETER(Previous);
    InterlockedExchange(&GetRequester(Device)->Online, 1);
    return STATUS_SUCCESS;
}

NTSTATUS LeaveD0(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Target)
{
    UNREFERENCED_PARAMETER(Target);
    InterlockedExchange(&GetRequester(Device)->Online, 0);
    return STATUS_SUCCESS;
}

VOID SurpriseRemoval(WDFDEVICE Device) { InterlockedExchange(&GetRequester(Device)->Removed, 1); }

VOID OpenRequester(WDFDEVICE Device, WDFREQUEST Request, WDFFILEOBJECT File)
{
    WDF_REQUEST_PARAMETERS params;
    WDF_REQUEST_PARAMETERS_INIT(&params);
    WdfRequestGetParameters(Request, &params);
    ACCESS_MASK access = params.Parameters.Create.SecurityContext->DesiredAccess;
    PCUNICODE_STRING name = WdfFileObjectGetFileName(File);
    ACCESS_MASK allowed = FILE_GENERIC_READ;
    if (WdfRequestGetRequestorMode(Request) != KernelMode || (access & FILE_READ_DATA) == 0 ||
        (access & ~allowed) != 0 || (name != NULL && name->Length != 0)) {
        WdfRequestComplete(Request, STATUS_ACCESS_DENIED);
        return;
    }
    REQUESTER *state = GetRequester(Device);
    if (InterlockedCompareExchange(&state->Open, 1, 0) != 0) {
        WdfRequestComplete(Request, STATUS_SHARING_VIOLATION);
        return;
    }

    WdfDeviceSetStaticStopRemove(Device, FALSE);
    NTSTATUS status = WdfDeviceStopIdle(Device, TRUE);
    if (NT_SUCCESS(status)) {
        if (InterlockedCompareExchange(&state->Removed, 0, 0) != 0 ||
            InterlockedCompareExchange(&state->Online, 0, 0) == 0) {
            status = STATUS_DEVICE_NOT_READY;
            WdfDeviceResumeIdle(Device);
        } else {
            GetRequesterFile(File)->HoldsLease = TRUE;
        }
    }
    if (!NT_SUCCESS(status)) {
        WdfDeviceSetStaticStopRemove(Device, TRUE);
        InterlockedExchange(&state->Open, 0);
    }
    WdfRequestComplete(Request, status);
}

VOID CloseRequester(WDFFILEOBJECT File)
{
    if (GetRequesterFile(File)->HoldsLease) {
        WDFDEVICE device = WdfFileObjectGetDevice(File);
        GetRequesterFile(File)->HoldsLease = FALSE;
        WdfDeviceResumeIdle(device);
        WdfDeviceSetStaticStopRemove(device, TRUE);
        InterlockedExchange(&GetRequester(device)->Open, 0);
    }
}
