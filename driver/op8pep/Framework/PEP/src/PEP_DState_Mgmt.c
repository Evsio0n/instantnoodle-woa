/*
 * PEP_DState_Mgmt.c — device power management notifications (qcpep DPM handler sub_14006C310, table 0x186BC0).
 *
 * qcpep accepts a device in PEP_DPM_REGISTER_DEVICE (its id-1 handler sub_14006C7C0) only when the device name is in
 * the list it built from PEP0.STND; then it drives the component F-states with clocks / footswitches / bus votes.
 * Stage 1 declines every device (AcceptDevices = 0): PoFx then runs those devices without a PEP, and nothing here
 * touches hardware. Every notification is counted so a KD session (dt op8pep!g_Op8Dpm) shows what Windows sends.
 * Runs at up to DISPATCH_LEVEL: interlocked counters only, no paged code, no allocation.
 *
 * Stage 2 (12-11): a null owner. Run 6's rundown showed qcpep owning exactly three devices —
 * \_SB.GPU0 (12 components), \_SB.MMU0 and \_SB.MMU1 — and run 7 (op8pep alone, declining all) ended in qcdx failing
 * its start and bugchecking 0xA in its teardown. So when op8pep is the only PEP (AcceptDevices = 1, which needs
 * PEP8.OP8A = 1 in the image, see PepExtra.asl) it accepts those three and answers every notification for them
 * at once, still without touching hardware: the GPU stays powered by the firmware's --gpu-power-hold / --gmu-hold
 * exactly as before, so "complete" is true for any F-state or D-state, and perf-state requests succeed without a
 * clock change. Power control requests (qcdx's private GUIDs) are logged and answered STATUS_NOT_SUPPORTED.
 * The device handles are the fixed slots g_Op8Own[] (no allocation); counters are per device and per notification.
 */
#include "../../../inc/op8pep.h"

OP8_DPM_STATS g_Op8Dpm;
OP8_OWNED g_Op8Own[OP8_OWN_DEVICES];

/* The devices qcpep owned in run 6 (PoFx rundown). The DeviceId PoFx passes is the ACPI path. */
static const WCHAR *const g_Op8OwnPath[OP8_OWN_DEVICES] = { L"\\_SB.GPU0", L"\\_SB.MMU0", L"\\_SB.MMU1" };
/* 12-11 run 9: not so. All 43 PREPAREs had 30..228-byte ids and none was accepted; GPU0's device instance id
 * ACPI\QCOM253A\0 is exactly 30 bytes, and one PREPARE had that length. So PoFx passes the instance id; both forms are
 * matched, and every id is also recorded (g_Op8Ids, Status_Ids) so the next run shows the real text. */
static const WCHAR *const g_Op8OwnInstance[OP8_OWN_DEVICES] = {
    L"ACPI\\QCOM253A\\0",
    L"ACPI\\VEN_QCOM&DEV_2509&SUBSYS_MTP08250&REV_0002\\0",
    L"ACPI\\VEN_QCOM&DEV_2509&SUBSYS_MTP08250&REV_0002\\1" };
OP8_IDS g_Op8Ids;

/* PASSIVE (PREPARE/REGISTER): keep the first OP8_IDS_MAX ids PoFx offers, truncated to OP8_IDS_CHARS - 1. */
static VOID Op8RecordId(PCUNICODE_STRING Id, ULONG Kind)
{
    LONG slot;
    ULONG n;
    if (!Id || !Id->Buffer || (Id->Length & 1) || Id->Length > Id->MaximumLength)
        return;
    slot = InterlockedIncrement(&g_Op8Ids.Count) - 1;
    if (slot >= OP8_IDS_MAX)
        return;
    n = min((ULONG)Id->Length / sizeof(WCHAR), OP8_IDS_CHARS - 1);
    g_Op8Ids.Entry[slot].Kind = Kind;
    g_Op8Ids.Entry[slot].Bytes = Id->Length;
    RtlCopyMemory(g_Op8Ids.Entry[slot].Text, Id->Buffer, n * sizeof(WCHAR));
    g_Op8Ids.Entry[slot].Text[n] = 0;
}

/* Exact, case-insensitive (ASCII) match without RtlEqualUnicodeString, so it is safe at any IRQL. */
static BOOLEAN Op8IdIs(PCUNICODE_STRING Id, const WCHAR *w)
{
    ULONG k, n = Id->Length / sizeof(WCHAR);
    for (k = 0; k < n && w[k]; ++k) {
        WCHAR a = Id->Buffer[k], b = w[k];
        if (a >= L'a' && a <= L'z') a -= 32;
        if (b >= L'a' && b <= L'z') b -= 32;
        if (a != b)
            return FALSE;
    }
    return k == n && w[k] == 0;
}

static LONG Op8OwnIndex(PCUNICODE_STRING Id)
{
    ULONG i;
    if (!Id || !Id->Buffer || (Id->Length & 1) || Id->Length > Id->MaximumLength)
        return -1;
    for (i = 0; i < OP8_OWN_DEVICES; ++i)
        if (Op8IdIs(Id, g_Op8OwnPath[i]) || Op8IdIs(Id, g_Op8OwnInstance[i]))
            return (LONG)i;
    return -1;
}

/* A handle PoFx passes back is ours only if it points at a registered slot. */
static OP8_OWNED *Op8Own(PEPHANDLE Handle)
{
    OP8_OWNED *o = (OP8_OWNED *)Handle;
    if (o < &g_Op8Own[0] || o >= &g_Op8Own[OP8_OWN_DEVICES] || o->Magic != OP8_OWN_MAGIC)
        return NULL;
    return o;
}

static VOID Op8Count(OP8_OWNED *o, ULONG Notification)
{
    if (o && Notification < RTL_NUMBER_OF(o->ByCode))
        InterlockedIncrement(&o->ByCode[Notification]);
}

/* Bugcheck-time power-on for qcdx's crash dump device (PoFxRegisterCrashdumpDevice). The GPU is never powered off by
 * this PEP, so there is nothing to do; HIGH_LEVEL, no locks. */
static BOOLEAN Op8CrashdumpPowerOn(PPEP_CRASHDUMP_INFORMATION Info)
{
    UNREFERENCED_PARAMETER(Info);
    return TRUE;
}

static BOOLEAN Op8OwnedNotification(OP8_OWNED *o, ULONG Notification, PVOID Data)
{
    Op8Count(o, Notification);
    switch (Notification) {
    case PEP_DPM_UNREGISTER_DEVICE:
        InterlockedExchange(&o->Registered, 0);
        Op8Log(OP8EV_DPM_UNREGISTER, STATUS_SUCCESS, o->Index, 0);
        return TRUE;
    case PEP_DPM_DEVICE_POWER_STATE: {
        PPEP_DEVICE_POWER_STATE p = (PPEP_DEVICE_POWER_STATE)Data;
        /* Complete is an input (pre-notification FALSE, then TRUE once the D-IRP is done); nothing to switch. */
        InterlockedExchange(&o->DState, (LONG)p->PowerState | (p->Complete ? 0x100 : 0) | (p->SystemTransition ? 0x200 : 0));
        return TRUE;
    }
    case PEP_DPM_NOTIFY_COMPONENT_IDLE_STATE: {
        PPEP_NOTIFY_COMPONENT_IDLE_STATE p = (PPEP_NOTIFY_COMPONENT_IDLE_STATE)Data;
        if (p->Component < RTL_NUMBER_OF(o->FState))
            InterlockedExchange(&o->FState[p->Component], (LONG)p->IdleState);
        p->Completed = TRUE;                   /* synchronous: no clock or footswitch to wait for */
        return TRUE;
    }
    case PEP_DPM_DEVICE_STARTED:
        return TRUE;
    case PEP_DPM_DEVICE_IDLE_CONSTRAINTS: {
        PPEP_DEVICE_PLATFORM_CONSTRAINTS p = (PPEP_DEVICE_PLATFORM_CONSTRAINTS)Data;
        ULONG i;
        /* No platform idle states are registered (no PPM), so this is normally empty; D0 = no constraint. */
        for (i = 0; p->MinimumDStates && i < p->PlatformStateCount; ++i)
            p->MinimumDStates[i] = PowerDeviceD0;
        return TRUE;
    }
    case PEP_DPM_COMPONENT_IDLE_CONSTRAINTS: {
        PPEP_COMPONENT_PLATFORM_CONSTRAINTS p = (PPEP_COMPONENT_PLATFORM_CONSTRAINTS)Data;
        ULONG i;
        for (i = 0; p->MinimumFStates && i < p->PlatformStateCount; ++i)
            p->MinimumFStates[i] = 0;
        return TRUE;
    }
    case PEP_DPM_REGISTER_COMPONENT_PERF_STATES: {
        PPEP_REGISTER_COMPONENT_PERF_STATES p = (PPEP_REGISTER_COMPONENT_PERF_STATES)Data;
        /* qcdx: PoFxRegisterComponentPerfStates(handle, component, 6 = QUERY_ON_F0 | QUERY_ON_ALL_IDLE_STATES, ...)
         * with its own sets (sub_140284490). Accept them as they are. */
        if (p->Component < RTL_NUMBER_OF(o->PerfSets))
            InterlockedExchange(&o->PerfSets[p->Component], p->PerfStateInfo ? (LONG)p->PerfStateInfo->SetCount : -1);
        Op8Log(OP8EV_DPM_PERF_REGISTER, STATUS_SUCCESS, ((ULONG64)o->Index << 32) | p->Component,
               ((ULONG64)p->Flags << 32) | (p->PerfStateInfo ? p->PerfStateInfo->SetCount : 0));
        return TRUE;
    }
    case PEP_DPM_REQUEST_COMPONENT_PERF_STATE: {
        PPEP_REQUEST_COMPONENT_PERF_STATE p = (PPEP_REQUEST_COMPONENT_PERF_STATE)Data;
        if (p->Component < RTL_NUMBER_OF(o->PerfLast) && p->PerfRequestsCount && p->PerfRequests)
            InterlockedExchange(&o->PerfLast[p->Component],
                                (LONG)((p->PerfRequests[0].Set << 16) | (p->PerfRequests[0].StateIndex & 0xFFFF)) | 0x40000000);
        p->Completed = TRUE;
        p->Succeeded = TRUE;
        return TRUE;
    }
    case PEP_DPM_QUERY_CURRENT_COMPONENT_PERF_STATE: {
        PPEP_QUERY_CURRENT_COMPONENT_PERF_STATE p = (PPEP_QUERY_CURRENT_COMPONENT_PERF_STATE)Data;
        LONG last;
        if (p->Component >= RTL_NUMBER_OF(o->PerfLast))
            return FALSE;
        last = InterlockedCompareExchange(&o->PerfLast[p->Component], 0, 0);
        if (!(last & 0x40000000) || (ULONG)((last >> 16) & 0x3FFF) != p->Set)
            return FALSE;                      /* nothing requested for that set yet: let PoFx keep its own value */
        p->StateIndex = (ULONG)(last & 0xFFFF);
        return TRUE;
    }
    case PEP_DPM_POWER_CONTROL_REQUEST: {
        PPEP_POWER_CONTROL_REQUEST p = (PPEP_POWER_CONTROL_REQUEST)Data;
        LONG slot = InterlockedIncrement(&o->PowerControls) - 1;
        if (slot < (LONG)RTL_NUMBER_OF(o->PowerControlGuid) && p->PowerControlCode)
            o->PowerControlGuid[slot] = *p->PowerControlCode;
        Op8Log(OP8EV_DPM_POWER_CONTROL, STATUS_NOT_SUPPORTED, ((ULONG64)o->Index << 32) |
               (p->PowerControlCode ? p->PowerControlCode->Data1 : 0), ((ULONG64)p->InBufferSize << 32) | (ULONG)p->OutBufferSize);
        p->BytesReturned = 0;
        p->Status = STATUS_NOT_SUPPORTED;
        return TRUE;
    }
    case PEP_DPM_REGISTER_CRASHDUMP_DEVICE: {
        PPEP_REGISTER_CRASHDUMP_DEVICE p = (PPEP_REGISTER_CRASHDUMP_DEVICE)Data;
        p->PowerOnDumpDeviceCallback = Op8CrashdumpPowerOn;
        Op8Log(OP8EV_DPM_CRASHDUMP, STATUS_SUCCESS, o->Index, 0);
        return TRUE;
    }
    default:
        /* QUERY_COMPONENT_PERF_* (the PEP defining perf sets), debugger, SoC subsystem: not ours. */
        InterlockedIncrement(&o->Unhandled);
        return FALSE;
    }
}

BOOLEAN Op8AcceptDeviceNotification(ULONG Notification, PVOID Data)
{
    if (Notification < RTL_NUMBER_OF(g_Op8Dpm.ByCode))
        InterlockedIncrement(&g_Op8Dpm.ByCode[Notification]);

    switch (Notification) {
    case PEP_DPM_PREPARE_DEVICE: {
        PPEP_PREPARE_DEVICE p = (PPEP_PREPARE_DEVICE)Data;
        LONG i = g_Op8Features.AcceptDevices ? Op8OwnIndex(p->DeviceId) : -1;
        InterlockedIncrement(&g_Op8Dpm.Prepare);
        Op8RecordId(p->DeviceId, 1 | (i >= 0 ? 0x100 : 0));
        p->DeviceAccepted = i >= 0;            /* stage 1 (AcceptDevices = 0): never own a device */
        if (i >= 0)
            InterlockedIncrement(&g_Op8Dpm.PrepareAccepted);
        Op8Log(OP8EV_DPM_PREPARE, STATUS_SUCCESS, p->DeviceId ? p->DeviceId->Length : 0, (ULONG64)(i + 1));
        return TRUE;
    }
    case PEP_DPM_ABANDON_DEVICE: {
        PPEP_ABANDON_DEVICE p = (PPEP_ABANDON_DEVICE)Data;
        LONG i = g_Op8Features.AcceptDevices ? Op8OwnIndex(p->DeviceId) : -1;
        if (i < 0) {
            InterlockedIncrement(&g_Op8Dpm.Other);
            return FALSE;
        }
        p->DeviceAccepted = TRUE;
        Op8Log(OP8EV_DPM_ABANDON, STATUS_SUCCESS, (ULONG64)i, 0);
        return TRUE;
    }
    case PEP_DPM_REGISTER_DEVICE: {
        PPEP_REGISTER_DEVICE_V2 r = (PPEP_REGISTER_DEVICE_V2)Data;
        LONG i = g_Op8Features.AcceptDevices ? Op8OwnIndex(r->DeviceId) : -1;
        InterlockedIncrement(&g_Op8Dpm.Register);
        Op8RecordId(r->DeviceId, 3 | (i >= 0 ? 0x100 : 0) | ((r->Register ? r->Register->ComponentCount : 0) << 16));
        r->DeviceAccepted = PepDeviceNotAccepted;
        r->DeviceHandle = NULL;
        if (i >= 0 && InterlockedCompareExchange(&g_Op8Own[i].Registered, 1, 0) == 0) {
            OP8_OWNED *o = &g_Op8Own[i];
            o->Index = (ULONG)i;
            o->KernelHandle = r->KernelHandle;
            o->Components = r->Register ? r->Register->ComponentCount : 0;
            o->Magic = OP8_OWN_MAGIC;
            InterlockedIncrement(&o->Registrations);
            r->DeviceAccepted = PepDeviceAccepted;
            r->DeviceHandle = (PEPHANDLE)o;
            InterlockedIncrement(&g_Op8Dpm.RegisterAccepted);
        }
        Op8Log(OP8EV_DPM_REGISTER, STATUS_SUCCESS, (ULONG64)r->KernelHandle,
               ((ULONG64)(i + 1) << 32) | (r->Register ? r->Register->ComponentCount : 0));
        return TRUE;
    }
    default: {
        /* The notifications below name a device by the PEPHANDLE we returned: first field, except the crash dump
         * registration (callback first, handle second). Anything else is not looked into. */
        OP8_OWNED *o = NULL;
        if (Data) {
            switch (Notification) {
            case PEP_DPM_UNREGISTER_DEVICE: case PEP_DPM_DEVICE_POWER_STATE: case PEP_DPM_POWER_CONTROL_REQUEST:
            case PEP_DPM_POWER_CONTROL_COMPLETE: case PEP_DPM_DEVICE_STARTED: case PEP_DPM_NOTIFY_COMPONENT_IDLE_STATE:
            case PEP_DPM_DEVICE_IDLE_CONSTRAINTS: case PEP_DPM_COMPONENT_IDLE_CONSTRAINTS:
            case PEP_DPM_QUERY_COMPONENT_PERF_CAPABILTIES: case PEP_DPM_QUERY_COMPONENT_PERF_SET:
            case PEP_DPM_QUERY_COMPONENT_PERF_SET_NAME: case PEP_DPM_QUERY_COMPONENT_PERF_STATES:
            case PEP_DPM_REGISTER_COMPONENT_PERF_STATES: case PEP_DPM_REQUEST_COMPONENT_PERF_STATE:
            case PEP_DPM_QUERY_CURRENT_COMPONENT_PERF_STATE: case PEP_DPM_QUERY_DEBUGGER_TRANSITION_REQUIREMENTS:
                o = Op8Own(*(PEPHANDLE *)Data);
                break;
            case PEP_DPM_REGISTER_CRASHDUMP_DEVICE:
                o = Op8Own(((PPEP_REGISTER_CRASHDUMP_DEVICE)Data)->DeviceHandle);
                break;
            default:
                break;
            }
        }
        if (o)
            return Op8OwnedNotification(o, Notification, Data);
        /* Not handled: PoFx treats FALSE as "this PEP does not implement the notification". */
        InterlockedIncrement(&g_Op8Dpm.Other);
        return FALSE;
    }
    }
}
