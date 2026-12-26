/* SPDX-License-Identifier: APSL-2.0 */
/* mdm_diag_internal.h -- constants and types of mdm_diag.c */
#pragma once

#define ALLOWED (sizeof(allowed) / sizeof(allowed[0]) - 1)
#define TRACED  (sizeof(traced) / sizeof(traced[0]) - 1)
#define HEARD   (sizeof(heard) / sizeof(heard[0]) - 1)

/* the clients are 52 (the data systems) and 89 (IMS), as the modem's own code makes the buffers (0xd9dba098);
   the text table's 74 is only what a message without a client of its own is filed under. Buffers of IMS: 0 sends each
   message by itself, 1 (the wordy one) keeps them; of the data systems: 1 (wordy) keeps them, 2 sends on a timer, 3
   and 4 by themselves.
   ON: those two clients and no other (action 1). SEND: the two wordy buffers are sent on a timer too (action 2, mode
   0xe).
   FLUSH: what the keeping buffers hold now (action 5). OFF: no client at all (action 1 with an empty list). The modem
   keeps none of it over a restart. */
enum { TRACE_DATA = 52, TRACE_IMS = 89 };

enum { TRACE_ONE = 5, TRACE_CLOCKS = 13 }; /* a packet's kind */
