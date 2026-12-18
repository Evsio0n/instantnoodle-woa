/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c, hk_sound.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md and LICENSE-APSL-2.0.txt. */
/* APR commands and completions on the single LPASS worker. */
#pragma once

#include <ntddk.h>

#define AFE_CMD_RSP_REMOTE_LPASS_CORE_HW_VOTE_REQUEST 0x000100F5u

extern ULONG AdspReady, LastWords[4];
extern volatile ULONG MicReady, MicReadsDone, MicReadErrors, MicSizes[8];
extern volatile ULONG Returned, WriteDone, WriteErr, Underflows;
VOID AprLink(VOID);
VOID Serve(VOID);
VOID GlPump(VOID);
BOOLEAN AprSend(UCHAR svc, USHORT port, ULONG token, ULONG opcode, const VOID *payload, ULONG plen);
BOOLEAN AprCallEx(UCHAR svc, USHORT port, ULONG opcode, const VOID *payload, ULONG plen, ULONG want, ULONG *status);
BOOLEAN AprCall(UCHAR svc, ULONG opcode, const VOID *payload, ULONG plen, ULONG *status);
