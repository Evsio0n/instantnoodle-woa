/* SPDX-License-Identifier: MIT */
/*
 * Device power management (DPM) notifications.
 *
 * op8pep accepts \_SB.GPU0 (12 components), \_SB.MMU0, \_SB.MMU1 and, through PEP_CpuPpm.c, the eight processors. The
 * firmware keeps the power domains and clocks of the first three on, so F-state and D-state changes are recorded and
 * completed but switch nothing. Performance state requests are recorded too; they are reported as applied only in the
 * one case that needs no hardware change (PEP_Perf.c).
 *
 * PREPARE, REGISTER and worker notifications arrive at PASSIVE_LEVEL. The others can arrive at DISPATCH_LEVEL, and the
 * crash dump registration higher still, so they use interlocked operations and spin locks only.
 */
#include "op8pep.h"
#include "Op8Fabric.h"
#include "Op8UfsDpm.h"
#include "Op8Mdss.h"

OP8_DPM_STATS g_Op8Dpm;

/* The number of components and idle states must be the known ones. The count is checked before the array is read. */
static BOOLEAN Op8ValidTopology(ULONG index, const PEP_DEVICE_REGISTER_V2 *reg)
{
    ULONG i, count = Op8SlotCount(index);
    if (!count || !reg || reg->ComponentCount != count)
        return FALSE;
    for (i = 0; i < count; ++i) {
        const PEP_COMPONENT_V2 *c = reg->Components[i];
        if (!c || c->IdleStateCount != Op8IdleLimit(index, i) || !c->IdleStates)
            return FALSE;
    }
    return TRUE;
}

/* PoFx passes the ACPI path for some notifications and the device instance id for others; both are matched. */
static const WCHAR *const g_Op8OwnPath[OP8_OWN_DEVICES] = { L"\\_SB.GPU0", L"\\_SB.MMU0", L"\\_SB.MMU1" };

static const WCHAR *const g_Op8OwnInstance[OP8_OWN_DEVICES] = {
    L"ACPI\\QCOM253A\\0", L"ACPI\\VEN_QCOM&DEV_2509&SUBSYS_MTP08250&REV_0002\\0",
    L"ACPI\\VEN_QCOM&DEV_2509&SUBSYS_MTP08250&REV_0002\\1"
};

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
        if (a >= L'a' && a <= L'z')
            a -= 32;
        if (b >= L'a' && b <= L'z')
            b -= 32;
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

static VOID Op8Count(OP8_OWNED *o, ULONG Notification)
{
    if (o && Notification < RTL_NUMBER_OF(o->ByCode))
        InterlockedIncrement(&o->ByCode[Notification]);
}

/* Bugcheck-time power-on for qcdx's crash dump device (PoFxRegisterCrashdumpDevice). The GPU is never powered off by
 * this PEP, so there is nothing to do; HIGH_LEVEL, no locks. */
static BOOLEAN Op8CrashdumpPowerOn(PPEP_CRASHDUMP_INFORMATION Info)
{
    /* The legacy statement above
     * applies only to firmware holds. HIGH_LEVEL cannot call into
     * the passive rail/clock path or wait for a D0 completion. */
    UNREFERENCED_PARAMETER(Info);
    return !Op8GivesClocksUp();
}

static BOOLEAN Op8OwnedNotification(OP8_OWNED *o, ULONG Notification, PVOID Data)
{
    Op8Count(o, Notification);
    switch (Notification) {
    case PEP_DPM_UNREGISTER_DEVICE:
        /* The demand goes first, so nobody reads it for a device that is no longer registered. */
        if (!o->Index) Op8MdssPowerEdge(PowerDeviceUnspecified,TRUE,FALSE);
        SetDemandOwner(o->Index, FALSE);
        (void)Op8MmuPower(o->Index,PowerDeviceD0,FALSE,FALSE);
        CloseOwner(o);
        Op8Log(OP8EV_DPM_UNREGISTER, STATUS_SUCCESS, o->Index, 0);
        return TRUE;
    case PEP_DPM_DEVICE_POWER_STATE: {
        PPEP_DEVICE_POWER_STATE p = (PPEP_DEVICE_POWER_STATE)Data;
        /* Complete is an input (pre-notification FALSE, then TRUE once the D-IRP is done); nothing to switch. */
        /* Mark the PoFx edge only. Hardware
         * waits for the lower GPU stack after QCDX returns its power IRP. */
        if (!o->Index) Op8MdssPowerEdge(p->PowerState,p->Complete,p->SystemTransition);
        if (!Op8MmuPower(o->Index,p->PowerState,p->Complete,p->SystemTransition))
            InterlockedIncrement(&o->Unhandled);
        InterlockedExchange(&o->DState,
                            (LONG)p->PowerState | (p->Complete ? 0x100 : 0) | (p->SystemTransition ? 0x200 : 0));
        return TRUE;
    }
    case PEP_DPM_NOTIFY_COMPONENT_IDLE_STATE: {
        PPEP_NOTIFY_COMPONENT_IDLE_STATE p = (PPEP_NOTIFY_COMPONENT_IDLE_STATE)Data;

        if (Op8HoldIdle(o, p))
            return TRUE;
        InterlockedIncrement(&o->Unhandled);
        return FALSE;
    }
    case PEP_DPM_DEVICE_STARTED:
        return TRUE;
    case PEP_DPM_DEVICE_IDLE_CONSTRAINTS: {
        PPEP_DEVICE_PLATFORM_CONSTRAINTS p = (PPEP_DEVICE_PLATFORM_CONSTRAINTS)Data;
        ULONG i;
        if (p->PlatformStateCount && !p->MinimumDStates)
            return FALSE;
        /* op8pep registers no platform idle states, so the list is normally empty. D0 = no constraint. */
        for (i = 0; p->MinimumDStates && i < p->PlatformStateCount; ++i)
            p->MinimumDStates[i] = PowerDeviceD0;
        return TRUE;
    }
    case PEP_DPM_COMPONENT_IDLE_CONSTRAINTS: {
        PPEP_COMPONENT_PLATFORM_CONSTRAINTS p = (PPEP_COMPONENT_PLATFORM_CONSTRAINTS)Data;
        ULONG i;
        if (p->Component >= o->Components || (p->PlatformStateCount && !p->MinimumFStates))
            return FALSE;
        for (i = 0; p->MinimumFStates && i < p->PlatformStateCount; ++i)
            p->MinimumFStates[i] = 0;
        return TRUE;
    }
    /* qcdx defines the sets; RegisterPerf checks them. */
    case PEP_DPM_REGISTER_COMPONENT_PERF_STATES: {
        PPEP_REGISTER_COMPONENT_PERF_STATES p = (PPEP_REGISTER_COMPONENT_PERF_STATES)Data;

        BOOLEAN valid = RegisterPerf(o, p);
        Op8Log(OP8EV_DPM_PERF_REGISTER, valid ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER,
               ((ULONG64)o->Index << 32) | p->Component,
               ((ULONG64)p->Flags << 32) | (p->PerfStateInfo ? p->PerfStateInfo->SetCount : 0));
        return valid;
    }
    case PEP_DPM_REQUEST_COMPONENT_PERF_STATE: {
        PPEP_REQUEST_COMPONENT_PERF_STATE p = (PPEP_REQUEST_COMPONENT_PERF_STATE)Data;

        BOOLEAN empty = FALSE;
        NTSTATUS status = CapturePerf(o, p, &empty);
        p->Succeeded = NT_SUCCESS(status) && empty;
        p->Completed = TRUE;
        if (status==STATUS_SUCCESS && !empty && Op8MdssQueue(o,p)) return TRUE;
        if (!NT_SUCCESS(status))
            InterlockedIncrement(&o->Unhandled);
        return TRUE;
    }
    /* Must be answered: FALSE is a bugcheck (0xA0). */
    case PEP_DPM_QUERY_CURRENT_COMPONENT_PERF_STATE:
        return Op8QueryCurrentPerf(o, (PPEP_QUERY_CURRENT_COMPONENT_PERF_STATE)Data);
    case PEP_DPM_POWER_CONTROL_REQUEST: {
        PPEP_POWER_CONTROL_REQUEST p = (PPEP_POWER_CONTROL_REQUEST)Data;
        LONG slot = InterlockedIncrement(&o->PowerControls) - 1;
        if (slot < (LONG)RTL_NUMBER_OF(o->PowerControlGuid) && p->PowerControlCode)
            o->PowerControlGuid[slot] = *p->PowerControlCode;
        if (Op8ExtIsRequest(p->PowerControlCode)) {
            Op8ExtSource(o, p);
            return TRUE;
        }
        Op8Log(OP8EV_DPM_POWER_CONTROL, STATUS_NOT_SUPPORTED,
               ((ULONG64)o->Index << 32) | (p->PowerControlCode ? p->PowerControlCode->Data1 : 0),
               ((ULONG64)p->InBufferSize << 32) | (ULONG)p->OutBufferSize);
        p->BytesReturned = 0;
        p->Status = STATUS_NOT_SUPPORTED;
        return TRUE;
    }
    case PEP_DPM_REGISTER_CRASHDUMP_DEVICE: {
        PPEP_REGISTER_CRASHDUMP_DEVICE p = (PPEP_REGISTER_CRASHDUMP_DEVICE)Data;
        if (Op8GivesClocksUp()) {
            /* Do not claim emergency
             * power-on while the normal path can remove the clock. */
            p->PowerOnDumpDeviceCallback=NULL;
            InterlockedIncrement(&o->Unhandled);
            return FALSE;
        }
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

    if (!Data)
        return FALSE;

    /* Processor work comes first, one item per notification. Ask again while more processors wait, or when processor
     * work took the turn of a queued idle job. */
    if (Notification == PEP_DPM_WORK) {
        BOOLEAN more, mine = Op8CpuPpmWork((PPEP_WORK)Data, &more);
        if ((more || (mine && (*(volatile ULONG *)&g_Op8WorkStats.depth || Op8MdssPending()))) && g_Op8Kernel.Plugin &&
            g_Op8Kernel.RequestWorker)
            g_Op8Kernel.RequestWorker(g_Op8Kernel.Plugin);
        if (mine)
            return TRUE;
    }
    if (Notification == PEP_DPM_WORK) {
        if (Op8MdssWorker((PPEP_WORK)Data)) return TRUE;
        return Op8RunIdle((PPEP_WORK)Data);
    }

    {
        BOOLEAN cpuResult,storageResult;
        if (Op8UfsDpm(Notification,Data,&storageResult)) return storageResult;
        if (Op8CpuPpmDpm(Notification, Data, &cpuResult))
            return cpuResult;
    }
    switch (Notification) {
    case PEP_DPM_PREPARE_DEVICE: {
        PPEP_PREPARE_DEVICE p = (PPEP_PREPARE_DEVICE)Data;
        LONG i = g_Op8Features.AcceptDevices ? Op8OwnIndex(p->DeviceId) : -1;
        InterlockedIncrement(&g_Op8Dpm.Prepare);
        Op8RecordId(p->DeviceId, 1 | (i >= 0 ? 0x100 : 0));
        p->DeviceAccepted = i >= 0;
        if (i >= 0)
            InterlockedIncrement(&g_Op8Dpm.PrepareAccepted);
        Op8Log(OP8EV_DPM_PREPARE, STATUS_SUCCESS, p->DeviceId ? p->DeviceId->Length : 0, (ULONG64)(i + 1));

        /* PoFx starts the GPU driver after this returns, so its clocks must be running now. */
        if (i == 0) {
            Op8GmuPrepare();
            Op8RotPrepare();
        }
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
        PEPHANDLE handle = NULL;
        InterlockedIncrement(&g_Op8Dpm.Register);
        Op8RecordId(r->DeviceId, 3 | (i >= 0 ? 0x100 : 0) | ((r->Register ? r->Register->ComponentCount : 0) << 16));
        r->DeviceAccepted = PepDeviceNotAccepted;
        r->DeviceHandle = NULL;
        if (i >= 0 && Op8ValidTopology((ULONG)i, r->Register) &&
            r->Register->ComponentCount <= RTL_NUMBER_OF(g_Perf[0]))
            handle = ReserveOwner((ULONG)i);
        if (handle) {
            OP8_OWNED *o = &g_Op8Own[i];
            RtlZeroMemory(g_Perf[i], sizeof(g_Perf[i]));
            if (!i) {
                RtlZeroMemory(g_DisplaySlot, sizeof(g_DisplaySlot));
                RtlZeroMemory((PVOID)g_DisplayRequest, sizeof(g_DisplayRequest));
            }
            RtlZeroMemory((PVOID)o->FState, sizeof(o->FState));
            o->DState = 0;
            RtlZeroMemory((PVOID)o->PerfSets, sizeof(o->PerfSets));
            RtlZeroMemory((PVOID)o->PerfLast, sizeof(o->PerfLast));
            o->Index = (ULONG)i;
            o->KernelHandle = r->KernelHandle;
            o->Components = r->Register ? r->Register->ComponentCount : 0;
            o->Magic = OP8_OWN_MAGIC;
            InterlockedIncrement(&o->Registrations);
            SetDemandOwner(o->Index, TRUE);
            PublishOwner(o, handle);
            r->DeviceAccepted = PepDeviceAccepted;
            r->DeviceHandle = handle;
            InterlockedIncrement(&g_Op8Dpm.RegisterAccepted);
        }
        Op8Log(OP8EV_DPM_REGISTER, i < 0 || handle ? STATUS_SUCCESS : STATUS_INVALID_DEVICE_STATE,
               (ULONG64)r->KernelHandle, ((ULONG64)(i + 1) << 32) | (r->Register ? r->Register->ComponentCount : 0));
        return TRUE;
    }
    default: {
        /* The notifications below name a device by the PEPHANDLE we returned: first field, except the crash dump
         * registration (callback first, handle second). Anything else is not looked into. */
        OP8_OWNED *o = NULL;
        if (Data) {
            switch (Notification) {
            case PEP_DPM_UNREGISTER_DEVICE:
            case PEP_DPM_DEVICE_POWER_STATE:
            case PEP_DPM_POWER_CONTROL_REQUEST:
            case PEP_DPM_POWER_CONTROL_COMPLETE:
            case PEP_DPM_DEVICE_STARTED:
            case PEP_DPM_NOTIFY_COMPONENT_IDLE_STATE:
            case PEP_DPM_DEVICE_IDLE_CONSTRAINTS:
            case PEP_DPM_COMPONENT_IDLE_CONSTRAINTS:
            case PEP_DPM_QUERY_COMPONENT_PERF_CAPABILTIES:
            case PEP_DPM_QUERY_COMPONENT_PERF_SET:
            case PEP_DPM_QUERY_COMPONENT_PERF_SET_NAME:
            case PEP_DPM_QUERY_COMPONENT_PERF_STATES:
            case PEP_DPM_REGISTER_COMPONENT_PERF_STATES:
            case PEP_DPM_REQUEST_COMPONENT_PERF_STATE:
            case PEP_DPM_QUERY_CURRENT_COMPONENT_PERF_STATE:
            case PEP_DPM_QUERY_DEBUGGER_TRANSITION_REQUIREMENTS:
                o = Op8Own(*(PEPHANDLE *)Data);
                break;
            case PEP_DPM_REGISTER_CRASHDUMP_DEVICE:
                o = Op8Own(((PPEP_REGISTER_CRASHDUMP_DEVICE)Data)->DeviceHandle);
                break;
            default:
                break;
            }
        }
        if (o) {
            BOOLEAN handled = Op8OwnedNotification(o, Notification, Data);
            ReleaseOwner(o);
            return handled;
        }
        /* Not handled: PoFx treats FALSE as "this PEP does not implement the notification". */
        InterlockedIncrement(&g_Op8Dpm.Other);
        return FALSE;
    }
    }
}
