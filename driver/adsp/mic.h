/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_mic.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md and LICENSE-APSL-2.0.txt. */
/* Main microphone capture worker. */
#pragma once

#include <ntddk.h>

ULONG MicStep(VOID);
VOID MicCapStop(VOID);
