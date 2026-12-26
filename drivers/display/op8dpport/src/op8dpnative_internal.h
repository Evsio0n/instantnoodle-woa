/* SPDX-License-Identifier: MIT */
/* op8dpnative_internal.h -- constants and types of op8dpnative.c */
#pragma once

typedef NTSTATUS (*OP8_DP_NOTIFY)(PVOID, ULONG, ULONG);

typedef struct {
    INTERFACE Header;
    PVOID Reserved20[4];
    volatile LONG *State[4];
    OP8_DP_NOTIFY StateChanged, Attention;
    PVOID Reserved70[2];
} OP8_DP_V1;

C_ASSERT(sizeof(OP8_DP_V1) == 128);

C_ASSERT(FIELD_OFFSET(OP8_DP_V1, State) == 0x40);

C_ASSERT(FIELD_OFFSET(OP8_DP_V1, StateChanged) == 0x60);

C_ASSERT(FIELD_OFFSET(OP8_DP_V1, Attention) == 0x68);

typedef struct _OP8_DP_SESSION {
    KMUTEX Lock;
    PDEVICE_OBJECT Fdo;
    volatile LONG State;
    LONG References; /* Query grants one. Each additional Reference must be balanced. */
    BOOLEAN Stopped;
    PVOID Consumer;
    OP8_DP_NOTIFY StateChanged, Attention;
    LONG LastDelivered;
    ULONG Queries, StateCalls, IrqCalls;
    NTSTATUS LastStateStatus, LastIrqStatus;
} OP8_DP_SESSION;
