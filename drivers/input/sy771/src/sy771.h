/* SPDX-License-Identifier: MIT */
/* sy771.h -- constants and types of sy771.c */
#pragma once
#include <ntddk.h>
#include <wdf.h>
#include <vhf.h>
#include "report.h"

enum { SDA, SCL, IRQ_LEVEL, PIN_RANGES };

typedef struct {
    volatile ULONG *pin[PIN_RANGES];
    WDFTIMER timer;
    WDFSPINLOCK schedule;
    BOOLEAN running;
    VHFHANDLE hid;
    FINGER slots[MAX_CONTACTS];
    BOOLEAN dirty;
    ULONG ticks, errors;
} TOUCH;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(TOUCH, DeviceContext)
