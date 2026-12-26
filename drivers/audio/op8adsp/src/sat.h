/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (instantnoodle_cell.c). Modified 2026-12-23 to 2026-12-24; see
 * NOTICE.md and LICENSES/APSL-2.0.txt. */
/* The DSP's "mhi_sat" channel, and what op8mdm and this driver say to each other about a call. */
#pragma once

#include <ntddk.h>

extern BOOLEAN VoiceArmed; /* the switch of the call part (service value VoiceArm) */
/* What op8mdm last said (its thread writes, ours reads) and what it is answered (ours writes, its reads). */
extern volatile ULONG WantRun, WantCall, WantSpeaker, WantAt;
extern volatile ULONG PubMailbox, PubSound, PubStep, PubStatus, PubRoute;
VOID SatInit(VOID);
VOID SatDetach(VOID);
VOID SatConfirm(VOID);
BOOLEAN SatFrame(const UCHAR *b, ULONG n);
VOID SatTick(VOID);
