/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (instantnoodle_speaker.c, instantnoodle_i2c.c). Modified
 * 2026-12-02 to 2026-12-24; see NOTICE.md and LICENSES/APSL-2.0.txt. */
/* Polled control of the TFA9874 pair. */
#pragma once

#include <ntddk.h>

BOOLEAN AmpPrepare(VOID);
BOOLEAN AmpStart(VOID);
VOID AmpPowerDown(VOID);
VOID AmpStop(VOID);

/* The next AmpStart() uses the wanted route; AmpSwitch() changes it now, the amplifiers down and up again. */
enum { ROUTE_BOTH, ROUTE_EARPIECE, ROUTE_HANDSFREE };

VOID AmpWant(ULONG route);
VOID AmpSwitch(ULONG route);
BOOLEAN AmpRouteIs(ULONG route); /* the route is this one and its amplifiers run */
BOOLEAN HandsfreeCan(VOID);
