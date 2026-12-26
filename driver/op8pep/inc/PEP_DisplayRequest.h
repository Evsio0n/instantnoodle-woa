/* SPDX-License-Identifier: MIT */
/* PEP_DisplayRequest.h -- what qcdx asks for on the display components (recorded, not applied) */
#pragma once
#include "op8pep.h"
#include "PEP_Owner.h"

typedef struct {
    PEPHANDLE handle;
    DisplayPerf perf;
    BOOLEAN registered;
} DisplayBridge;

extern DisplayBridge g_DisplaySlot[12];
extern volatile LONG64 g_DisplayRequest[12];
BOOLEAN Op8DisplayRegister(DisplayBridge *, OP8_OWNED *, const PEP_REGISTER_COMPONENT_PERF_STATES *);
BOOLEAN Op8DisplayRequest(DisplayBridge *, OP8_OWNED *, const PEP_REQUEST_COMPONENT_PERF_STATE *);
VOID DisplayPublish(ULONG c);
VOID Op8ReadDisplayDemand(ULONG64 *out);
