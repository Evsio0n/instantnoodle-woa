/* SPDX-License-Identifier: MIT */
/* Interface between the PIL request path and the EL2 Venus core controls. */
#ifndef OP8PIL_VENUS_EL2_H
#define OP8PIL_VENUS_EL2_H

#include <ntddk.h>

#define VENUS_BYTES 0x500000ULL

/* DriverEntry supplies the driver object for the watchdog work item. */
extern PDRIVER_OBJECT VenusDriver;
VOID LogLine(const char *tag, ULONG64 a, ULONG64 b, ULONG64 c, ULONG64 d);

/* Called under PilLock at PASSIVE_LEVEL on load, successful auth and successful shutdown. */
VOID VenusEl2Window(const UCHAR *img, ULONG bytes, ULONG64 base);
NTSTATUS VenusEl2Start(VOID);
VOID VenusEl2Halt(VOID);

#endif /* OP8PIL_VENUS_EL2_H */
