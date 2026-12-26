/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_mic.c). Modified 2026-12-02 to 2026-12-24; see NOTICE.md
 * and LICENSES/APSL-2.0.txt. */
/* Main microphone capture worker. */
#pragma once

#include <ntddk.h>

ULONG MicStep(VOID);
VOID MicCapStop(VOID);

/* For a call (voice.c): the path without a recording. The endpoint's recording waits while MicForCall is set. */
extern BOOLEAN MicForCall;
ULONG MicUp(ULONG *st); /* 10: up; else the step that failed */
VOID MicDown(VOID);
BOOLEAN DmicUnmute(VOID);
BOOLEAN DmicSettled(VOID);
