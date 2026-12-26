/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_mic.c). Modified 2026-12-23 to 2026-12-24; see NOTICE.md
 * and LICENSES/APSL-2.0.txt. */
/* A call's sound, stepped by the serve loop. */
#pragma once

#include <ntddk.h>

VOID VoiceStep(VOID);
VOID VoiceEnd(VOID);
