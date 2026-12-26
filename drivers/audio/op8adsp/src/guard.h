/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_guard.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md
 * and LICENSES/APSL-2.0.txt. */
/* Stereo guard state. The render worker reports leastGain and limited. */
#pragma once

#include <ntddk.h>

typedef struct {
    ULONG64 gain, level, envelope, digitalLevel;
    LONG64 x1[2], x2[2], y1[2], y2[2];
    ULONG64 rms[2], fast[2], slow[2];
    ULONG64 leastGain;
    ULONG limited;
} GUARD_STATE;

extern GUARD_STATE Gd;
VOID GuardReset(ULONG gainDb);
VOID GuardProcess(SHORT *frames, ULONG count);
