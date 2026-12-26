/* SPDX-License-Identifier: MIT */
/* PEP_Feature_internal.h -- constants and types of PEP_Feature.c */
#pragma once

/* Status_ResolvedPlanV2 and Status_VoteSourcesV1: which shared resources the recorded demand would need, and why.
 * Plans, not votes. */
typedef struct {
    ULONG version, bytes;
    ULONG64 demand;
    ULONG veto, valid;
    Op8Plan plan;
} OP8_RESOLVED_PLAN;

typedef struct {
    ULONG version, bytes;
    ULONG64 demand;
    ULONG veto, valid;
    Op8VoteSources masks;
} OP8_SOURCE_REPORT;

C_ASSERT(sizeof(OP8_SOURCE_REPORT) == 120);

C_ASSERT(sizeof(OP8_RESOLVED_PLAN) == 72);
