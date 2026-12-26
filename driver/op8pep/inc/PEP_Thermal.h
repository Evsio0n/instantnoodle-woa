/* SPDX-License-Identifier: MIT */
/* PEP_Thermal.h -- diagnostic reports, nothing in the driver depends on them (PEP_Thermal.c, PEP_GccReport.c) */
#pragma once
#include "op8pep.h"
#include "PEP_IdleWork.h"
#include "PEP_Bcm.h"

typedef struct {
    ULONG64 demand, registration, stamp;
    ULONG version, veto, requested, required;
} OP8_POWER_REPORT;

VOID Op8StartThermal(VOID);
VOID Op8PowerSnapshot(Op8ThermalRecord *thermal, OP8_POWER_REPORT *report);
VOID Op8GccPrepare(WDFCMRESLIST raw, WDFCMRESLIST tr);
VOID Op8GccStop(VOID);
VOID Op8GccRun(ULONG64 queued, const OP8_POWER_REPORT *report);
VOID Op8GccNow(const OP8_POWER_REPORT *report, ULONG *out);
VOID Op8GccStatus(ULONG *out);

/* Records written to the registry: their layout is fixed. */
C_ASSERT(sizeof(OP8_WORK_STATS) == 64);
C_ASSERT(sizeof(Op8Demand) == 64);
C_ASSERT(sizeof(Op8ThermalRecord) == 56);
C_ASSERT(sizeof(OP8_POWER_REPORT) == 40);
C_ASSERT(sizeof(OP8_FILL_DECISION) == 64);
C_ASSERT(sizeof(OP8_FILL_HISTORY) == 528);
