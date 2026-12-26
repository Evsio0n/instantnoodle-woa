/* SPDX-License-Identifier: MIT */
/* KMDF transport context shared by the UART driver and its registry snapshots. */
#pragma once
#include <ntddk.h>
#include <wdf.h>

#define IDLE_POLL_MS 20
#define MAX_BODY     1025
#define RING_SIZE    12

typedef struct {
    USHORT length;
    UCHAR body[MAX_BODY];
} H4_FRAME;

typedef struct {
    H4_FRAME frames[RING_SIZE];
    ULONG first, count;
} FRAME_RING;

typedef struct {
    volatile ULONG *uart;
    WDFWAITLOCK lock;
    WDFTIMER poll;
    WDFDEVICE child;
    WDFQUEUE reads[2];
    WDFTIMER idle;
    BOOLEAN ctrlSleeping, slowArmed;
    ULONG rxBytes, quietPolls, pollStats[10], lastSnap[20];
    ULONGLONG nextStats;
    BOOLEAN running, asleep, failed;
    UCHAR type;
    USHORT used, expected;
    UCHAR partial[MAX_BODY];
    FRAME_RING inbox[2];
    ULONG commands, events, aclTx, aclRx, parseErrors;
    ULONG calls[5], lastControl, lastStatus, lastOp, lastEventOp, lastHciStatus, denied, delivered, sawGetCaps,
        firstFailure;
    ULONGLONG nextSnapshot;
} RADIO;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(RADIO, GetRadio);

void SnapshotTransport(WDFDEVICE device);
