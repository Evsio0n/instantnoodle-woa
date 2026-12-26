/* SPDX-License-Identifier: MIT */
/*
 * PEP0.STND.
 *
 * STND returns a list of strings. The first four characters of each are a method name spelled backwards ("DM0G" =
 * G0MD). Each method returns Package { Package { "DEVICE", "\\_SB.GPU0", Package { "COMPONENT", n, ... } } }. On this
 * phone there are twelve, one per GPU0 component.
 *
 * The definitions are compared with the known ones (Acpi_GpuStates.c). op8pep registers with PoFx only when all twelve
 * match; it never executes the actions in them.
 */
#include "op8pep.h"
#include "PEP_Utilities.h"
#include "Acpi_Object.h"
#include "Acpi_DeviceData.h"

OP8_STND g_Op8Stnd;
volatile LONG g_Op8GpuSchema;

OP8_GPU_PSTATE g_Op8GpuPstate[12];
volatile LONG g_Op8GpuPstateReady;

/* Four bytes, reversed. */
static ULONG Swap4(const UCHAR UNALIGNED *p)
{
    return (ULONG)p[3] | ((ULONG)p[2] << 8) | ((ULONG)p[1] << 16) | ((ULONG)p[0] << 24);
}

static VOID RecordDevice(ULONG Method, const ACPI_METHOD_ARGUMENT UNALIGNED *DevicePkg)
{
    OP8_ARGS it;
    const ACPI_METHOD_ARGUMENT UNALIGNED *a;
    OP8_STND_DEVICE *d;
    ULONG i = 0;

    if (g_Op8Stnd.Devices >= OP8_MAX_STND || !NT_SUCCESS(Op8ArgsInPackage(DevicePkg, &it)))
        return;
    a = Op8ArgsNext(&it);
    if (!a || !Op8ArgIsString(a, "DEVICE"))
        return;
    d = &g_Op8Stnd.Device[g_Op8Stnd.Devices];
    RtlZeroMemory(d, sizeof(*d));
    d->Method = Method;
    a = Op8ArgsNext(&it);
    if (a && a->Type == ACPI_METHOD_ARGUMENT_STRING) {
        for (i = 0; i < a->DataLength && i < RTL_NUMBER_OF(d->Path) - 1 && a->Data[i]; i++)
            d->Path[i] = (WCHAR)a->Data[i];
    }
    while ((a = Op8ArgsNext(&it)) != NULL) {
        OP8_ARGS sub;
        const ACPI_METHOD_ARGUMENT UNALIGNED *first;
        if (!NT_SUCCESS(Op8ArgsInPackage(a, &sub)))
            continue;
        first = Op8ArgsNext(&sub);
        if (first && Op8ArgIsString(first, "COMPONENT"))
            d->Components++;
    }
    g_Op8Stnd.Devices++;
    Op8Log(OP8EV_STND_DEVICE, STATUS_SUCCESS, Method, d->Components);
}

NTSTATUS Op8ReadStnd(WDFDEVICE Device)
{
    UCHAR *list, *buf;
    ULONG got, count, i, names[OP8_MAX_STND], n = 0;
    OP8_ARGS it;
    const ACPI_METHOD_ARGUMENT UNALIGNED *a;
    NTSTATUS st;

    /* Both results are published only at the end. */
    ULONG valid = 0, seen = 0, invalid = 0;
    InterlockedExchange(&g_Op8GpuSchema, 0);

    OP8_GPU_PSTATE stage[12];
    ULONG recorded = 0;
    InterlockedExchange(&g_Op8GpuPstateReady, 0);
    RtlZeroMemory(stage, sizeof(stage));
    RtlZeroMemory(&g_Op8Stnd, sizeof(g_Op8Stnd));
    list = ExAllocatePool2(POOL_FLAG_NON_PAGED, OP8_ACPI_OUT_BYTES, OP8PEP_TAG);
    buf = ExAllocatePool2(POOL_FLAG_NON_PAGED, OP8_ACPI_OUT_BYTES, OP8PEP_TAG);
    if (!list || !buf) {
        st = STATUS_INSUFFICIENT_RESOURCES;
        goto out;
    }

    st = Op8AcpiEvaluate(Device, 'DNTS', list, OP8_ACPI_OUT_BYTES, &got);
    if (!NT_SUCCESS(st))
        goto out;
    st = Op8ArgsBegin(list, got, &it, &count);
    if (!NT_SUCCESS(st))
        goto out;

    /* As in qcpep, entries that are not strings are skipped. The check after the loop still rejects a list that has
     * any. */
    while ((a = Op8ArgsNext(&it)) != NULL) {
        g_Op8Stnd.Listed++;
        if (a->Type != ACPI_METHOD_ARGUMENT_STRING || a->DataLength < 4 || n >= OP8_MAX_STND)
            continue;
        if (a->DataLength != 5 || a->Data[4] != 0)
            invalid = 0x80000000u;
        names[n++] = Swap4(a->Data);
    }

    if (n != 12 || count != n || it.Cur != it.End || it.End != list + got || g_Op8Stnd.Listed != n)
        invalid = 0x80000000u;
    for (i = 0; i < n; i++) {
        OP8_ARGS top;
        ULONG topCount;
        ULONG index = GpuIndex(names[i]);
        ULONG bit = index < 12 ? 1u << index : 0;
        if (!bit || (seen & bit))
            invalid = 0x80000000u;
        seen |= bit;
        NTSTATUS ms = Op8AcpiEvaluate(Device, names[i], buf, OP8_ACPI_OUT_BYTES, &got);
        Op8Log(OP8EV_STND_METHOD, ms, names[i], got);
        if (!NT_SUCCESS(ms) || !NT_SUCCESS(Op8ArgsBegin(buf, got, &top, &topCount)))
            continue;
        g_Op8Stnd.Evaluated++;
        if (topCount == 1 && top.End == buf + got && GpuDefinition(index, top))
            valid |= bit;
        if ((valid & bit) && GpuPstateRecord(index, top, &stage[index]))
            recorded |= bit;
        while ((a = Op8ArgsNext(&top)) != NULL)
            RecordDevice(names[i], a);
    }
    InterlockedExchange(&g_Op8GpuSchema, (LONG)(valid | invalid));
    if ((valid | invalid) == OP8_GPU_SCHEMA_VALID && recorded == OP8_GPU_SCHEMA_VALID) {
        RtlCopyMemory(g_Op8GpuPstate, stage, sizeof(stage));
        InterlockedExchange(&g_Op8GpuPstateReady, 1);
    }
    st = STATUS_SUCCESS;
out:
    if (list)
        ExFreePoolWithTag(list, OP8PEP_TAG);
    if (buf)
        ExFreePoolWithTag(buf, OP8PEP_TAG);
    return st;
}
