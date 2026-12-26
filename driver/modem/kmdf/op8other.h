/* SPDX-License-Identifier: MIT */
/*
 * op8other.h -- Windows' second cellular
 * interface, for the card that is not the first interface's (../src/mdm_run.c other_look says what it shows).
 */
#pragma once

/* In DriverEntry; and the event the modem's thread sleeps on: the driver's, as the second interface may outlive the
   modem's device. */
void Op8OtherInit(void);
PKEVENT Op8OtherWake(void);

/* The modem's thread: the interface's next message from Windows (0: none), one for Windows (dropped while there is no
   interface). */
ULONG Op8OtherTake(UCHAR *message, ULONG size);
void Op8OtherGive(const UCHAR *message, ULONG length);

/* In EvtDeviceAdd: whether the device being added is that interface; then all of its adding. */
BOOLEAN Op8OtherIs(PWDFDEVICE_INIT init);
NTSTATUS Op8OtherAdd(PWDFDEVICE_INIT init);
