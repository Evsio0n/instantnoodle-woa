/* SPDX-License-Identifier: MIT */
/* op8mbb_internal.h -- constants and types of op8mbb.c */
#pragma once
#include <ntddk.h>
#include <wdf.h>
#include <netadaptercx.h>
#include <mbbcx.h>
#include "op8mbb.h"

C_ASSERT(MbbFunctionTableNumEntries == 15);

#define MESSAGE \
    4096u /* the longest message either way: what Windows is told in Op8MbbPrepare (../inc/mdm.h MDM_MBIM_MESSAGE) */
#define INQ  8u
#define OUTQ 32u

struct op8mbb {
    WDFDEVICE dev;
    struct op8net *net;
    PKEVENT wake;
    KSPIN_LOCK lock;
    UCHAR (*in)[MESSAGE], (*out)[MESSAGE];
    USHORT in_len[INQ], out_len[OUTQ];
    ULONG in_head, in_tail, out_head, out_tail;
    BOOLEAN serving;
    struct op8mbb_counts n;
};

/* (a second context of the device object: how the callbacks below find the queues) */
typedef struct {
    struct op8mbb *mbb;
} MBB;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MBB, Mbb)
