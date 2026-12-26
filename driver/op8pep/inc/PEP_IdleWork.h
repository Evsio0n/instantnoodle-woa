/* SPDX-License-Identifier: MIT */
/* PEP_IdleWork.h -- F-state changes, completed from the PoFx worker */
#pragma once
#include "op8pep.h"
#include "PEP_Owner.h"

typedef struct {
    ULONG version, queued, completed, retired, depth, maximum, running, empty;
    ULONG up, down, synchronous, superseded, observed, denied, veto, stopping;
} OP8_WORK_STATS;

extern OP8_WORK_STATS g_Op8WorkStats;
VOID Op8InitIdleQueue(VOID);
VOID Op8StopIdleQueue(VOID);
VOID Op8ReadIdleQueue(OP8_WORK_STATS *out);
BOOLEAN Op8HoldIdle(OP8_OWNED *o, PPEP_NOTIFY_COMPONENT_IDLE_STATE p);
BOOLEAN Op8RunIdle(PPEP_WORK work);
