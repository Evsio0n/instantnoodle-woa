/* SPDX-License-Identifier: MIT */
/* op8charge.h -- constants and types of op8charge.c */
#pragma once
#include <ntddk.h>
#include <wdf.h>
#include <acpiioct.h>

enum { OwnerEnter = 1, OwnerPoll = 2, OwnerExit = 3 };

typedef struct {
    ULONG Signature, Version, Size, Operation;
    ULONG Online, Claimed, Holds, Entries, Samples, Exits;
    ULONG StopBefore, StopAfter, StopWrites, UsbOnline, ChargeState;
    ULONG VbusMv, BatteryMv, GaugeCurrentWord, TemperatureDeciK;
    ULONG InputLimitCode, ChargeEnable, OperationError;
} OWNER_REPORT;

C_ASSERT(sizeof(OWNER_REPORT) == 88);

typedef struct {
    ULONG Version;
    NTSTATUS Evaluation;
    ULONG PowerState;
    ULONG Reserved;
    ULONGLONG InterruptTime;
    OWNER_REPORT Firmware;
} OWNER_EVENT;

typedef struct {
    WDFTIMER Timer;
    WDFWAITLOCK Lock;
    WDFKEY Log;
    BOOLEAN Online;
    BOOLEAN Polling;
} OWNER_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(OWNER_CONTEXT, OwnerContext)
