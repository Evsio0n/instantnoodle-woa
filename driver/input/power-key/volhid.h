/* SPDX-License-Identifier: MIT */
/* volhid.h -- the volume keys as a HID consumer control (Virtual HID Framework; vhf.sys is a lower filter of the device).
 * Nothing here can fail the power key: an error is kept in `status` and the volume keys stay silent. */
#pragma once
#include "volbus.h"
#include <wdf.h>
#include <vhf.h>

typedef struct {
    VOLUME_BUS bus;
    WDFDEVICE device;
    WDFTIMER timer;
    VHFHANDLE hid;
    BOOLEAN ready;   /* the HID device is started */
    BOOLEAN awake;   /* the device is kept in D0 while a key is held */
    UCHAR told;      /* the keys Windows was last told are held */
    LONG presses;
    NTSTATUS status;
} VOLUME;

VOID VolumeCreate(VOLUME *v, WDFDEVICE device); /* EvtDriverDeviceAdd */
VOID VolumeMap(VOLUME *v);                      /* EvtDevicePrepareHardware */
VOID VolumeUnmap(VOLUME *v);                    /* EvtDeviceReleaseHardware */
VOID VolumeStart(VOLUME *v);                    /* EvtDeviceSelfManagedIoInit */
VOID VolumeSuspend(VOLUME *v);                  /* EvtDeviceSelfManagedIoSuspend */
VOID VolumeArm(VOLUME *v);                      /* EvtInterruptEnable */
VOID VolumeDisarm(VOLUME *v);                   /* EvtInterruptDisable */
BOOLEAN VolumeInterrupt(VOLUME *v);             /* EvtInterruptIsr, PASSIVE_LEVEL */
VOID VolumeDelete(VOLUME *v);                   /* cleanup of the device object */
