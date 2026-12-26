/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_sound.c). Modified 2026-12-02 to 2026-12-24; see NOTICE.md
 * and LICENSE-APSL-2.0.txt. */
/* WaveRT callback registration and render worker. */
#pragma once

#include <ntddk.h>

#include "../windows-audio/op8audio_shared.h"

extern OP8_AUDIO_SHARED *volatile MicShared;
extern volatile LONG MicStopAsked;
VOID RingRelease(OP8_AUDIO_SHARED *volatile *slot);
VOID RingAttach(VOID);
VOID RingDetach(VOID);
VOID RingStop(VOID);
ULONG RingStep(VOID);

/* The playback path held up for a call, on this amplifier route. */
BOOLEAN RingCallStart(ULONG route);
VOID RingCallEnd(VOID);
VOID RingOrLinkPump(VOID);
