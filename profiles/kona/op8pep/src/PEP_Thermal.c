/* SPDX-License-Identifier: MIT */
/*
 * Temperature as op8gov reports it, and the power report built from it.
 *
 * op8gov reads the sensors and publishes a packet (format in Op8Thermal.h) on a callback object. op8pep keeps the last
 * one. Both records are diagnostic.
 */
#include "op8pep.h"
#include "Op8Island.h"
#include "Op8Fabric.h"

static KSPIN_LOCK g_ThermalLock;
static Op8Thermal g_Thermal;
#ifdef OP8_VCM_RATE_V2
/* Updated and read under g_ThermalLock. */
#include "Op8VcmWindow.h"
static Op8VcmWindow vcmWindow;
#include "Op8VcmLive.h"
/* VCM tracks valid grants separately from
 * the historical alarm. Both samples are read under g_ThermalLock. */
static Op8VcmClearRun vcmClear;
/* The embedded owner alone may attest to
 * release of its own trip for a particular governor stamp. */
BOOLEAN Op8VcmOwnerReleased(ULONG64 stamp);
#endif
static volatile LONG g_ThermalAttached;
static PVOID g_ThermalSubscription;
static CALLBACK_FUNCTION Op8ThermalMessage;
/* A deliberate stop of the embedded
 * sampler creates a new timing epoch, not a fabricated TSENS read.
 * Existing faults survive. No sample is usable while the sampler sleeps. */
static BOOLEAN parked;
static ULONG64 freshAfter;
static ULONG64 resumedEpoch;
/* Do not measure a timer gap across an
 * accepted root idle. Keep fault latches, and require a fresh sample
 * before any resource may be released. Caller holds g_ThermalLock. */
static VOID ThermalWindow(VOID)
{
    ULONG64 epoch=Op8LpiCheckEpoch();
    if (epoch==resumedEpoch) return;
    resumedEpoch=epoch;
    ULONG prior=g_Thermal.latched;
    RtlZeroMemory(&g_Thermal,sizeof(g_Thermal));
    g_Thermal.latched=prior;
#ifdef OP8_VCM_RATE_V2
    Op8VcmReset(&vcmWindow);RtlZeroMemory(&vcmClear,sizeof(vcmClear));
#endif
}
VOID Op8ThermalPark(BOOLEAN on)
{
    if (InterlockedCompareExchange(&g_ThermalAttached,0,0)!=2) return;
    KIRQL irql;
    KeAcquireSpinLock(&g_ThermalLock,&irql);
    ThermalWindow();
    if (parked!=on) {
        ULONG64 now=KeQueryInterruptTime();
        if (on && g_Thermal.samples)
            g_Thermal.latched|=Op8AgeFault(now,g_Thermal.stamp,g_Thermal.period);
        ULONG latched=g_Thermal.latched;
        RtlZeroMemory(&g_Thermal,sizeof(g_Thermal));
        g_Thermal.latched=latched;
#ifdef OP8_VCM_RATE_V2
        Op8VcmReset(&vcmWindow);RtlZeroMemory(&vcmClear,sizeof(vcmClear));
#endif
        parked=on;freshAfter=now;
    }
    KeReleaseSpinLock(&g_ThermalLock,irql);
}

static VOID Op8ThermalMessage(PVOID context, PVOID stamp, PVOID packet)
{
    KIRQL irql;
    UNREFERENCED_PARAMETER(context);
    KeAcquireSpinLock(&g_ThermalLock, &irql);
    ThermalWindow();
    BOOLEAN current=!parked && (!freshAfter || (ULONG_PTR)stamp>freshAfter);
    if (current)
        Op8ReceiveThermal(&g_Thermal, KeQueryInterruptTime(), (ULONG_PTR)stamp, (ULONG_PTR)packet);
#ifdef OP8_VCM_RATE_V2
    if (current) Op8VcmObserveClear(&vcmClear,&g_Thermal);
    if (current) Op8VcmSampleOwned(&vcmWindow,&g_Thermal,
        Op8VcmOwnerReleased((ULONG64)(ULONG_PTR)stamp));
#endif
    LONG hottest=g_Thermal.deciC;
    BOOLEAN valid=!(g_Thermal.reasons&(Op8SensorLost|Op8BadFormat|Op8Late|Op8Stopped));
    KeReleaseSpinLock(&g_ThermalLock, irql);
    /* The external governor offers only the
     * all-sensor maximum. It can request a re-read, never supply _TMP. */
    if (current && !Op8EmbeddedRunning())
        Op8GpuThermalEdge(hottest,valid,FALSE);
}

VOID Op8StartThermal(VOID)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    PCALLBACK_OBJECT cb = NULL;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || InterlockedCompareExchange(&g_ThermalAttached, 1, 0) != 0)
        return;
    RtlInitUnicodeString(&name, OP8_THERMAL_NAME);
    KeInitializeSpinLock(&g_ThermalLock);
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE | OBJ_PERMANENT, NULL, NULL);
    if (!NT_SUCCESS(ExCreateCallback(&cb, &oa, TRUE, FALSE)))
        return;
    g_ThermalSubscription = ExRegisterCallback(cb, Op8ThermalMessage, NULL);
    ObDereferenceObject(cb);
    if (g_ThermalSubscription)
        InterlockedExchange(&g_ThermalAttached, 2);
}

/* A late packet is remembered until the next boot. */
/* Return separate VCM recovery data without
 * changing the public thermal record or any other client's veto. */
static ULONG ReadPhysicalInputs(Op8ThermalRecord *out,BOOLEAN video,ULONG *clearMs)
{
    ULONG coolReads=0;
    if(clearMs)*clearMs=0;
    KIRQL irql;
    RtlZeroMemory(out, sizeof(*out));
    out->version = 1;
#ifndef OP8_VCM_RATE_V2
    UNREFERENCED_PARAMETER(video);
#endif
    if (InterlockedCompareExchange(&g_ThermalAttached, 0, 0) == 2) {
        KeAcquireSpinLock(&g_ThermalLock, &irql);
        ThermalWindow();
        out->sensor = g_Thermal;
        out->demand = Op8DemandSnapshot();
        out->now = KeQueryInterruptTime();
#ifdef OP8_VCM_RATE_V2
        if (video) {
            if(clearMs)*clearMs=Op8VcmClearMs(&vcmClear,&out->sensor,out->now);
            out->veto=Op8VcmVeto(&vcmWindow,&out->sensor,out->now);
            coolReads=Op8VcmCoolReads(&vcmWindow,&out->sensor,out->now);
        }
        else
#endif
            out->veto = Op8ThermalVeto(&out->sensor, out->now);
        if (out->veto & Op8Late)
            g_Thermal.latched |= Op8Late;
        KeReleaseSpinLock(&g_ThermalLock, irql);
    } else {
        out->now = KeQueryInterruptTime();
        out->demand = Op8DemandSnapshot();
        out->veto = Op8NoSample;
    }
    return coolReads;
}

static ULONG ReadThermalInputs(Op8ThermalRecord *out,BOOLEAN video,ULONG *clearMs)
{
    ULONG coolReads=ReadPhysicalInputs(out,video,clearMs);
    if (!Op8DescribeDemand(out->demand).complete)
        out->veto |= Op8Incomplete;
    if (!g_Op8Registered || !g_Op8Features.AcceptDevices)
        out->veto |= Op8NotExclusive;
    return out->veto?0:coolReads;
}

/* What the current temperature, demand and registration would forbid. Diagnostic only: op8pep casts no resource vote,
 * so the report always carries "no backend" and "no budget", and nothing waits for it to become clear. */
VOID Op8PowerSnapshot(Op8ThermalRecord *thermal, OP8_POWER_REPORT *report)
{
    ULONG64 before = Op8SmmcState();
    ReadThermalInputs(thermal,FALSE,NULL);
    thermal->veto |= Op8NoBudget;
    if ((ULONG)InterlockedCompareExchange(&g_Op8GpuSchema, 0, 0) != OP8_GPU_SCHEMA_VALID)
        thermal->veto |= Op8Incomplete;
    report->registration = Op8SmmcState();
    BOOLEAN exclusive = g_Op8Registered && g_Op8Features.AcceptDevices;
    if (before != report->registration)
        thermal->veto |= Op8NotExclusive;
    report->demand = thermal->demand;
    report->stamp = thermal->sensor.stamp;
    report->version = 1;
    report->requested = report->required = Op8DescribeDemand(thermal->demand).clients;
    report->veto = Op8PowerVeto(thermal, report->registration, exclusive);
}

/* The owner validates a real union reservation independently. */
VOID Op8IslandThermal(Op8ThermalRecord *out)
{
    ReadThermalInputs(out,FALSE,NULL);
}

#ifdef OP8_VCM_RATE_V2
/* Same demand and registration requirements. */
ULONG Op8VcmThermal(Op8ThermalRecord *out,ULONG *clearMs)
{
    return ReadThermalInputs(out,TRUE,clearMs);
}
#endif
