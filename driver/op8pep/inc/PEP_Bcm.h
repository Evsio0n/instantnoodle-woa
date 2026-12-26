/* SPDX-License-Identifier: MIT */
/* PEP_Bcm.h -- the bandwidth table qcdx hands to the GMU */
#pragma once
#include "op8pep.h"

typedef struct {
    ULONG64 tick, demand, registration;
    ULONG path, count, hash, status;
    ULONG veto, thermal, requested, flags;
    ULONG postVeto, postFlags;
} OP8_FILL_DECISION;

typedef struct {
    ULONG version, bytes, count, dropped;
    OP8_FILL_DECISION records[8]; /* the first eight calls that could be recorded */
} OP8_FILL_HISTORY;

extern const GUID Op8BcmClass;
NTSTATUS Op8AddBcmInterface(WDFDEVICE device);
BOOLEAN Op8FillHistory(OP8_FILL_HISTORY *out);
