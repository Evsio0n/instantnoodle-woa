/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c, hk_sound.c). Modified 2026-12-02 to 2026-12-24;
 * see NOTICE.md and LICENSES/APSL-2.0.txt. */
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

/* For a second GLINK channel on the link (sat.c). */
BOOLEAN GlEmit(ULONG cmd, ULONG p1, ULONG p2, const VOID *body, ULONG n);
BOOLEAN GlReuse(VOID);
BOOLEAN GlAgreed(VOID);
BOOLEAN GlinkIsUp(VOID);
BOOLEAN GlBroken(VOID);
/* For a command whose answer's port matters (voice.c): the token to send it with, then TRUE once it is answered. */
ULONG AprBegin(VOID);
BOOLEAN AprAnswered(ULONG token, ULONG opcode, ULONG *status, USHORT *port);
