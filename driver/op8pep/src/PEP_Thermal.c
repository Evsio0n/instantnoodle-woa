/* SPDX-License-Identifier: MIT */
/*
 * Temperature as op8gov reports it, and the power report built from it.
 *
 * op8gov reads the sensors and publishes a packet (format in Op8Thermal.h) on a callback object. op8pep keeps the last
 * one. Both records are diagnostic.
 */
#include "op8pep.h"
#include "PEP_Feature.h"
#include "Acpi_DeviceData.h"
#include "PEP_Main.h"
#include "PEP_Owner.h"
#include "PEP_ResourceInterface.h"
#include "PEP_Thermal.h"

static KSPIN_LOCK g_ThermalLock;
static Op8Thermal g_Thermal;
static volatile LONG g_ThermalAttached;
static PVOID g_ThermalSubscription;
static CALLBACK_FUNCTION Op8ThermalMessage;

static VOID Op8ThermalMessage(PVOID context, PVOID stamp, PVOID packet)
{
    KIRQL irql;
    UNREFERENCED_PARAMETER(context);
    KeAcquireSpinLock(&g_ThermalLock, &irql);
    Op8ReceiveThermal(&g_Thermal, KeQueryInterruptTime(), (ULONG_PTR)stamp, (ULONG_PTR)packet);
    KeReleaseSpinLock(&g_ThermalLock, irql);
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
static VOID ReadPhysicalInputs(Op8ThermalRecord *out)
{
    KIRQL irql;
    RtlZeroMemory(out, sizeof(*out));
    out->version = 1;
    if (InterlockedCompareExchange(&g_ThermalAttached, 0, 0) == 2) {
        KeAcquireSpinLock(&g_ThermalLock, &irql);
        out->sensor = g_Thermal;
        out->demand = Op8DemandSnapshot();
        out->now = KeQueryInterruptTime();
        out->veto = Op8ThermalVeto(&out->sensor, out->now);
        if (out->veto & Op8Late)
            g_Thermal.latched |= Op8Late;
        KeReleaseSpinLock(&g_ThermalLock, irql);
    } else {
        out->now = KeQueryInterruptTime();
        out->demand = Op8DemandSnapshot();
        out->veto = Op8NoSample;
    }
}

static VOID ReadThermalInputs(Op8ThermalRecord *out)
{
    ReadPhysicalInputs(out);
    if (!Op8DescribeDemand(out->demand).complete)
        out->veto |= Op8Incomplete;
    if (!g_Op8Registered || !g_Op8Features.AcceptDevices)
        out->veto |= Op8NotExclusive;
}

/* What the current temperature, demand and registration would forbid. Diagnostic only: op8pep casts no resource vote,
 * so the report always carries "no backend" and "no budget", and nothing waits for it to become clear. */
VOID Op8PowerSnapshot(Op8ThermalRecord *thermal, OP8_POWER_REPORT *report)
{
    ULONG64 before = Op8SmmcState();
    ReadThermalInputs(thermal);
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
