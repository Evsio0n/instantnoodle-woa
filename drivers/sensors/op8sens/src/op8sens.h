/* SPDX-License-Identifier: MIT */
/* op8sens.h -- constants and types of op8sens.c */
#pragma once
#include <ntddk.h>
#include <wdf.h>
#include <vhf.h>

/* selector values: 1-based position in the descriptor's selector list (white paper, "HID Selectors") */
enum { SEL_CONN_INTEGRATED = 1 };

enum { SEL_REPORT_NO_EVENTS = 1, SEL_REPORT_ALL_EVENTS = 2 };

enum { SEL_POWER_D0 = 2 };

enum { SEL_STATE_READY = 2, SEL_STATE_INITIALIZING = 5 };

enum { SEL_EVENT_STATE_CHANGED = 2, SEL_EVENT_DATA_UPDATED = 4, SEL_EVENT_POLL_RESPONSE = 5 };

/* report IDs */
enum { RID_ACCEL = 1, RID_ALS = 2, RID_GYRO = 3, RID_PROX = 4, NSENS = 4 };

#pragma pack(push, 1)

typedef struct {
    UCHAR id, conn, reporting, power, state;
    ULONG interval;
    USHORT sens;
    SHORT max, min;
} FEATURE; /* 15 */

typedef struct {
    UCHAR id, state, event;
    SHORT x, y, z;
    UCHAR shake;
} ACCEL_INPUT; /* 10 */

/* the light sensor reports lux only (no colour fields in the descriptor) */
typedef struct {
    UCHAR id, state, event;
    USHORT lux;
} ALS_INPUT; /* 5 */

typedef struct {
    UCHAR id, state, event;
    SHORT x, y, z;
} GYRO_INPUT; /* 9 */

/* The flag is Human Presence (0x04B1). Windows takes "detected" from that usage. It does not read Out Of Range
 * (0x04B3). */
typedef struct {
    UCHAR id, state, event;
    UCHAR present;
    SHORT range;
} PROX_INPUT; /* 6 */

#pragma pack(pop)

C_ASSERT(sizeof(FEATURE) == 15);

C_ASSERT(sizeof(ACCEL_INPUT) == 10);

C_ASSERT(sizeof(ALS_INPUT) == 5);

C_ASSERT(sizeof(GYRO_INPUT) == 9);

C_ASSERT(sizeof(PROX_INPUT) == 6);

typedef struct {
    FEATURE f;

    union {
        UCHAR raw[16];
        ACCEL_INPUT accel;
        ALS_INPUT als;
        GYRO_INPUT gyro;
        PROX_INPUT prox;
    } in;

    ULONG inLen;
    BOOLEAN dirty, haveData;
    ULONG64 lastSent; /* KeQueryInterruptTime */
    ULONG samples, sent;
} SENSOR;

typedef struct {
    VHFHANDLE vhf;
    WDFTIMER timer;
    KSPIN_LOCK lock;
    SENSOR s[NSENS + 1]; /* indexed by report ID */
    PCALLBACK_OBJECT cb;
    PVOID cbReg;
    ULONG notified;
    NTSTATUS lastSubmit;
} DEVCTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVCTX, Ctx)
