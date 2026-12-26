/* SPDX-License-Identifier: MIT */
/* No hardware access. Provide qcdx with the port-0 state and callbacks through
 * IRP_MN_QUERY_INTERFACE. The session outlives removal until the last release. */
#include "op8dpnative.h"

const GUID Op8DpNativeGuid = {0x86261f2e, 0xb53a, 0x4a26, {0x8f, 0x26, 0x32, 0x79, 0x00, 0x33, 0x1c, 0xf8}};
typedef NTSTATUS (*OP8_DP_NOTIFY)(PVOID, ULONG, ULONG);

typedef struct {
    INTERFACE Header;
    PVOID Reserved20[4];
    volatile LONG *State[4];
    OP8_DP_NOTIFY StateChanged, Attention;
    PVOID Reserved70[2];
} OP8_DP_V1;

C_ASSERT(sizeof(OP8_DP_V1) == 128);
C_ASSERT(FIELD_OFFSET(OP8_DP_V1, State) == 0x40);
C_ASSERT(FIELD_OFFSET(OP8_DP_V1, StateChanged) == 0x60);
C_ASSERT(FIELD_OFFSET(OP8_DP_V1, Attention) == 0x68);

typedef struct _OP8_DP_SESSION {
    KMUTEX Lock;
    PDEVICE_OBJECT Fdo;
    volatile LONG State;
    LONG References; /* Query grants one. Each additional Reference must be balanced. */
    BOOLEAN Stopped;
    PVOID Consumer;
    OP8_DP_NOTIFY StateChanged, Attention;
    LONG LastDelivered;
    ULONG Queries, StateCalls, IrqCalls;
    NTSTATUS LastStateStatus, LastIrqStatus;
} OP8_DP_SESSION;

static VOID Enter(OP8_DP_SESSION *s) { KeWaitForSingleObject(&s->Lock, Executive, KernelMode, FALSE, NULL); }

static VOID Leave(OP8_DP_SESSION *s) { KeReleaseMutex(&s->Lock, FALSE); }

static VOID Destroy(OP8_DP_SESSION *s)
{
    PDEVICE_OBJECT fdo = s->Fdo;
    ExFreePoolWithTag(s, 'pD8O');
    ObDereferenceObjectDeferDelete(fdo);
}

static VOID NativeReference(PVOID context)
{
    OP8_DP_SESSION *s = context;
    Enter(s);
    ++s->References;
    Leave(s);
}

static VOID NativeDereference(PVOID context)
{
    OP8_DP_SESSION *s = context;
    BOOLEAN destroy = FALSE;
    Enter(s);
    if (s->References > 0 && --s->References == 0) {
        s->Consumer = NULL;
        s->StateChanged = NULL;
        s->Attention = NULL;
        destroy = s->Stopped;
    }
    Leave(s);
    if (destroy)
        Destroy(s);
}

NTSTATUS Op8DpNativeInit(OP8_DP_NATIVE *n, PDEVICE_OBJECT fdo)
{
    if (!n || !fdo || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    if (n->Session)
        return STATUS_DEVICE_BUSY;
    OP8_DP_SESSION *s = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*s), 'pD8O');
    if (!s)
        return STATUS_INSUFFICIENT_RESOURCES;
    KeInitializeMutex(&s->Lock, 0);
    ObReferenceObject(fdo);
    s->Fdo = fdo;
    s->LastStateStatus = s->LastIrqStatus = STATUS_NOT_FOUND;
    n->Session = s;
    return STATUS_SUCCESS;
}

NTSTATUS Op8DpNativeQuery(OP8_DP_NATIVE *n, PIRP irp)
{
    if (!n || !irp || KeGetCurrentIrql() != PASSIVE_LEVEL || irp->RequestorMode != KernelMode)
        return STATUS_INVALID_DEVICE_REQUEST;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    if (sp->MajorFunction != IRP_MJ_PNP || sp->MinorFunction != IRP_MN_QUERY_INTERFACE)
        return STATUS_INVALID_DEVICE_REQUEST;
    const GUID *g = sp->Parameters.QueryInterface.InterfaceType;
    if (!g || !RtlEqualMemory(g, &Op8DpNativeGuid, sizeof(*g)))
        return STATUS_NOT_SUPPORTED;
    if (sp->Parameters.QueryInterface.Version != 1 || sp->Parameters.QueryInterface.Size != sizeof(OP8_DP_V1))
        return STATUS_NOT_SUPPORTED;
    OP8_DP_V1 *out = (OP8_DP_V1 *)sp->Parameters.QueryInterface.Interface;
    PVOID consumer = sp->Parameters.QueryInterface.InterfaceSpecificData;
    if (!out || !consumer || !out->StateChanged || !out->Attention)
        return STATUS_INVALID_PARAMETER;
    OP8_DP_SESSION *s = n->Session;
    if (!s)
        return STATUS_DELETE_PENDING;
    Enter(s);
    if (s->Stopped) {
        Leave(s);
        return STATUS_DELETE_PENDING;
    }
    if (s->References &&
        (s->Consumer != consumer || s->StateChanged != out->StateChanged || s->Attention != out->Attention)) {
        Leave(s);
        return STATUS_DEVICE_BUSY;
    }
    s->StateChanged = out->StateChanged;
    s->Attention = out->Attention;
    s->Consumer = consumer;
    ++s->Queries;
    ++s->References;
    /* QCDX replays live *State[0] itself immediately after Query returns.
     * Never invoke it from the PnP handler and never replay an old IRQ. */
    s->LastDelivered = s->State;
    RtlZeroMemory(out, sizeof(*out));
    out->Header.Size = sizeof(*out);
    out->Header.Version = 1;
    out->Header.Context = s;
    out->Header.InterfaceReference = NativeReference;
    out->Header.InterfaceDereference = NativeDereference;
    out->State[0] = &s->State;
    out->StateChanged = s->StateChanged;
    out->Attention = s->Attention;
    Leave(s);
    return STATUS_SUCCESS;
}

NTSTATUS Op8DpNativeReport(OP8_DP_NATIVE *n, BOOLEAN configured, ULONG ccPin, ULONG dpPin, BOOLEAN hpd, BOOLEAN irq)
{
    if (!n || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if ((configured && ((ccPin != 1 && ccPin != 2) || dpPin < 3 || dpPin > 5)) || (!configured && (hpd || irq)) ||
        (irq && !hpd))
        return STATUS_INVALID_PARAMETER;
    OP8_DP_SESSION *s = n->Session;
    if (!s)
        return STATUS_DELETE_PENDING;
    Enter(s);
    if (s->Stopped) {
        Leave(s);
        return STATUS_DELETE_PENDING;
    }
    LONG next = configured && hpd ? (LONG)(dpPin + (ccPin == 2 ? 6 : 0)) : 0;
    InterlockedExchange(&s->State, next);
    /* With no consumer, the next Query exposes this state through State[0]. */
    NTSTATUS status = STATUS_SUCCESS;
    ULONG queryGeneration = s->Queries;
    /* The report worker is passive. Serialize with the final interface dereference,
     * as on qcUSBc850; do not retain a pointer to a detached graphics consumer. */
    if (s->References && s->Consumer && next != s->LastDelivered) {
        ++s->StateCalls;
        status = s->StateChanged(s->Consumer, 0, (ULONG)next);
        s->LastStateStatus = status;
        if (NT_SUCCESS(status) && s->Queries == queryGeneration)
            s->LastDelivered = next;
    }
    if (NT_SUCCESS(status) && irq && next && s->Queries == queryGeneration && s->References && s->Consumer) {
        ++s->IrqCalls;
        status = s->Attention(s->Consumer, 0, 1);
        s->LastIrqStatus = status;
    }
    Leave(s);
    return status;
}

NTSTATUS Op8DpNativeSnapshot(OP8_DP_NATIVE *n, OP8_DP_NATIVE_STATS *st)
{
    if (!n || !n->Session || !st || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    OP8_DP_SESSION *s = n->Session;
    Enter(s);
    st->State = (ULONG)s->State;
    st->References = (ULONG)s->References;
    st->Queries = s->Queries;
    st->StateCalls = s->StateCalls;
    st->IrqCalls = s->IrqCalls;
    st->LastStateStatus = s->LastStateStatus;
    st->LastIrqStatus = s->LastIrqStatus;
    Leave(s);
    return STATUS_SUCCESS;
}

VOID Op8DpNativeStop(OP8_DP_NATIVE *n)
{
    if (!n || !n->Session)
        return;
    OP8_DP_SESSION *s = n->Session;
    Enter(s);
    n->Session = NULL;
    /* StopPort reports idle first. Retry here if the consumer still has a nonzero state. */
    InterlockedExchange(&s->State, 0);
    if (s->References && s->Consumer && s->LastDelivered != 0) {
        ++s->StateCalls;
        s->LastStateStatus = s->StateChanged(s->Consumer, 0, 0);
    }
    s->LastDelivered = 0;
    s->Stopped = TRUE;
    s->Consumer = NULL;
    s->StateChanged = NULL;
    s->Attention = NULL;
    BOOLEAN destroy = (s->References == 0);
    Leave(s);
    if (destroy)
        Destroy(s);
}
