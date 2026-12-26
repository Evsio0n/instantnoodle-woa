/* SPDX-License-Identifier: MIT */
/* PEP_Perf.h -- component performance states */
#pragma once
#include "op8pep.h"
#include "PEP_Owner.h"

#define OP8_MAX_SETS 8
typedef struct {
    PEP_PERF_STATE_TYPE Type;
    ULONG64 Minimum, Maximum;
    ULONG64 Requested;
} OP8_PERF_SET;

typedef struct {
    volatile LONG Busy; /* taken with an interlocked exchange; a second caller is refused, never waits */
    ULONG Count;
    ULONG RequestedMask;
    BOOLEAN Defaults; /* the sets are the GRAPHICS ones whose default states need no hardware action */
    OP8_PERF_SET Sets[OP8_MAX_SETS];
} OP8_PERF_COMPONENT;

extern OP8_PERF_COMPONENT g_Perf[OP8_OWN_DEVICES][OP8_MAX_COMPONENTS];
BOOLEAN RegisterPerf(OP8_OWNED *Owner, PPEP_REGISTER_COMPONENT_PERF_STATES Registration);
NTSTATUS CapturePerf(OP8_OWNED *Owner, PPEP_REQUEST_COMPONENT_PERF_STATE Request, BOOLEAN *empty);
BOOLEAN Op8QueryCurrentPerf(OP8_OWNED *Owner, PPEP_QUERY_CURRENT_COMPONENT_PERF_STATE Query);
