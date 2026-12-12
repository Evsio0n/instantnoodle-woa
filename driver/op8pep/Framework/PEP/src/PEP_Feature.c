/*
 * PEP_Feature.c — Parameters registry (qcpep: sub_1400DD970(feature id, ...), 116 parameters).
 * op8pep keeps its own, much shorter list under
 * HKLM\SYSTEM\CurrentControlSet\Services\op8pep\Parameters:
 *   AcceptDevices  DWORD  0 (default) = decline every device; later stages accept STND devices
 *                  (stage 1 value; the INF writes 0 and stage 2 no longer reads it)
 *   OwnDevices     DWORD  stage 2 (12-11): 1 (default, value absent) = allowed; op8pep owns GPU0/MMU0/MMU1 only if also
 *                  PEP8.OP8A = 1; 0 = never (a way to fall back to stage 1 without a new image)
 *   EvaluateStnd   DWORD  1 (default) = read PEP0.STND and its methods (read only)
 * Status values the driver writes back (its own key only, read by the phone scripts):
 *   Status_Registered, Status_StndListed, Status_StndEvaluated, Status_StndDevices, Status_DpmPrepare,
 *   Status_DpmRegister, Status_DpmOther, Status_Stnd (REG_BINARY, OP8_STND), Status_Log (REG_BINARY, OP8LOG)
 *   stage 2: Status_AcceptDevices, Status_DpmPrepareAccepted, Status_DpmRegisterAccepted, Status_Own (REG_BINARY,
 *   OP8_OWNED[OP8_OWN_DEVICES]), Status_Ids (REG_BINARY, OP8_IDS)
 *   run 10: Status_SmmuProbe (REG_BINARY, OP8_SMMU_PROBES: MMU0/MMU1 interface list and open, as qcdx does it)
 */
#include "../../../inc/op8pep.h"

OP8PEP_FEATURES g_Op8Features = { 0, 1 };
static ULONG g_Op8AcceptRegistry = 1;   /* stage 2: registry permission; the ACPI gate decides (Op8ApplyAcpiGate) */

static ULONG ReadDword(WDFKEY Key, PCWSTR Name, ULONG Default)
{
    UNICODE_STRING n;
    ULONG v = Default;
    RtlInitUnicodeString(&n, Name);
    if (!NT_SUCCESS(WdfRegistryQueryULong(Key, &n, &v)))
        v = Default;
    return v;
}

VOID Op8ReadFeatures(WDFDRIVER Driver)
{
    WDFKEY key;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    g_Op8AcceptRegistry = ReadDword(key, L"OwnDevices", 1);
    g_Op8Features.EvaluateStnd = ReadDword(key, L"EvaluateStnd", 1);
    WdfRegistryClose(key);
    /* Stage 1 has no device handling: force decline whatever the registry says. */
    /* Stage 2: still 0 here; Op8ApplyAcpiGate (PrepareHardware, before the PoFx registration) raises it to 1 only when
     * the registry allows it and PEP8.OP8A = 1 (images that hide PEP0, so qcpep is not running). */
    g_Op8Features.AcceptDevices = 0;
    Op8Log(OP8EV_FEATURE, STATUS_SUCCESS, g_Op8AcceptRegistry, g_Op8Features.EvaluateStnd);
}

/* Stage 2 gate. PEP8.OP8A is Zero in PepExtra.asl and One only in images built with --pep-hid (PEP0 hidden); a missing
 * object (an older image) or any evaluation error keeps AcceptDevices at 0, i.e. stage 1 behaviour. */
VOID Op8ApplyAcpiGate(WDFDEVICE Device)
{
    UCHAR *out;
    ULONG got = 0, count = 0;
    ULONG64 op8a = ~0ULL;
    OP8_ARGS it;
    const ACPI_METHOD_ARGUMENT UNALIGNED *a;
    NTSTATUS st;

    out = ExAllocatePool2(POOL_FLAG_NON_PAGED, 256, OP8PEP_TAG);
    if (!out) {
        Op8Log(OP8EV_GATE, STATUS_INSUFFICIENT_RESOURCES, op8a, g_Op8AcceptRegistry);
        return;
    }
    st = Op8AcpiEvaluate(Device, 'A8PO', out, 256, &got);       /* "OP8A" */
    if (NT_SUCCESS(st))
        st = Op8ArgsBegin(out, got, &it, &count);
    if (NT_SUCCESS(st)) {
        a = Op8ArgsNext(&it);
        if (a && a->Type == ACPI_METHOD_ARGUMENT_INTEGER && a->DataLength >= sizeof(ULONG))
            op8a = a->Argument;
        else
            st = STATUS_OBJECT_TYPE_MISMATCH;
    }
    ExFreePoolWithTag(out, OP8PEP_TAG);
    g_Op8Features.AcceptDevices = (NT_SUCCESS(st) && op8a == 1 && g_Op8AcceptRegistry) ? 1 : 0;
    Op8Log(OP8EV_GATE, st, op8a, g_Op8AcceptRegistry);
}

static VOID PutDword(WDFKEY Key, PCWSTR Name, ULONG Value)
{
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, Name);
    (VOID)WdfRegistryAssignULong(Key, &n, Value);
}

static VOID PutBinary(WDFKEY Key, PCWSTR Name, const VOID *Data, ULONG Bytes)
{
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, Name);
    (VOID)WdfRegistryAssignValue(Key, &n, REG_BINARY, Bytes, (PVOID)Data);
}

VOID Op8SaveStatus(WDFDRIVER Driver)
{
    WDFKEY key;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    PutDword(key, L"Status_Registered", (ULONG)g_Op8Registered);
    PutDword(key, L"Status_StndListed", g_Op8Stnd.Listed);
    PutDword(key, L"Status_StndEvaluated", g_Op8Stnd.Evaluated);
    PutDword(key, L"Status_StndDevices", g_Op8Stnd.Devices);
    PutDword(key, L"Status_DpmPrepare", (ULONG)g_Op8Dpm.Prepare);
    PutDword(key, L"Status_DpmRegister", (ULONG)g_Op8Dpm.Register);
    PutDword(key, L"Status_DpmOther", (ULONG)g_Op8Dpm.Other);
    PutDword(key, L"Status_AcceptDevices", g_Op8Features.AcceptDevices);
    PutDword(key, L"Status_DpmPrepareAccepted", (ULONG)g_Op8Dpm.PrepareAccepted);
    PutDword(key, L"Status_DpmRegisterAccepted", (ULONG)g_Op8Dpm.RegisterAccepted);
    PutBinary(key, L"Status_Own", (const VOID *)g_Op8Own, sizeof(g_Op8Own));
    PutBinary(key, L"Status_Ids", (const VOID *)&g_Op8Ids, sizeof(g_Op8Ids));
    PutBinary(key, L"Status_SmmuProbe", (const VOID *)&g_Op8Smmu, sizeof(g_Op8Smmu));   /* 12-11 run 10 */
    PutBinary(key, L"Status_Stnd", &g_Op8Stnd, sizeof(g_Op8Stnd));
    PutBinary(key, L"Status_DpmByCode", (const VOID *)g_Op8Dpm.ByCode, sizeof(g_Op8Dpm.ByCode));
    PutBinary(key, L"Status_Log", &g_Op8Log, sizeof(g_Op8Log));
    WdfRegistryClose(key);
    Op8Log(OP8EV_STATUS_SAVED, STATUS_SUCCESS, 0, 0);
}
