/* SPDX-License-Identifier: MIT */
/* op8dpport.h -- constants and types of op8dpport.c */
#pragma once
#include <ntifs.h>
#include <wdf.h>
#include "portbus.h"
#include "op8dpnative.h"

#define STATE_TAG      0x38504431u
#define EVENT_CAPACITY 32

typedef struct {
    OP8_DP_NATIVE Native;
    EX_RUNDOWN_REF Queries;
    BOOLEAN QueriesDrained;
    volatile LONG Ready;
    KSPIN_LOCK Lock;
    ULONG Pending[EVENT_CAPACITY];
    ULONG Head, Count;
    volatile LONG Received, Overflow, LastEvent, LastDeliveryStatus;
    KMUTEX StatsLock;
    WDFKEY StatsKey;
    BOOLEAN Scheduled, ResyncNeeded;
    WDFWORKITEM Worker;
    OP8_DP_BUS_LEASE State, Resync;
    PVOID Registration;
} PORT_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(PORT_CONTEXT, PortContext)
