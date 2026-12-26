/* SPDX-License-Identifier: MIT */
/* Firmware must initialize the controller. Poll the active-low event line
   and bit-bang the two-wire bus on the three ACPI\OPN0771 GPIO windows.
   Submit up to ten contacts to VHF. No interrupt handler or registry settings. */
#include <ntddk.h>
#include <wdf.h>
#include <vhf.h>
#include "report.h"

enum { SDA, SCL, IRQ_LEVEL, PIN_RANGES };

static const struct {
    ULONG address, bytes;
} Layout[PIN_RANGES] = {{0x0f524000, 8}, {0x0f525000, 8}, {0x0f527004, 4}};

typedef struct {
    volatile ULONG *pin[PIN_RANGES];
    WDFTIMER timer;
    WDFSPINLOCK schedule;
    BOOLEAN running;
    VHFHANDLE hid;
    FINGER slots[MAX_CONTACTS];
    BOOLEAN dirty;
    ULONG ticks, errors;
} TOUCH;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(TOUCH, DeviceContext)
DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD SyAdd;
static EVT_WDF_DEVICE_PREPARE_HARDWARE SyPrepare;
static EVT_WDF_DEVICE_RELEASE_HARDWARE SyRelease;
static EVT_WDF_DEVICE_D0_ENTRY SyStart;
static EVT_WDF_DEVICE_D0_EXIT SyStop;
static EVT_WDF_TIMER SyPoll;
static EVT_VHF_ASYNC_OPERATION SyFeature;

// Drive low or release to the external pull-up. Allow 4 us after each change.
static VOID SetLine(TOUCH *t, ULONG pin, BOOLEAN release)
{
    if (!release)
        WRITE_REGISTER_ULONG(t->pin[pin] + 1, 0);
    WRITE_REGISTER_ULONG(t->pin[pin], release ? 0 : 1u << 9);
    KeStallExecutionProcessor(4);
}

static BOOLEAN ClockHigh(TOUCH *t)
{
    SetLine(t, SCL, TRUE);
    for (ULONG i = 0; i < 1000; i++) {
        if (READ_REGISTER_ULONG(t->pin[SCL] + 1) & 1)
            return TRUE;
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}

static BOOLEAN StartBus(TOUCH *t)
{
    SetLine(t, SDA, TRUE);
    if (!ClockHigh(t) || !(READ_REGISTER_ULONG(t->pin[SDA] + 1) & 1))
        return FALSE;
    SetLine(t, SDA, FALSE);
    SetLine(t, SCL, FALSE);
    return TRUE;
}

static VOID StopBus(TOUCH *t)
{
    SetLine(t, SDA, FALSE);
    ClockHigh(t);
    SetLine(t, SDA, TRUE);
}

static BOOLEAN Pulse(TOUCH *t, BOOLEAN output, UCHAR *bit)
{
    SetLine(t, SDA, output);
    if (!ClockHigh(t))
        return FALSE;
    *bit = (UCHAR)(READ_REGISTER_ULONG(t->pin[SDA] + 1) & 1);
    SetLine(t, SCL, FALSE);
    return TRUE;
}

static BOOLEAN WriteByte(TOUCH *t, UCHAR value)
{
    UCHAR bit = 0;
    for (ULONG i = 0; i < 8; i++, value <<= 1)
        if (!Pulse(t, !!(value & 0x80), &bit))
            return FALSE;
    return Pulse(t, TRUE, &bit) && !bit;
}

static BOOLEAN Transfer(TOUCH *t, UCHAR reg, UCHAR *data, ULONG size, BOOLEAN read)
{
    BOOLEAN ok = StartBus(t) && WriteByte(t, 0x90) && WriteByte(t, reg);
    if (ok && read)
        ok = StartBus(t) && WriteByte(t, 0x91);
    for (ULONG i = 0; ok && i < size; i++) {
        if (!read) {
            ok = WriteByte(t, data[i]);
            continue;
        }
        UCHAR value = 0, bit = 0;
        for (ULONG b = 0; ok && b < 8; b++) {
            ok = Pulse(t, TRUE, &bit);
            value = (UCHAR)((value << 1) | bit);
        }
        if (ok)
            ok = Pulse(t, i + 1 == size, &bit);
        data[i] = value;
    }
    StopBus(t);
    return ok;
}

static NTSTATUS Submit(TOUCH *t)
{
    FRAME frame = {0};
    frame.id = 1;
    frame.time = (USHORT)(KeQueryInterruptTime() / 1000);
    for (ULONG i = 0; i < MAX_CONTACTS; i++) {
        if (t->slots[i].id)
            frame.fingers[frame.count++] = t->slots[i];
    }
    HID_XFER_PACKET packet = {(PUCHAR)&frame, sizeof(frame), 1};
    NTSTATUS status = VhfReadReportSubmit(t->hid, &packet);
    if (NT_SUCCESS(status)) {
        for (ULONG i = 0; i < MAX_CONTACTS; i++)
            if (!t->slots[i].flags)
                t->slots[i].id = 0;
        t->dirty = FALSE;
    }
    return status;
}

static VOID ReleaseContacts(TOUCH *t)
{
    for (ULONG i = 0; i < MAX_CONTACTS; i++)
        if (t->slots[i].id) {
            t->slots[i].flags = 0;
            t->dirty = TRUE;
        }
    if (t->dirty)
        Submit(t);
}

static VOID SyPoll(WDFTIMER timer)
{
    TOUCH *t = DeviceContext((WDFDEVICE)WdfTimerGetParentObject(timer));
    // Preserve a pending UP across a transient VHF back-pressure condition.
    if (t->dirty && !NT_SUCCESS(Submit(t)))
        goto reschedule;
    t->ticks++;
    if ((READ_REGISTER_ULONG(t->pin[IRQ_LEVEL]) & 1) && t->ticks % 32 != 0)
        goto reschedule;
    for (ULONG n = 0; n < 8; n++) {
        UCHAR e[8];
        if (!Transfer(t, 0x60, e, sizeof(e), TRUE)) {
            if (++t->errors == 4)
                ReleaseContacts(t);
            break;
        }
        t->errors = 0;
        UCHAR id = (e[0] >> 2) & 15, action = e[0] >> 6;
        if ((e[0] & 3) == 0 && id && id <= MAX_CONTACTS && action) {
            FINGER *f = &t->slots[id - 1];
            if (action != 3) {
                USHORT x = (USHORT)((e[1] << 4) | (e[3] >> 4)), y = (USHORT)((e[2] << 4) | (e[3] & 15));
                f->id = id;
                f->flags = 1;
                f->x = x > 1079 ? 1079 : x;
                f->y = y > 2399 ? 2399 : y;
                t->dirty = TRUE;
            } else if (f->id) {
                f->flags = 0;
                t->dirty = TRUE;
            }
            if (t->dirty && !NT_SUCCESS(Submit(t)))
                break;
        }
        if ((READ_REGISTER_ULONG(t->pin[IRQ_LEVEL]) & 1) || !e[0])
            break;
    }
reschedule:
    WdfSpinLockAcquire(t->schedule);
    if (t->running)
        WdfTimerStart(t->timer, WDF_REL_TIMEOUT_IN_MS(8));
    WdfSpinLockRelease(t->schedule);
}

static VOID SyFeature(PVOID context, VHFOPERATIONHANDLE op, PVOID opContext, PHID_XFER_PACKET packet)
{
    UNREFERENCED_PARAMETER(context);
    UNREFERENCED_PARAMETER(opContext);
    NTSTATUS status = STATUS_NOT_SUPPORTED;
    if (packet && packet->reportId == 2 && packet->reportBuffer && packet->reportBufferLen >= 2) {
        packet->reportBuffer[0] = 2;
        packet->reportBuffer[1] = MAX_CONTACTS;
        status = STATUS_SUCCESS;
    }
    VhfAsyncOperationComplete(op, status);
}

static VOID Unmap(TOUCH *t)
{
    for (ULONG i = 0; i < PIN_RANGES; i++)
        if (t->pin[i]) {
            MmUnmapIoSpace((PVOID)t->pin[i], Layout[i].bytes);
            t->pin[i] = NULL;
        }
}

static NTSTATUS SyPrepare(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(raw);
    TOUCH *t = DeviceContext(device);
    NTSTATUS status = STATUS_DEVICE_CONFIGURATION_ERROR;
    if (WdfCmResourceListGetCount(translated) != PIN_RANGES)
        return status;
    for (ULONG n = 0; n < PIN_RANGES; n++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r = WdfCmResourceListGetDescriptor(translated, n);
        if (!r || r->Type != CmResourceTypeMemory)
            goto fail;
        ULONG i;
        for (i = 0; i < PIN_RANGES; i++)
            if (r->u.Memory.Start.QuadPart == Layout[i].address && r->u.Memory.Length == Layout[i].bytes)
                break;
        if (i == PIN_RANGES || t->pin[i])
            goto fail;
        t->pin[i] = MmMapIoSpaceEx(r->u.Memory.Start, Layout[i].bytes,
                                   (i == IRQ_LEVEL ? PAGE_READONLY : PAGE_READWRITE) | PAGE_NOCACHE);
        if (!t->pin[i]) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            goto fail;
        }
    }
    VHF_CONFIG v;
    VHF_CONFIG_INIT(&v, WdfDeviceWdmGetDeviceObject(device), sizeof(ReportDescriptor), ReportDescriptor);
    v.VendorID = 0x04e8;
    v.ProductID = 0x3771;
    v.VersionNumber = 1;
    v.VhfClientContext = t;
    v.EvtVhfAsyncOperationGetFeature = SyFeature;
    status = VhfCreate(&v, &t->hid);
    if (!NT_SUCCESS(status))
        goto fail;
    status = VhfStart(t->hid);
    if (NT_SUCCESS(status))
        return status;
    VhfDelete(t->hid, TRUE);
    t->hid = NULL;
fail:
    Unmap(t);
    return status;
}

static NTSTATUS SyRelease(WDFDEVICE device, WDFCMRESLIST resources)
{
    UNREFERENCED_PARAMETER(resources);
    TOUCH *t = DeviceContext(device);
    if (t->hid) {
        VhfDelete(t->hid, TRUE);
        t->hid = NULL;
    }
    Unmap(t);
    return STATUS_SUCCESS;
}

static NTSTATUS SyStart(WDFDEVICE device, WDF_POWER_DEVICE_STATE prior)
{
    UNREFERENCED_PARAMETER(prior);
    TOUCH *t = DeviceContext(device);
    UCHAR id[3], funcs[] = {1, 0};
    if (!Transfer(t, 0x52, id, sizeof(id), TRUE) || id[0] != 0xac || id[1] != 0x37 || id[2] != 0x71)
        return STATUS_NO_SUCH_DEVICE;
    if (!Transfer(t, 0x30, funcs, sizeof(funcs), FALSE) || !Transfer(t, 0x10, NULL, 0, FALSE))
        return STATUS_DEVICE_HARDWARE_ERROR;
    RtlZeroMemory(t->slots, sizeof(t->slots));
    t->dirty = FALSE;
    t->errors = 0;
    t->ticks = 0;
    WdfSpinLockAcquire(t->schedule);
    t->running = TRUE;
    WdfTimerStart(t->timer, WDF_REL_TIMEOUT_IN_MS(8));
    WdfSpinLockRelease(t->schedule);
    return STATUS_SUCCESS;
}

static NTSTATUS SyStop(WDFDEVICE device, WDF_POWER_DEVICE_STATE next)
{
    UNREFERENCED_PARAMETER(next);
    TOUCH *t = DeviceContext(device);
    WdfSpinLockAcquire(t->schedule);
    t->running = FALSE;
    WdfSpinLockRelease(t->schedule);
    WdfTimerStop(t->timer, TRUE);
    ReleaseContacts(t);
    SetLine(t, SDA, TRUE);
    SetLine(t, SCL, TRUE);
    return STATUS_SUCCESS;
}

static NTSTATUS SyAdd(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    UNREFERENCED_PARAMETER(driver);
    WDF_PNPPOWER_EVENT_CALLBACKS callbacks;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&callbacks);
    callbacks.EvtDevicePrepareHardware = SyPrepare;
    callbacks.EvtDeviceReleaseHardware = SyRelease;
    callbacks.EvtDeviceD0Entry = SyStart;
    callbacks.EvtDeviceD0Exit = SyStop;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &callbacks);
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, TOUCH);
    attr.ExecutionLevel = WdfExecutionLevelPassive;
    WDFDEVICE device;
    NTSTATUS status = WdfDeviceCreate(&init, &attr, &device);
    if (!NT_SUCCESS(status))
        return status;
    TOUCH *t = DeviceContext(device);
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = device;
    status = WdfSpinLockCreate(&attr, &t->schedule);
    if (!NT_SUCCESS(status))
        return status;
    WDF_TIMER_CONFIG timer;
    WDF_TIMER_CONFIG_INIT(&timer, SyPoll);
    timer.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = device;
    attr.ExecutionLevel = WdfExecutionLevelPassive;
    return WdfTimerCreate(&timer, &attr, &t->timer);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, SyAdd);
    return WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
