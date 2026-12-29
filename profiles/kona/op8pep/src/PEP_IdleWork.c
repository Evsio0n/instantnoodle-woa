/* SPDX-License-Identifier: MIT */
/*
 * Component F-state changes.
 *
 * Eleven of GPU0's twelve components are only recorded; their changes are completed at once. GRAPHICS (component 1)
 * and the two SMMUs depend on power domains and clocks, so their changes go through the PoFx worker, one job per
 * device. When that is not possible (a job is still queued, or the driver is stopping) the change is completed at once
 * too. The firmware holds those resources, so the job switches nothing: it takes the diagnostic snapshots and tells
 * PoFx that the component is ready.
 */
#include "op8pep.h"
#include "Op8Fabric.h"
#include "Op8Island.h"
#include "Op8Handoff.h"

/* Records the state and completes it. This says nothing about the hardware. */
static BOOLEAN Op8CaptureIdle(OP8_OWNED *owner, PPEP_NOTIFY_COMPONENT_IDLE_STATE p)
{
    if (!owner || !p || owner->Components != Op8SlotCount(owner->Index) ||
        p->Component >= RTL_NUMBER_OF(owner->FState) || p->IdleState >= Op8IdleLimit(owner->Index, p->Component))
        return FALSE;
    if (!RecordDemand(owner, p->Component, p->IdleState))
        return FALSE;
    Op8IslandChanged();
    p->Completed = TRUE;
    return TRUE;
}

typedef struct {
    OP8_OWNED *owner;
    PEPHANDLE generation;
    ULONG component;
    ULONG64 demand;
    PEP_WORK_INFORMATION result;
} OP8_IDLE_JOB;

static OP8_IDLE_JOB g_Op8IdleJobs[OP8_OWN_DEVICES];
static KSPIN_LOCK g_Op8IdleLock;
OP8_WORK_STATS g_Op8WorkStats;
static ULONG g_Op8IdleOrder[OP8_OWN_DEVICES];
static ULONG g_Op8IdleBusy;

VOID Op8InitIdleQueue(VOID)
{
    KeInitializeSpinLock(&g_Op8IdleLock);
    g_Op8WorkStats.version = 1;
}

VOID Op8StopIdleQueue(VOID)
{
    KIRQL old;
    KeAcquireSpinLock(&g_Op8IdleLock, &old);
    g_Op8WorkStats.stopping = 1;
    KeReleaseSpinLock(&g_Op8IdleLock, old);
}

VOID Op8ReadIdleQueue(OP8_WORK_STATS *out)
{
    KIRQL old;
    KeAcquireSpinLock(&g_Op8IdleLock, &old);
    *out = g_Op8WorkStats;
    KeReleaseSpinLock(&g_Op8IdleLock, old);
}

BOOLEAN Op8HoldIdle(OP8_OWNED *o, PPEP_NOTIFY_COMPONENT_IDLE_STATE p)
{
    if (!o || !p || o->Index >= OP8_OWN_DEVICES || o->Components != Op8SlotCount(o->Index) ||
        p->Component >= o->Components || p->IdleState >= Op8IdleLimit(o->Index, p->Component) || p->DriverNotified > 1)
        return FALSE;
    /* An F0 can race the delayed clock
     * return. Reassert the parent before any synchronous completion.
     * This early path cannot acknowledge a D0 or a route restore. */
    if (!p->IdleState && !p->DriverNotified) Op8TcuEarlyDemand();
    if (p->Component != (o->Index ? 0u : 1u))
        return Op8CaptureIdle(o, p);
    /* F0 must be ready before the driver is told; a deeper state may release resources only after the driver was
     * told. The other of the two notifications needs no work. */
    if ((p->IdleState == 0) == (p->DriverNotified != FALSE)) {
        p->Completed = TRUE;
        return TRUE;
    }
    ULONG index = o->Index, bit = 1u << index;
    KIRQL old;
    KeAcquireSpinLock(&g_Op8IdleLock, &old);
    OP8_WORK_STATS *s = &g_Op8WorkStats;
    if (!RecordDemand(o, p->Component, p->IdleState)) {
        KeReleaseSpinLock(&g_Op8IdleLock, old);
        return FALSE;
    }
    if (!g_Op8Registered || g_Op8KernelMissing || !g_Op8Kernel.Plugin || !g_Op8Kernel.RequestWorker ||
        !o->KernelHandle || s->stopping || (g_Op8IdleBusy & bit) || s->depth >= OP8_OWN_DEVICES) {
        ++s->synchronous;
        p->Completed = TRUE;
        KeReleaseSpinLock(&g_Op8IdleLock, old);
        Op8IslandChanged();
        return TRUE;
    }
    OP8_OWNED *pin = Op8Own(p->DeviceHandle);
    if (!pin || pin != o) {
        if (pin)
            ReleaseOwner(pin);
        KeReleaseSpinLock(&g_Op8IdleLock, old);
        return FALSE;
    }
    OP8_IDLE_JOB *j = &g_Op8IdleJobs[index];
    j->owner = pin;
    j->generation = p->DeviceHandle;
    j->component = p->Component;
    j->demand = Op8DemandSnapshot();
    g_Op8IdleBusy |= bit;
    g_Op8IdleOrder[s->depth++] = index;
    if (s->depth > s->maximum)
        s->maximum = s->depth;
    ++s->queued;
    if (p->IdleState)
        ++s->down;
    else
        ++s->up;
    p->Completed = FALSE;
    KeReleaseSpinLock(&g_Op8IdleLock, old);
    g_Op8Kernel.RequestWorker(g_Op8Kernel.Plugin);
    return TRUE;
}

/* PEP_DPM_WORK: completes the oldest job. PoFx provides the structure and reads it after this returns, so the result
 * is copied into it. */
BOOLEAN Op8RunIdle(PPEP_WORK work)
{
    PPEP_WORK_INFORMATION destination = work->WorkInformation;
    work->NeedWork = FALSE;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !destination)
        return FALSE;
    KIRQL old;
    KeAcquireSpinLock(&g_Op8IdleLock, &old);
    OP8_WORK_STATS *s = &g_Op8WorkStats;
    if (!s->depth) {
        ++s->empty;
        KeReleaseSpinLock(&g_Op8IdleLock, old);
        return TRUE;
    }
    ULONG index = g_Op8IdleOrder[0];
    --s->depth;
    for (ULONG i = 0; i < s->depth; i++)
        g_Op8IdleOrder[i] = g_Op8IdleOrder[i + 1];
    ++s->running;
    OP8_IDLE_JOB *j = &g_Op8IdleJobs[index];
    BOOLEAN stopping = (BOOLEAN)s->stopping;
    KeReleaseSpinLock(&g_Op8IdleLock, old);

    Op8ThermalRecord thermal;
    OP8_POWER_REPORT report = { 0 };
    Op8PowerSnapshot(&thermal, &report);

    OP8_OWNED *pin = Op8Own(j->generation);
    if (pin && pin == j->owner && !stopping && (index == 0 || index == 2))
        Op8GccRun(j->demand, &report);
    if (pin && pin == j->owner && !stopping) {
        Op8MmuDemand();
        Op8HandoffRun();
        Op8IslandRun(j->demand);
    }
    if (pin)
        ReleaseOwner(pin);

    KeAcquireSpinLock(&g_Op8IdleLock, &old);
    /* The device may have been unregistered in the meantime; then there is nothing left to complete. */
    OP8_OWNED *live = Op8Own(j->generation);
    if (live && live == j->owner && live->KernelHandle) {
        if (report.demand != j->demand)
            ++s->superseded;
        s->veto = report.veto;
        s->observed |= 1u << index;
        if (report.veto)
            ++s->denied;
        RtlZeroMemory(&j->result, sizeof(j->result));
        j->result.WorkType = PepWorkCompleteIdleState;
        j->result.CompleteIdleState.DeviceHandle = live->KernelHandle;
        j->result.CompleteIdleState.Component = j->component;
        RtlCopyMemory(destination, &j->result, sizeof(*destination));
        work->NeedWork = TRUE;
        ++s->completed;
    } else
        ++s->retired;
    if (live)
        ReleaseOwner(live);
    ReleaseOwner(j->owner);
    j->owner = NULL;
    --s->running;
    g_Op8IdleBusy &= ~(1u << index);
    KeReleaseSpinLock(&g_Op8IdleLock, old);
    return TRUE;
}
