/* SPDX-License-Identifier: MIT */
/* volhid.c -- see volhid.h. A held key is reported once, as held; repeating the volume step is Windows' part. */
#include "volhid.h"

#define SETTLE_MS 15 /* the debounce time of the board's device tree */
#define HELD_MS   50 /* while a key is held its level is read again, so a lost release cannot leave it held */

static const UCHAR Descriptor[] = {
    0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01,             /* Consumer page, Consumer Control */
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, /* two bits */
    0x09, 0xe9, 0x09, 0xea, 0x81, 0x02,             /* Volume Increment, Volume Decrement: 1 while held */
    0x95, 0x06, 0x81, 0x03, 0xc0};                  /* six bits of padding */

typedef struct {
    VOLUME *volume;
} TIMER_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(TIMER_CONTEXT, TimerContext);

static BOOLEAN ReportKeys(VOLUME *v, UCHAR held)
{
    HID_XFER_PACKET packet = {&held, sizeof(held), 0};
    if (held == v->told)
        return TRUE;
    if (!v->ready || !NT_SUCCESS(VhfReadReportSubmit(v->hid, &packet)))
        return FALSE;
    if (held & ~v->told)
        v->presses++;
    v->told = held;
    return TRUE;
}

static VOID KeepAwake(VOLUME *v, BOOLEAN on)
{
    if (on && !v->awake)
        v->awake = NT_SUCCESS(WdfDeviceStopIdle(v->device, FALSE));
    else if (!on && v->awake) {
        v->awake = FALSE;
        WdfDeviceResumeIdle(v->device);
    }
}

static EVT_WDF_TIMER PollKeys;

static VOID PollKeys(WDFTIMER timer)
{
    VOLUME *v = TimerContext(timer)->volume;
    UCHAR held = VolumeBusPressed(&v->bus);
    BOOLEAN told = ReportKeys(v, held);
    KeepAwake(v, held != 0);
    if (held || !told)
        WdfTimerStart(timer, WDF_REL_TIMEOUT_IN_MS(HELD_MS));
}

VOID VolumeCreate(VOLUME *v, WDFDEVICE device)
{
    WDF_TIMER_CONFIG tc;
    WDF_OBJECT_ATTRIBUTES ta;
    VHF_CONFIG hc;
    v->device = device;
    ExInitializeFastMutex(&v->bus.busy);
    WDF_TIMER_CONFIG_INIT(&tc, PollKeys);
    tc.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&ta, TIMER_CONTEXT);
    ta.ParentObject = device;
    ta.ExecutionLevel = WdfExecutionLevelPassive;
    v->status = WdfTimerCreate(&tc, &ta, &v->timer);
    if (!NT_SUCCESS(v->status))
        return;
    TimerContext(v->timer)->volume = v;
    VHF_CONFIG_INIT(&hc, WdfDeviceWdmGetDeviceObject(device), sizeof(Descriptor), (PUCHAR)Descriptor);
    v->status = VhfCreate(&hc, &v->hid);
}

VOID VolumeMap(VOLUME *v)
{
    if (v->hid)
        v->status = VolumeBusOpen(&v->bus);
}

VOID VolumeUnmap(VOLUME *v)
{
    if (v->timer)
        WdfTimerStop(v->timer, TRUE);
    VolumeBusClose(&v->bus);
}

VOID VolumeStart(VOLUME *v)
{
    NTSTATUS status = v->hid ? VhfStart(v->hid) : v->status;
    v->ready = NT_SUCCESS(status);
    if (!v->ready)
        v->status = status;
}

VOID VolumeSuspend(VOLUME *v)
{
    if (v->timer)
        WdfTimerStop(v->timer, TRUE);
    ReportKeys(v, 0);
    KeepAwake(v, FALSE);
}

VOID VolumeArm(VOLUME *v)
{
    if (v->bus.page[0] && !VolumeBusArm(&v->bus))
        v->status = STATUS_IO_DEVICE_ERROR;
}

VOID VolumeDisarm(VOLUME *v) { VolumeBusDisarm(&v->bus); }

BOOLEAN VolumeInterrupt(VOLUME *v)
{
    if (!VolumeBusInterrupt(&v->bus))
        return FALSE;
    WdfTimerStart(v->timer, WDF_REL_TIMEOUT_IN_MS(SETTLE_MS));
    return TRUE;
}

VOID VolumeDelete(VOLUME *v)
{
    if (v->hid) {
        VhfDelete(v->hid, TRUE);
        v->hid = NULL;
    }
}
