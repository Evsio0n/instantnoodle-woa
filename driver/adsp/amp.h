/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (instantnoodle_speaker.c, instantnoodle_i2c.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md and LICENSE-APSL-2.0.txt. */
/* Polled control of the TFA9874 pair. */
#pragma once

#include <ntddk.h>

BOOLEAN AmpPrepare(VOID);
BOOLEAN AmpStart(VOID);
VOID AmpPowerDown(VOID);
VOID AmpStop(VOID);
