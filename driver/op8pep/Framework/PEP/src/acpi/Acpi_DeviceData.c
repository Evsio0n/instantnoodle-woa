/*
 * Acpi_DeviceData.c — PEP0.STND and the device methods it names (qcpep: work item sub_14020C2E0, dispatcher
 * sub_14003FA38, DEVICE parser sub_1401EB8D0, registration into the device list in Acpi_DeviceData.c).
 *
 * STND returns Package(N){ String }: the first 4 characters of each string are a method name with its bytes
 * reversed ("DM0G" -> G0MD). Each method returns Package(1){ Package{ "DEVICE", "\\_SB.GPU0",
 * Package{ "COMPONENT", n, ... }, ... } }. qcpep turns that into device -> component -> F-state resources and
 * accepts a device in DPM only when its name is in this list.
 * Stage 1 only records: method, device path and how many COMPONENT packages it has. No resource is parsed or used.
 * The 4CC "DVMM" (method MMVD) goes to a different parser in qcpep; it is recorded the same way here.
 */
#include "../../../../inc/op8pep.h"

OP8_STND g_Op8Stnd;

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

    RtlZeroMemory(&g_Op8Stnd, sizeof(g_Op8Stnd));
    list = ExAllocatePool2(POOL_FLAG_NON_PAGED, OP8_ACPI_OUT_BYTES, OP8PEP_TAG);
    buf = ExAllocatePool2(POOL_FLAG_NON_PAGED, OP8_ACPI_OUT_BYTES, OP8PEP_TAG);
    if (!list || !buf) {
        st = STATUS_INSUFFICIENT_RESOURCES;
        goto out;
    }

    st = Op8AcpiEvaluate(Device, 'DNTS', list, OP8_ACPI_OUT_BYTES, &got);
    if (!NT_SUCCESS(st))
        goto out;                                   /* no STND: qcpep crashed here (boot 913); we just stop */
    st = Op8ArgsBegin(list, got, &it, &count);
    if (!NT_SUCCESS(st))
        goto out;

    /* Like qcpep: only STRING entries count, the reversed first 4 bytes are the method, at most 255 (we keep 64). */
    while ((a = Op8ArgsNext(&it)) != NULL) {
        g_Op8Stnd.Listed++;
        if (a->Type != ACPI_METHOD_ARGUMENT_STRING || a->DataLength < 4 || n >= OP8_MAX_STND)
            continue;
        names[n++] = Swap4(a->Data);
    }

    for (i = 0; i < n; i++) {
        OP8_ARGS top;
        ULONG topCount;
        NTSTATUS ms = Op8AcpiEvaluate(Device, names[i], buf, OP8_ACPI_OUT_BYTES, &got);
        Op8Log(OP8EV_STND_METHOD, ms, names[i], got);
        if (!NT_SUCCESS(ms) || !NT_SUCCESS(Op8ArgsBegin(buf, got, &top, &topCount)))
            continue;                               /* qcpep skips it too (bugcheck only with EnableBugcheck bit 0x20) */
        g_Op8Stnd.Evaluated++;
        while ((a = Op8ArgsNext(&top)) != NULL)
            RecordDevice(names[i], a);
    }
    st = STATUS_SUCCESS;
out:
    if (list) ExFreePoolWithTag(list, OP8PEP_TAG);
    if (buf) ExFreePoolWithTag(buf, OP8PEP_TAG);
    return st;
}
