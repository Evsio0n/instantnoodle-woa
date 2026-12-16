/* 2026-12-14: Consume WDK notifications synchronously under caller serialization. */
#pragma once
#include <op8pep.h>
#include "display.h"
typedef struct {
    PEPHANDLE handle;
    DisplayState state;
    unsigned registered;
} DisplayBridge;
BOOLEAN Op8DisplayRegister(DisplayBridge *,OP8_OWNED *,const PEP_REGISTER_COMPONENT_PERF_STATES *);
BOOLEAN Op8DisplayRequest(DisplayBridge *,OP8_OWNED *,const PEP_REQUEST_COMPONENT_PERF_STATE *);
BOOLEAN Op8DisplayWorker(DisplayBridge *,OP8_OWNED *,PEPHANDLE,ULONG64,ULONG64,unsigned);
