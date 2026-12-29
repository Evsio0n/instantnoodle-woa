/* SPDX-License-Identifier: MIT */
/*
 * Driver entry and PnP, in this order:
 *
 *   DeviceAdd        create the device and add its query interfaces (PEP_ResourceInterface.c, PEP_Bcm.c,
 *                    PEP_QcdxPrivate.c)
 *   PrepareHardware  read the ACPI tables, check them against the known board, register with PoFx, then enable the two
 *                    device interfaces that let qcsmmu and qcdx find the PEP
 *
 * When the GPU definitions, the interfaces or the registration are not as expected, PrepareHardware returns an error
 * and the device shows a problem code; nothing bugchecks. Optional parts (processors, GMU and rotator clocks, rail
 * vote, watchdog, reports) only switch themselves off. A registered PEP cannot be unregistered, so the driver has no
 * unload routine.
 */
#include "op8pep.h"
#include "cpu/wake_timer.h"
#include "Op8Fabric.h"
#include "Op8UfsDpm.h"
#include "Op8MmuGate.h"
#include "Op8DmaArrival.h"
#include "Op8Mdss.h"
#include "Op8Handoff.h"
#include "Op8PlatformV1.h"
#include "Op8QcdxPrivate.h"
#include <initguid.h>
#include <devpkey.h>

DRIVER_INITIALIZE DriverEntry;
PVOID volatile g_Op8PublishedDevice;
static EVT_WDF_DRIVER_DEVICE_ADD Op8EvtDeviceAdd;
static EVT_WDF_DEVICE_PREPARE_HARDWARE Op8EvtPrepareHardware;
static EVT_WDF_DEVICE_RELEASE_HARDWARE Op8EvtReleaseHardware;

WDFDRIVER g_Driver;

/* True when Windows bound this device to the op8pep service and it has the given hardware id. */
static BOOLEAN Op8ServicePdo(PDEVICE_OBJECT pdo, PCWSTR target)
{
    WCHAR service[64] = { 0 };
    DEVPROPTYPE type = 0;
    ULONG required = 0;
    if (!pdo ||
        IoGetDevicePropertyData(pdo, &DEVPKEY_Device_Service, LOCALE_NEUTRAL, 0, sizeof(service), service, &required,
                                &type) != STATUS_SUCCESS ||
        type != DEVPROP_TYPE_STRING || required != sizeof(L"op8pep") ||
        !RtlEqualMemory(service, L"op8pep", sizeof(L"op8pep")))
        return FALSE;
    WCHAR ids[320] = { 0 };
    ULONG bytes = 0;
    if (!pdo || IoGetDeviceProperty(pdo, DevicePropertyHardwareID, sizeof(ids), ids, &bytes) != STATUS_SUCCESS ||
        bytes < 4 || bytes > sizeof(ids) || bytes % sizeof(WCHAR) || ids[bytes / 2 - 1] || ids[bytes / 2 - 2])
        return FALSE;
    UNICODE_STRING expected, id;
    RtlInitUnicodeString(&expected, target);
    for (ULONG i = 0; i < bytes / 2 && ids[i]; i += id.Length / sizeof(WCHAR) + 1) {
        RtlInitUnicodeString(&id, ids + i);
        if (RtlEqualUnicodeString(&id, &expected, TRUE))
            return TRUE;
    }
    return FALSE;
}

static BOOLEAN Op8NativePdo(PDEVICE_OBJECT pdo)
{
    return Op8ServicePdo(pdo, L"ACPI\\QCOM2519");
}

static NTSTATUS Op8EvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    NTSTATUS st;

    Op8Log(OP8EV_PREPARE_HW, STATUS_SUCCESS, WdfCmResourceListGetCount(Translated), 0);

    /* PrepareHardware can come again after a stop and start, but PoFx registration is once per boot. */
    if (InterlockedCompareExchange(&g_Op8Registered, 0, 0) != 0) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    PDEVICE_OBJECT pdo = WdfDeviceWdmGetPhysicalDevice(Device);
    if (!Op8NativePdo(pdo))
        return STATUS_NO_SUCH_DEVICE;

    /* The parts that keep clocks or rails need the firmware's 19-entry resource list. The display rail vote alone
     * works with the older list too (Op8RpmhStart). */
    if (Op8NeedsOwnership() && !Op8MmuList(Raw, Translated) && !Op8DropOwnership())
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    /* Whether op8pep owns devices must be settled before PoFx can send the first PREPARE_DEVICE. */
    /* Verify the real EBS record before
     * irreversibly registering this opt-in PEP or touching an AMC. */
    st=Op8ExitPrepare(Device,Raw,Translated);
    if (st!=STATUS_SUCCESS) return st;
    st = Op8IslandQueueCreate(Device);
    if (!NT_SUCCESS(st)) return st;
    /* Must be settled before PoFx can send the first PREPARE_DEVICE; with SmmuVotes it takes the clock words later. */
    if (!g_Op8Features.SmmuVotes)
        Op8GccPrepare(Raw, Translated);
    Op8ApplyAcpiGate(Device);
    Op8CpuGate(Device);

    if (g_Op8Features.EvaluateStnd) {
        st = Op8ReadStnd(Device);
        Op8Log(OP8EV_STND, st, g_Op8Stnd.Listed, g_Op8Stnd.Devices);
    }

    if (!g_Op8Features.AcceptDevices || !g_Op8Features.EvaluateStnd ||
        InterlockedCompareExchange(&g_Op8GpuSchema, 0, 0) != OP8_GPU_SCHEMA_VALID)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    /* Registration cannot be undone, so first only check that both interfaces could be enabled. */
    st = Op8ClaimLink(&Op8PepContext(Device)->BcmLink, &Op8BcmClass, pdo, TRUE, TRUE);
    Op8Log(OP8EV_BCM_PUBLISH, st, 0, 0);
    if (st != STATUS_SUCCESS) {
        g_Op8Features.AcceptDevices = 0;
        return st;
    }
    st = Op8ClaimLink(&Op8PepContext(Device)->Existing, &Op8PepInterface, pdo, TRUE, TRUE);
    if (st != STATUS_SUCCESS) {
        g_Op8Features.AcceptDevices = 0;
        Op8Log(OP8EV_SMMC_PUBLISH, st, 1, 0);
        return st;
    }
    st = Op8RegisterPlugin();
    if (NT_SUCCESS(st))
        Op8StartThermal();
    if (NT_SUCCESS(st) && g_Op8Features.AcceptDevices) {
        /* qcsmmu opens the first link of the class, even an inactive one. The link that is already registered for
         * this device is therefore enabled; a second one is never added. */
        if (Op8SmmcBegin())
            InterlockedExchange(&Op8PepContext(Device)->Prepared, 1);
        NTSTATUS publish = STATUS_NOT_SUPPORTED;
        OP8_PEP_CONTEXT *ctx = Op8PepContext(Device);
        publish = Op8ClaimLink(&ctx->Existing, &Op8PepInterface, pdo,
                               ctx->Prepared && Op8SmmcState() == OP8_SMMC_WAITING &&
                                   InterlockedCompareExchange(&g_Op8KernelMissing, 0, 0) == 0,
                               FALSE);

        if (publish == STATUS_SUCCESS &&
            InterlockedCompareExchangePointer(&g_Op8PublishedDevice, Device, NULL) != NULL) {
            (void)Op8DropLink(&ctx->Existing, FALSE);
            publish = STATUS_INVALID_DEVICE_STATE;
        }
        if (publish == STATUS_SUCCESS) {
            ULONG64 gate = Op8SmmcState();
            publish = Op8ClaimLink(&ctx->BcmLink, &Op8BcmClass, pdo,
                                   ctx->Prepared && (gate == OP8_SMMC_WAITING || gate == OP8_SMMC_ACCEPTED) &&
                                       !g_Op8KernelMissing && g_Op8Registered == 1 && g_Op8Features.AcceptDevices,
                                   FALSE);
            Op8Log(OP8EV_BCM_PUBLISH, publish, 1, gate);
            if (publish != STATUS_SUCCESS) {
                g_Op8Features.AcceptDevices = 0;
                (void)InterlockedCompareExchangePointer(&g_Op8PublishedDevice, NULL, Device);
                (void)Op8DropLink(&ctx->BcmLink, FALSE);
                (void)Op8DropLink(&ctx->Existing, FALSE);
            }
        }
        if (publish != STATUS_SUCCESS) {
            if (InterlockedExchange(&ctx->Prepared, 0))
                Op8SmmcEnd();
            g_Op8Features.AcceptDevices = 0;
            st = publish;
        }
        Op8Log(OP8EV_SMMC_PUBLISH, publish, 0, 0);
    }
    if (NT_SUCCESS(st)) {
        if (g_Op8Features.SmmuVotes)
            Op8GccPrepare(Raw, Translated);
        Op8RpmhStart(Raw,Translated);
        if (!g_Op8Features.SleepTcs && !g_Op8Features.TcuRetention) Op8LpiStart();
        Op8UfsBranchStart(Device,Raw,Translated);
        Op8PcieTbuStart(Device,Raw,Translated);
        if (g_Op8Features.EmbeddedGovernor) {
            UNICODE_STRING service;
            RtlInitUnicodeString(&service,WdfDriverGetRegistryPath(g_Driver));
            (void)Op8EmbeddedStart(&service);
        }
        Op8MmuStart();
        Op8GpuPolicyStart(Device);
        Op8VideoStart(Device);
        Op8ResidencyStart(Device);
        Op8KeyStart(Device);
        Op8PlatformStart(Device);
    }
    /* State before the SMMUs start. */
    Op8ProbeSmmu();
    Op8SaveStatus(g_Driver);
    if (NT_SUCCESS(st)) {
        HANDLE h;
        if (NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, Op8MonitorThread, NULL)))
            ZwClose(h);
    }

    Op8Log(OP8EV_PREPARE_HW, st, 1, 0);
    return st;
}

/* Withdraws the published device and both interfaces, and stops the idle queue. The PoFx registration stays. */
static NTSTATUS Op8EvtReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    UNREFERENCED_PARAMETER(Translated);
    /* Drain before withdrawing the PEP
     * context used by the last HFI acknowledgement. */
    if (g_Op8PublishedDevice==Device) {
        Op8ExitWakeBus();
        Op8VideoStop();
        Op8GpuPolicyStop(Device);
        Op8GmuPower(GMU_PEP_D0|GateBoth,FALSE);
        Op8BcmInvalidate();
    }
    Op8PlatformDrain();
    Op8KeyStop();
    (void)InterlockedCompareExchangePointer(&g_Op8PublishedDevice, NULL, Device);
    Op8MdssStop(Device);
    Op8HandoffStop();
    Op8ResidencyStop();
    Op8IslandStop();
    Op8PlatformStop();
    Op8MmuStop();
    Op8EmbeddedStop();
    Op8MmcxStop();
    Op8GccStop();
    Op8StopIdleQueue();

    InterlockedExchange(&g_Op8GpuSchema, 0);
    if (InterlockedExchange(&Op8PepContext(Device)->Prepared, 0))
        Op8SmmcEnd();
    g_Op8Features.AcceptDevices = 0;
    NTSTATUS bcm = Op8DropLink(&Op8PepContext(Device)->BcmLink, FALSE);
    NTSTATUS smmc = Op8DropLink(&Op8PepContext(Device)->Existing, FALSE);
    return bcm == STATUS_SUCCESS ? smmc : bcm;
}

static EVT_WDF_OBJECT_CONTEXT_CLEANUP Op8NativeCleanup;

static VOID Op8NativeCleanup(WDFOBJECT object)
{
    Op8QcdxCleanup();
    if ((PVOID)object==g_Op8PublishedDevice) Op8HandoffStop();
    (void)InterlockedCompareExchangePointer(&g_Op8PublishedDevice, NULL, object);
    /* PnP has already disabled the links at this point; only the strings are left to free. */
    OP8_EXISTING_LINK *bcm = &Op8PepContext((WDFDEVICE)object)->BcmLink;
    if (bcm->allocation) {
        ExFreePool(bcm->allocation);
        bcm->allocation = NULL;
    }
    OP8_EXISTING_LINK *link = &Op8PepContext((WDFDEVICE)object)->Existing;

    if (link->allocation) {
        ExFreePool(link->allocation);
        link->allocation = NULL;
    }
}

static EVT_WDF_DEVICE_D0_ENTRY GovD0;
static EVT_WDF_DEVICE_D0_EXIT GovDx;
static NTSTATUS GovD0(WDFDEVICE d,WDF_POWER_DEVICE_STATE prev)
{
    UNREFERENCED_PARAMETER(d);UNREFERENCED_PARAMETER(prev);
    if (g_Op8PublishedDevice==d) {Op8LpiResumeBoundary();Op8GmuPower(GMU_PEP_D0,TRUE);Op8GpuPolicyD0(TRUE);}
    Op8EmbeddedPause(FALSE);
    if (g_Op8PublishedDevice==d) Op8DspIdlePower(TRUE);
    /* Boot clients may already be running.
     * Announce readiness only after the real board maps are acquired. */
    if (g_Op8PublishedDevice==d && g_Op8Features.DmaGuard && Op8MmuBound())
        Op8DmaAnnounce();
    return STATUS_SUCCESS;
}
static NTSTATUS GovDx(WDFDEVICE d,WDF_POWER_DEVICE_STATE next)
{
    UNREFERENCED_PARAMETER(d);UNREFERENCED_PARAMETER(next);
    if (g_Op8PublishedDevice==d) {Op8DspIdlePower(FALSE);Op8GpuPolicyD0(FALSE);Op8GmuPower(GMU_PEP_D0,FALSE);}
    Op8EmbeddedPause(TRUE);return STATUS_SUCCESS;
}
static NTSTATUS Op8EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDFDEVICE device;
    NTSTATUS st;
    UCHAR *out;
    ULONG got = 0;

    UNREFERENCED_PARAMETER(Driver);
    /* IPW0 has a separate KMDF
     * lifetime. Never register a PEP or a second QCDX interface on it. */
    PDEVICE_OBJECT pdo=WdfFdoInitWdmGetPhysicalDevice(Init);
    if (Op8ServicePdo(pdo,L"ACPI\\OPN0F52") ||
        Op8ServicePdo(pdo,L"ACPI\\VEN_OPN&DEV_0F52"))
        return Op8IpccAdd(Init);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDeviceD0Entry=GovD0;
    pnp.EvtDeviceD0Exit=GovDx;
    pnp.EvtDevicePrepareHardware = Op8EvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = Op8EvtReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);

    st = Op8TraceInit(Init);
    if (!NT_SUCCESS(st))
        return st;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, OP8_PEP_CONTEXT);
    attributes.EvtCleanupCallback = Op8NativeCleanup;

    /* qcdx opens the PEP by device name to reach the ACD interface. */
    if (Op8NativePdo(WdfFdoInitWdmGetPhysicalDevice(Init))) {
        st = Op8QcdxNameDevice(Init);
        if (!NT_SUCCESS(st))
            return st;
    }
    st = WdfDeviceCreate(&Init, &attributes, &device);
    Op8Log(OP8EV_DEVICE_ADD, st, 0, 0);
    if (!NT_SUCCESS(st))
        return st;

    st = Op8GmuVotePublish(device);
    if (!NT_SUCCESS(st)) return st;
    st = Op8MmuGatePublish(device);
    if (!NT_SUCCESS(st)) return st;
    st = Op8DmaPublish(device);
    if (!NT_SUCCESS(st)) return st;
    st = Op8MdssPublish(device);
    if (!NT_SUCCESS(st)) return st;
    st = Op8HandoffPublish(device);
    if (!NT_SUCCESS(st)) return st;
    st = Op8AddResourceInterface(device);
    if (!NT_SUCCESS(st))
        return st;

    st = Op8AddBcmInterface(device);
    if (!NT_SUCCESS(st))
        return st;

    /* ACD and LTVR. qcdx runs without them, so a failure is recorded and ignored. */
    (void)Op8QcdxAdd(device);

    /* PEP0.PEPH: qcpep only logs it (Package(1){String}); we do the same. */
    out = ExAllocatePool2(POOL_FLAG_NON_PAGED, 512, OP8PEP_TAG);
    if (out) {
        st = Op8AcpiEvaluate(device, 'HPEP', out, 512, &got);
        Op8Log(OP8EV_PEPH, st, got, 0);
        ExFreePoolWithTag(out, OP8PEP_TAG);
    }
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    NTSTATUS st;

    Op8Log(OP8EV_DRIVER_ENTRY, STATUS_SUCCESS, 0, 0);
    WDF_DRIVER_CONFIG_INIT(&config, Op8EvtDeviceAdd);
    /* No EvtDriverUnload: a registered PEP cannot be unregistered, so the driver must never unload. */
    st = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, &g_Driver);
    if (!NT_SUCCESS(st))
        return st;
    Op8VideoInit();
    Op8UfsDpmInit();
    Op8GmuPolicyInit();
    Op8MmuInit();
    Op8IslandInit();
    Op8MdssInitialize();
    Op8InitIdleQueue();
    Op8ReadFeatures(g_Driver);

    Op8WdJoin(g_Driver);
    return STATUS_SUCCESS;
}
