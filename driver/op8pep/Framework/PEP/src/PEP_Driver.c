/*
 * PEP_Driver.c — driver and PnP entry points (qcpep: DriverEntry, EvtDeviceAdd 0x20DD2C, EvtDevicePrepareHardware 0x214C18).
 *
 * qcpep order (from its decompiled start-up path):
 *   DeviceAdd:        PEPH, TSENS map, INTR + GLINK, then queue the STND work item
 *   PrepareHardware:  subsystem init, PPPM/PPRR + ARC/RSC/PDC, LDCV + CPU DCVS, registry resources,
 *                     set the STND hand-over event, then PoFxRegisterPluginEx
 * The STND work item runs in parallel and waits for that event; when STND was missing the event pointer was NULL
 * and PrepareHardware crashed (boot 913, 0x7E). Here everything runs in one thread, in order, so that race cannot
 * exist: DeviceAdd only evaluates PEPH; PrepareHardware reads features, then STND, then registers with PoFx.
 * Stage 1 does no platform init at all (no TSENS, GLINK, PPP, ARC, RSC, PDC, LDCV, DCVS).
 */
#include "../../../inc/op8pep.h"

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD Op8EvtDeviceAdd;
static EVT_WDF_DEVICE_PREPARE_HARDWARE Op8EvtPrepareHardware;

static WDFDRIVER g_Driver;

/* 12-11 run 10 (op8pep.h, OP8_SMMU_PROBES): the SMMU interface GUIDs come from the SMMUINTERFACEID entries of the GPU
 * and display client tables in the DSDT; qcsmmu registers one per instance (DeviceClasses on the daily system). */
OP8_SMMU_PROBES g_Op8Smmu;
static const GUID g_Op8SmmuGuid[2] = {
    { 0x36079ae4, 0x78e8, 0x452d, { 0xaf, 0x50, 0x0c, 0xff, 0x78, 0xb2, 0xf1, 0xca } },   /* MMU0 (apps SMMU) */
    { 0x9833c712, 0x3292, 0x4ffb, { 0xb0, 0xf4, 0x2b, 0xd2, 0x0e, 0x1f, 0x7f, 0x66 } },   /* MMU1 (GPU SMMU) */
};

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
                UNICODE_STRING name;
                PFILE_OBJECT file;
                PDEVICE_OBJECT dev;
                ULONG c;
                if (g_Op8Smmu.Link[k][0] == L'\0') {
                    for (c = 0; c + 1 < RTL_NUMBER_OF(g_Op8Smmu.Link[k]) && list[c] != L'\0'; ++c)
                        g_Op8Smmu.Link[k][c] = list[c];
                    g_Op8Smmu.Link[k][c] = L'\0';
                }
                RtlInitUnicodeString(&name, list);
                /* The same open qcdx's arrival work item does first (qcdx sub_140285988). */
                st = IoGetDeviceObjectPointer(&name, GENERIC_READ | GENERIC_WRITE, &file, &dev);
                p->OpenStatus[k] = st;
                if (NT_SUCCESS(st))
                    ObDereferenceObject(file);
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
    for (i = 0; i < 20 + 25; ++i) {
        t.QuadPart = (i < 20 ? -15LL : -60LL) * 10000000;
        KeDelayExecutionThread(KernelMode, FALSE, &t);
        Op8ProbeSmmu();                    /* 12-11 run 10 */
        Op8SaveStatus(g_Driver);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NTSTATUS Op8EvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    NTSTATUS st;
    UNREFERENCED_PARAMETER(Raw);
    UNREFERENCED_PARAMETER(Translated);

    Op8Log(OP8EV_PREPARE_HW, STATUS_SUCCESS, WdfCmResourceListGetCount(Translated), 0);

    /* qcpep may see PrepareHardware again after a stop/start; PoFx registration is once per boot. */
    if (InterlockedCompareExchange(&g_Op8Registered, 0, 0) != 0)
        return STATUS_SUCCESS;

    /* Stage 2: decide device ownership before PoFx can send the first PREPARE_DEVICE. */
    Op8ApplyAcpiGate(Device);

    if (g_Op8Features.EvaluateStnd) {
        st = Op8ReadStnd(Device);          /* read and remember only; no device is accepted in stage 1 */
        Op8Log(OP8EV_STND, st, g_Op8Stnd.Listed, g_Op8Stnd.Devices);
    }

    st = Op8RegisterPlugin();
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
    return STATUS_SUCCESS;
}

static NTSTATUS Op8EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDFDEVICE device;
    NTSTATUS st;
    UCHAR *out;
    ULONG got = 0;

    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = Op8EvtPrepareHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);

    st = WdfDeviceCreate(&Init, WDF_NO_OBJECT_ATTRIBUTES, &device);
    Op8Log(OP8EV_DEVICE_ADD, st, 0, 0);
    if (!NT_SUCCESS(st))
        return st;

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
    Op8ReadFeatures(g_Driver);
    /* 12-11: test boots only (op8pep binds only to the RAM images' OP8P2519): pet the firmware's test watchdog when
     * it is on, so the boot lives long enough to be read (PEP_Wd.c). */
    Op8WdJoin(g_Driver);
    return STATUS_SUCCESS;
}
