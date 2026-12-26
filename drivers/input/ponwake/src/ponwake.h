/* SPDX-License-Identifier: MIT */
/* ponwake.h -- constants and types of ponwake.c */
#pragma once
#include <ntddk.h>
#include <wdf.h>
#include "volhid.h"

typedef struct {
    volatile ULONG *channel;
    volatile LONG releases, darkReleases, displayOn, displayOff, wakeTriggers, display, wakesSent;
    volatile LONG64 offSince;
    PVOID displaySubscription;
    WDFWORKITEM persist;
    WDFTIMER wake;
    NTSTATUS sxStatus;
    BOOLEAN gateOwned;
    BOOLEAN leafOwned;
    VOLUME volume;
} PON_WAKE;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(PON_WAKE, WakeContext);

enum { STATUS = 0x08 / 4, WDATA = 0x10 / 4, ACC_ENABLE = 0x100 / 4, IRQ_STATUS = 0x104 / 4, IRQ_CLEAR = 0x108 / 4 };

enum { CLEAR_POWER_LATCH = 0x14, ENABLE_POWER = 0x15, DISABLE_POWER = 0x16 };

#define CHANNEL_ADDRESS 0x0c6d0000UL
#define CHANNEL_BYTES   0x10cUL
#define POWER_KEY       1UL
#define BUTTON_EVENT_MS 250
