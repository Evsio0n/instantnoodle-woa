/*
 * PEP_Driver.c — driver and PnP entry points (qcpep: DriverEntry, EvtDeviceAdd 0x20DD2C, EvtDevicePrepareHardware 0x214C18).
 *
 * qcpep order (project notes §1):
 *   DeviceAdd:        PEPH, TSENS map, INTR + GLINK, then queue the STND work item
 *   PrepareHardware:  subsystem init, PPPM/PPRR + ARC/RSC/PDC, LDCV + CPU DCVS, registry resources,
 *                     set the STND hand-over event, then PoFxRegisterPluginEx
 * The STND work item runs in parallel and waits for that event; when STND was missing the event pointer was NULL
 * and PrepareHardware crashed (boot 913, 0x7E). Here everything runs in one thread, in order, so that race cannot
 * exist: DeviceAdd only evaluates PEPH; PrepareHardware reads features, then STND, then registers with PoFx.
 * Stage 1 does no platform init at all (no TSENS, GLINK, PPP, ARC, RSC, PDC, LDCV, DCVS).
 */
#include "../../../inc/op8pep.h"
#ifdef OP8_QCDX_PRIVATE
#include "../../../inc/Op8QcdxPrivate.h"
#endif

DRIVER_INITIALIZE DriverEntry;
#ifdef OP8_GRAPHICS_DEFAULTS
PVOID volatile g_Op8DefaultDevice;
#endif
static EVT_WDF_DRIVER_DEVICE_ADD Op8EvtDeviceAdd;
static EVT_WDF_DEVICE_PREPARE_HARDWARE Op8EvtPrepareHardware;
static EVT_WDF_DEVICE_RELEASE_HARDWARE Op8EvtReleaseHardware;

static WDFDRIVER g_Driver;
#if defined(OP8_ADMISSION_ONLY) && (defined(OP8_NATIVE_QCOM2519) || defined(OP8_EPSS_TRANSPORT))
#error Admission telemetry cannot be built as an owner
#endif
#include "PEP_Thermal.inc"
#ifdef OP8_EBS_TRACE
#include "PEP_ExitProof.inc"
#endif
#include "../../../inc/Op8Private.h"
#if defined(OP8_NATIVE_QCOM2519)
#include "../../../inc/Op8ExistingLink.h"
#else
#if !defined(OP8_ADMISSION_ONLY)
#include "PEP_Discovery.inc"
#endif
#endif

/* 12-11 run 10 (op8pep.h, OP8_SMMU_PROBES): the SMMU interface GUIDs come from the SMMUINTERFACEID entries of the GPU
 * and display client tables in the DSDT; qcsmmu registers one per instance (DeviceClasses on the daily system). */
OP8_SMMU_PROBES g_Op8Smmu;
static const GUID g_Op8SmmuGuid[2] = {
    { 0x36079ae4, 0x78e8, 0x452d, { 0xaf, 0x50, 0x0c, 0xff, 0x78, 0xb2, 0xf1, 0xca } },   /* MMU0 (apps SMMU) */
    { 0x9833c712, 0x3292, 0x4ffb, { 0xb0, 0xf4, 0x2b, 0xd2, 0x0e, 0x1f, 0x7f, 0x66 } },   /* MMU1 (GPU SMMU) */
};

/* 2026-12-12: WDK 26100 wdm.h / wdmguid.h。
 * Observe arrival and removal independently of the 15 s active-link samples.
 * The callback only records the event. A repeated arrival can be an existing-link replay. */
#include <initguid.h>
#include <wdmguid.h>
#if defined(OP8_NATIVE_QCOM2519)
#include <devpkey.h>
#endif

static const GUID g_PepInterface = {
    0x55beca03, 0xba2c, 0x4fbc, { 0x9e, 0xfc, 0xee, 0x8e, 0xca, 0x56, 0xf0, 0xc7 }
};
#if defined(OP8_NATIVE_QCOM2519)
/* 2026-12-13: Original device only.
 * This experimental build requires OP8A=1 on the actual QCOM2519 node.
 * Never use a second devnode or register a second copy of the class. */
static BOOLEAN Op8ServicePdo(PDEVICE_OBJECT pdo,PCWSTR target)
{
    WCHAR service[64]={0};
    DEVPROPTYPE type=0;
    ULONG required=0;
    if(!pdo || IoGetDevicePropertyData(pdo,&DEVPKEY_Device_Service,LOCALE_NEUTRAL,0,
        sizeof(service),service,&required,&type)!=STATUS_SUCCESS ||
        type!=DEVPROP_TYPE_STRING || required!=sizeof(L"op8pep") ||
        !RtlEqualMemory(service,L"op8pep",sizeof(L"op8pep")))return FALSE;
    WCHAR ids[320]={0};
    ULONG bytes=0;
    if(!pdo || IoGetDeviceProperty(pdo,DevicePropertyHardwareID,sizeof(ids),ids,&bytes)!=STATUS_SUCCESS ||
       bytes<4 || bytes>sizeof(ids) || bytes%sizeof(WCHAR) || ids[bytes/2-1] || ids[bytes/2-2])return FALSE;
    UNICODE_STRING expected,id;
    RtlInitUnicodeString(&expected,target);
    for(ULONG i=0;i<bytes/2 && ids[i];i+=id.Length/sizeof(WCHAR)+1){
        RtlInitUnicodeString(&id,ids+i);
        if(RtlEqualUnicodeString(&id,&expected,TRUE))return TRUE;
    }
    return FALSE;
}
static BOOLEAN Op8NativePdo(PDEVICE_OBJECT pdo)
{
    return Op8ServicePdo(pdo,L"ACPI\\QCOM2519");
}
#ifdef OP8_RAM_GPU
#include "PEP_RamGpu.inc"
#endif
#if defined(OP8_BCL_PARENT_ACK) || defined(OP8_BCL_PNP_PROBE)
/* 2026-12-14: Reject WmiAcpi,
 * QCOM2519, PWAK and test-only siblings before mapping the SPMI bus. */
static BOOLEAN V5IdentityPdo(PDEVICE_OBJECT pdo)
{
    WCHAR service[64]={0};
    DEVPROPTYPE type=0;
    ULONG required=0;
    if(!pdo || IoGetDevicePropertyData(pdo,&DEVPKEY_Device_Service,LOCALE_NEUTRAL,0,
        sizeof(service),service,&required,&type)!=STATUS_SUCCESS ||
        type!=DEVPROP_TYPE_STRING || required!=sizeof(L"op8pep") ||
        !RtlEqualMemory(service,L"op8pep",sizeof(L"op8pep")))return FALSE;
    WCHAR ids[320]={0};
    ULONG bytes=0;
    if(!pdo || IoGetDeviceProperty(pdo,DevicePropertyHardwareID,sizeof(ids),ids,&bytes)!=STATUS_SUCCESS ||
       bytes<4 || bytes>sizeof(ids) || bytes%sizeof(WCHAR) || ids[bytes/2-1] || ids[bytes/2-2])return FALSE;
    UNICODE_STRING expected,id;
    RtlInitUnicodeString(&expected,L"ACPI\\QCOM050C");
    for(ULONG i=0;i<bytes/2 && ids[i];i+=id.Length/sizeof(WCHAR)+1){
        RtlInitUnicodeString(&id,ids+i);
        if(RtlEqualUnicodeString(&id,&expected,TRUE))return TRUE;
    }
    return FALSE;
}
static BOOLEAN V5NativeIdentity(WDFDEVICE device)
{
    return V5IdentityPdo(WdfDeviceWdmGetPhysicalDevice(device));
}
#ifdef OP8_BCL_NATIVE_BUS
#include "PEP_SpmiBus.inc"
#endif
#ifdef OP8_BCL_PNP_PROBE
#include "PEP_SpmiProbe.inc"
#endif
#endif
#endif
#ifdef OP8_DESKTOP_GCC
#include "PEP_DesktopGcc.inc"
#endif
#ifdef OP8_MMU1_READONLY
#include "PEP_Mmu1Clock.inc"
#endif
static const GUID *const g_Classes[] = { &g_Op8SmmuGuid[0], &g_Op8SmmuGuid[1], &g_PepInterface, &Op8PrivateClass };
static PVOID g_Watches[RTL_NUMBER_OF(g_Classes)];

static DRIVER_NOTIFICATION_CALLBACK_ROUTINE Op8InterfaceChange;
static NTSTATUS Op8InterfaceChange(PVOID Notification, PVOID Context)
{
    const DEVICE_INTERFACE_CHANGE_NOTIFICATION *event = Notification;
    ULONG code;
    if (RtlEqualMemory(&event->Event, &GUID_DEVICE_INTERFACE_ARRIVAL, sizeof(GUID)))
        code = OP8EV_INTERFACE_ARRIVAL;
    else if (RtlEqualMemory(&event->Event, &GUID_DEVICE_INTERFACE_REMOVAL, sizeof(GUID)))
        code = OP8EV_INTERFACE_REMOVAL;
    else
        return STATUS_SUCCESS;
    Op8Log(code, STATUS_SUCCESS, (ULONG_PTR)Context, KeQueryInterruptTime() / 10000);
    return STATUS_SUCCESS;
}

static VOID Op8WatchInterfaces(VOID)
{
    ULONG k;
    for (k = 0; k < RTL_NUMBER_OF(g_Classes); ++k) {
        NTSTATUS status = IoRegisterPlugPlayNotification(EventCategoryDeviceInterfaceChange,
            PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES, (PVOID)g_Classes[k],
            WdfDriverWdmGetDriverObject(g_Driver), Op8InterfaceChange, (PVOID)(ULONG_PTR)k, &g_Watches[k]);
        Op8Log(OP8EV_INTERFACE_WATCH, status, k, KeQueryInterruptTime() / 10000);
    }
}

/* 2026-12-13: The daily SMMU
 * client uses the first link including inactive ones. Compare that link with
 * the active set. No link names leave the driver. These two snapshots may
 * race with PnP; never base a power decision on them. */
static ULONG Op8FirstLinkState(PCWSTR all, PCWSTR active, PULONG count)
{
    UNICODE_STRING first, current;
    ULONG match = 0;
    *count = 0;
    if (all && *all)
        RtlInitUnicodeString(&first, all);
    else
        RtlInitUnicodeString(&first, NULL);
    while (active && *active) {
        RtlInitUnicodeString(&current, active);
        if (first.Length && RtlEqualUnicodeString(&first, &current, TRUE))
            match = 1;
        ++*count;
        while (*active)
            ++active;
        ++active;
    }
    if (!first.Length)
        return *count ? 3 : 0;
    return match ? 1 : 2;
}

static VOID Op8ObservePepOrder(PCWSTR all, ULONG total, NTSTATUS status)
{
    PWSTR active = NULL;
    ULONG count = 0, state = 4;
    if (NT_SUCCESS(status)) {
        status = IoGetDeviceInterfaces(&g_PepInterface, NULL, 0, &active);
        if (NT_SUCCESS(status))
            state = Op8FirstLinkState(all, active, &count);
    }
    if (active)
        ExFreePool(active);
    Op8Log(OP8EV_PEP_ORDER, status, ((ULONG64)total << 32) | count, state);
}

static VOID Op8ListInterfaces(VOID)
{
    ULONG k;
    for (k = 0; k < RTL_NUMBER_OF(g_Classes); ++k) {
        PWSTR list = NULL;
        ULONG count = 0;
        NTSTATUS status = IoGetDeviceInterfaces(g_Classes[k], NULL, DEVICE_INTERFACE_INCLUDE_NONACTIVE, &list);
        if (NT_SUCCESS(status) && list) {
            PWSTR cursor = list;
            while (*cursor) {
                ++count;
                while (*cursor)
                    ++cursor;
                ++cursor;
            }
        }
        if (g_Classes[k] == &g_PepInterface)
            Op8ObservePepOrder(list, count, status);
        if (list)
            ExFreePool(list);
        Op8Log(OP8EV_INTERFACE_LIST, status, k, count);
    }
}

VOID Op8ProbeSmmu(VOID)
{
    LONG n = g_Op8Smmu.Count;
    OP8_SMMU_PROBE *p;
    ULONG k;
    if (n < 0 || n >= OP8_SMMU_MAX || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    p = &g_Op8Smmu.Probe[n];
    p->Ms = (ULONG)(KeQueryInterruptTime() / 10000);
    for (k = 0; k < 2; ++k) {
        PWSTR list = NULL;
        NTSTATUS st = IoGetDeviceInterfaces(&g_Op8SmmuGuid[k], NULL, 0, &list);
        p->ListStatus[k] = st;
        p->Links[k] = 0;
        p->OpenStatus[k] = OP8_SMMU_NOT_TRIED;
        if (NT_SUCCESS(st) && list != NULL) {
            PWSTR s = list;
            while (*s != L'\0') {           /* MULTI_SZ: count the links */
                p->Links[k]++;
                while (*s != L'\0')
                    ++s;
                ++s;
            }
            if (list[0] != L'\0') {
                ULONG c;
                if (g_Op8Smmu.Link[k][0] == L'\0') {
                    for (c = 0; c + 1 < RTL_NUMBER_OF(g_Op8Smmu.Link[k]) && list[c] != L'\0'; ++c)
                        g_Op8Smmu.Link[k][c] = list[c];
                    g_Op8Smmu.Link[k][c] = L'\0';
                }
                /* The same open qcdx's arrival work item does first (qcdx sub_140285988). */
                /* 2026-12-13: Historical open above
                 * retired. Enumeration only, including when the link is active. */
            }
        }
        if (list != NULL)
            ExFreePool(list);
    }
    g_Op8Smmu.Count = n + 1;
    Op8Log(OP8EV_SMMU_PROBE, p->OpenStatus[0], ((ULONG64)p->Links[0] << 32) | p->Links[1], (ULONG64)(ULONG)p->OpenStatus[1]);
}

/* Devices register with PoFx after the PEP starts, so the status is written again 60 s and 300 s later. */
/* Stage 2 (12-11): every 15 s for the first 5 minutes, then every 60 s up to 30 minutes — run 7's test boot bugchecked
 * about two minutes in, and a later crash must still leave the newest counters in the hive. */
static KSTART_ROUTINE Op8LaterSave;
static VOID Op8LaterSave(PVOID Context)
{
    LARGE_INTEGER t;
    ULONG i;
    UNREFERENCED_PARAMETER(Context);
    Op8WatchInterfaces();
    Op8ListInterfaces();
    for (i = 0; i < 20 + 25; ++i) {
        t.QuadPart = (i < 20 ? -15LL : -60LL) * 10000000;
        KeDelayExecutionThread(KernelMode, FALSE, &t);
        Op8ProbeSmmu();                    /* 12-11 run 10 */
        Op8ListInterfaces();
        Op8SaveStatus(g_Driver);
    }
    for (i = 0; i < RTL_NUMBER_OF(g_Watches); ++i) {
        if (g_Watches[i])
            IoUnregisterPlugPlayNotificationEx(g_Watches[i]);
    }
#ifdef OP8_SLEEP_STATS
    /* 2026-12-15: Stage 6a: standby is measured hours after boot, so the sleep record
     * (and only it) keeps being written once a minute. A PEP is never unloaded, so this thread never ends. */
    for (;;) {
        t.QuadPart = -60LL * 10000000;
        KeDelayExecutionThread(KernelMode, FALSE, &t);
        Op8SleepSave(g_Driver);
    }
#else
    PsTerminateSystemThread(STATUS_SUCCESS);
#endif
}

static NTSTATUS Op8EvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    NTSTATUS st;
    UNREFERENCED_PARAMETER(Raw);
    UNREFERENCED_PARAMETER(Translated);

    Op8Log(OP8EV_PREPARE_HW, STATUS_SUCCESS, WdfCmResourceListGetCount(Translated), 0);

    /* qcpep may see PrepareHardware again after a stop/start; PoFx registration is once per boot. */
    if (InterlockedCompareExchange(&g_Op8Registered, 0, 0) != 0){
#if defined(OP8_NATIVE_QCOM2519)
        return STATUS_INVALID_DEVICE_STATE;
#else
        return STATUS_SUCCESS;
#endif
    }
#if defined(OP8_NATIVE_QCOM2519)
    PDEVICE_OBJECT pdo=WdfDeviceWdmGetPhysicalDevice(Device);
    if(!Op8NativePdo(pdo))return STATUS_NO_SUCH_DEVICE;
#ifdef OP8_EBS_TRACE
    CaptureExit(Device);
#endif
#endif

    /* Stage 2: decide device ownership before PoFx can send the first PREPARE_DEVICE. */
#ifdef OP8_MMU1_READONLY
    M1Prepare(Raw,Translated);
#endif
#ifdef OP8_DESKTOP_GCC
    DesktopGccPrepare(Raw,Translated);
#elif defined(OP8_M1_PARENT)
    M1PrepareAssigned(Raw,Translated);
#endif
    Op8ApplyAcpiGate(Device);
#ifdef OP8_CPU_PPM
    Op8CpuGate(Device);    /* 2026-12-15: stage 4a, \_SB.PEP0.OPPM before PoFx registration (PEP_CpuPpm.inc) */
#endif
#if defined(OP8_ADMISSION_ONLY)
    /* 2026-12-13: Never own a device during a coexistence test. */
    g_Op8Features.AcceptDevices=0;
#endif

    if (g_Op8Features.EvaluateStnd) {
        st = Op8ReadStnd(Device);          /* read and remember only; no device is accepted in stage 1 */
        Op8Log(OP8EV_STND, st, g_Op8Stnd.Listed, g_Op8Stnd.Devices);
    }

#if defined(OP8_NATIVE_QCOM2519)
    if(!g_Op8Features.AcceptDevices || !g_Op8Features.EvaluateStnd ||
       InterlockedCompareExchange(&g_Op8GpuSchema,0,0)!=OP8_GPU_SCHEMA_VALID)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
#ifdef OP8_DESKTOP_BCM_LINK
    /* 2026-12-14: #13: QCDX opens the
     * BCM class before querying v1. Probe separately before registering PoFx.
     * Never register a sibling or substitute the similarly named E76C class. */
    st=Op8ClaimLink(&Op8PepContext(Device)->BcmLink,&Op8BcmClass,pdo,TRUE,TRUE);
    Op8Log(OP8EV_BCM_PUBLISH,st,0,0);
    if(st!=STATUS_SUCCESS){g_Op8Features.AcceptDevices=0;return st;}
#endif
    st=Op8ClaimLink(&Op8PepContext(Device)->Existing,&g_PepInterface,pdo,TRUE,TRUE);
    if(st!=STATUS_SUCCESS){
        g_Op8Features.AcceptDevices=0;
        Op8Log(OP8EV_SMMC_PUBLISH,st,1,0);
        return st;
    }
#endif
    st = Op8RegisterPlugin();
    if (NT_SUCCESS(st)) Op8StartThermal();
    if (NT_SUCCESS(st) && g_Op8Features.AcceptDevices) {
        /* 2026-12-13: UFS #2246–48: qcsmmu includes inactive
         * interfaces and opens only the first link. Publishing the vendor class from OP8P2519
         * leaves an earlier, inactive link on subsequent QCOM2519 boots. Observe only.
         * Keep the SMMC parser and direct query contract, without registering a PnP link. */
        if (Op8SmmcBegin())
            InterlockedExchange(&Op8PepContext(Device)->Prepared,1);
        NTSTATUS publish = STATUS_NOT_SUPPORTED;
#if defined(OP8_NATIVE_QCOM2519)
        OP8_PEP_CONTEXT *ctx=Op8PepContext(Device);
        publish=Op8ClaimLink(&ctx->Existing,&g_PepInterface,pdo,
            ctx->Prepared && Op8SmmcState()==0x100000001ULL &&
            InterlockedCompareExchange(&g_Op8KernelMissing,0,0)==0,FALSE);
#ifdef OP8_GRAPHICS_DEFAULTS
        /* 2026-12-14: PoFx registration
         * alone does not authorize even the empty G1MD actions. */
        if(publish==STATUS_SUCCESS &&
           InterlockedCompareExchangePointer(&g_Op8DefaultDevice,Device,NULL)!=NULL){
            (void)Op8DropLink(&ctx->Existing,FALSE);
            publish=STATUS_INVALID_DEVICE_STATE;
        }
#endif
#ifdef OP8_DESKTOP_BCM_LINK
        if(publish==STATUS_SUCCESS){
            ULONG64 gate=Op8SmmcState();
            publish=Op8ClaimLink(&ctx->BcmLink,&Op8BcmClass,pdo,
                ctx->Prepared && (gate==0x100000001ULL || gate==0x100000002ULL) &&
                !g_Op8KernelMissing && g_Op8Registered==1 && g_Op8Features.AcceptDevices,FALSE);
            Op8Log(OP8EV_BCM_PUBLISH,publish,1,gate);
            if(publish!=STATUS_SUCCESS){
                g_Op8Features.AcceptDevices=0;
                (void)InterlockedCompareExchangePointer(&g_Op8DefaultDevice,NULL,Device);
                (void)Op8DropLink(&ctx->BcmLink,FALSE);
                (void)Op8DropLink(&ctx->Existing,FALSE);
            }
        }
#endif
        if(publish!=STATUS_SUCCESS){
            if(InterlockedExchange(&ctx->Prepared,0))Op8SmmcEnd();
            g_Op8Features.AcceptDevices=0;
            st=publish;
        }
#endif
        Op8Log(OP8EV_SMMC_PUBLISH, publish, 0, 0);
    }
    Op8ProbeSmmu();                        /* 12-11 run 10: baseline before the SMMUs start */
    Op8SaveStatus(g_Driver);
    if (NT_SUCCESS(st)) {
        HANDLE h;
        if (NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, Op8LaterSave, NULL)))
            ZwClose(h);
    }
    /* A failed registration leaves Windows without a PEP; the device then shows the error code instead of a bugcheck. */
    /* 12-11 (first phone run): return success anyway. MMU0 and MMU1 have _DEP on PEP0, so a failed start would keep both
     * SMMUs (and the GPU behind MMU1) down and could cost the ssh link the test reads through; the status is in the
     * registry (Status_Registered, Status_Log) instead. */
    Op8Log(OP8EV_PREPARE_HW, st, 1, 0);
#if defined(OP8_NATIVE_QCOM2519)
    return st;
#else
    return STATUS_SUCCESS;
#endif
}

static NTSTATUS Op8EvtReleaseHardware(WDFDEVICE Device,WDFCMRESLIST Translated)
{
    UNREFERENCED_PARAMETER(Translated);
#ifdef OP8_GRAPHICS_DEFAULTS
    (void)InterlockedCompareExchangePointer(&g_Op8DefaultDevice,NULL,Device);
#endif
#ifdef OP8_DESKTOP_GCC
#ifdef OP8_BOOT_RESERVATION
    StartupStop();
#endif
    DesktopGccStop();
#endif
#ifdef OP8_MMU1_READONLY
    M1Stop();
#endif
#if defined(OP8_POFX_HOLD_WORKER) || defined(OP8_POFX_KONA_WORKER)
    Op8StopIdleQueue();
#endif
#if defined(OP8_KONA_SUPPLY)
#ifdef OP8_KONA_PLATFORM
    Op8PlatformStop();
#ifdef OP8_M1_PARENT
    InterlockedExchange(&m1Assigned,-1);
#endif
#endif
    Op8BclStop();
#endif
    Op8PpmStop();
    /* 2026-12-13: Invalidate old declarations on release. */
    InterlockedExchange(&g_Op8GpuSchema,0);
    if (InterlockedExchange(&Op8PepContext(Device)->Prepared,0))
        Op8SmmcEnd();
#if defined(OP8_NATIVE_QCOM2519)
    g_Op8Features.AcceptDevices=0;
#ifdef OP8_DESKTOP_BCM_LINK
    NTSTATUS bcm=Op8DropLink(&Op8PepContext(Device)->BcmLink,FALSE);
    NTSTATUS smmc=Op8DropLink(&Op8PepContext(Device)->Existing,FALSE);
    return bcm==STATUS_SUCCESS?smmc:bcm;
#else
    return Op8DropLink(&Op8PepContext(Device)->Existing,FALSE);
#endif
#else
    return STATUS_SUCCESS;
#endif
}

#if defined(OP8_NATIVE_QCOM2519)
static EVT_WDF_OBJECT_CONTEXT_CLEANUP Op8NativeCleanup;
static VOID Op8NativeCleanup(WDFOBJECT object)
{
#ifdef OP8_QCDX_PRIVATE
    Op8QcdxCleanup();
#endif
#ifdef OP8_GRAPHICS_DEFAULTS
    (void)InterlockedCompareExchangePointer(&g_Op8DefaultDevice,NULL,object);
#endif
#ifdef OP8_DESKTOP_BCM_LINK
    OP8_EXISTING_LINK *bcm=&Op8PepContext((WDFDEVICE)object)->BcmLink;
    if(bcm->allocation){ExFreePool(bcm->allocation);bcm->allocation=NULL;}
#endif
    OP8_EXISTING_LINK *link=&Op8PepContext((WDFDEVICE)object)->Existing;
    /* 2026-12-13: PnP has deactivated links at removal.
     * No state change here, just reclaim the enumeration string on removal. */
    if(link->allocation){ExFreePool(link->allocation);link->allocation=NULL;}
}
#endif
static NTSTATUS Op8EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDFDEVICE device;
    NTSTATUS st;
    UCHAR *out;
    ULONG got = 0;

    UNREFERENCED_PARAMETER(Driver);
#ifdef OP8_RAM_GPU
    if(RamGpuPdo(WdfFdoInitWdmGetPhysicalDevice(Init)))return RamGpuAdd(Init);
    if(!Op8NativePdo(WdfFdoInitWdmGetPhysicalDevice(Init)))return STATUS_NO_SUCH_DEVICE;
#endif
#if defined(OP8_BCL_PNP_PROBE) || defined(OP8_BCL_NATIVE_BUS)
    PDEVICE_OBJECT pdo=WdfFdoInitWdmGetPhysicalDevice(Init);
#ifdef OP8_BCL_NATIVE_BUS
    if(V5IdentityPdo(pdo))return SpmiNativeAdd(Init);
#else
    if(V5IdentityPdo(pdo))return SpmiProbeAdd(Init);
#endif
    if(!Op8NativePdo(pdo))return STATUS_NO_SUCH_DEVICE;
#endif
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = Op8EvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = Op8EvtReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);

    st=Op8TraceInit(Init);
    if(!NT_SUCCESS(st))return st;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes,OP8_PEP_CONTEXT);
#if defined(OP8_NATIVE_QCOM2519)
    attributes.EvtCleanupCallback=Op8NativeCleanup;
#endif
#if defined(OP8_NATIVE_QCOM2519) && defined(OP8_QCDX_PRIVATE)
    /* 2026-12-14: qcdx opens this name for
     * the ACD interface (qcpep EvtDeviceAdd names its device the same way). */
    if(Op8NativePdo(WdfFdoInitWdmGetPhysicalDevice(Init))){
        st=Op8QcdxNameDevice(Init);
        if(!NT_SUCCESS(st))return st;
    }
#endif
    st = WdfDeviceCreate(&Init, &attributes, &device);
    Op8Log(OP8EV_DEVICE_ADD, st, 0, 0);
    if (!NT_SUCCESS(st))
        return st;

    st = Op8AddResourceInterface(device);
    if (!NT_SUCCESS(st))
        return st;

    st = Op8AddBcmInterface(device);
    if (!NT_SUCCESS(st))
        return st;
#if defined(OP8_NATIVE_QCOM2519) && defined(OP8_QCDX_PRIVATE)
    /* 2026-12-14: ACD and LTVR. qcdx keeps
     * running without them (project notes §2), so never fail the PEP. */
    (void)Op8QcdxAdd(device);
#endif

    /* 2026-12-13: Only after both query tables
     * and trace callbacks exist. The vendor PEP class stays observation-only. */
#if !defined(OP8_NATIVE_QCOM2519) && !defined(OP8_ADMISSION_ONLY)
    st = Op8AddPrivateLink(device);
    if (!NT_SUCCESS(st))
        return st;
#endif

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
#if defined(OP8_POFX_HOLD_WORKER) || defined(OP8_POFX_KONA_WORKER)
    Op8InitIdleQueue();
#endif
#ifdef OP8_BOOT_RESERVATION
    StartupInit();
#endif
    Op8ReadFeatures(g_Driver);
    /* 12-11: test boots only (op8pep binds only to the RAM images' OP8P2519): pet the firmware's test watchdog when
     * it is on, so the boot lives long enough to be read (PEP_Wd.c). */
/* 2026-12-14: No physical watchdog in RAM-only PEP qualification. */
#if !defined(OP8_ADMISSION_ONLY) && !defined(OP8_NO_BOARD_WATCHDOG)
    Op8WdJoin(g_Driver);
#endif
    return STATUS_SUCCESS;
}
