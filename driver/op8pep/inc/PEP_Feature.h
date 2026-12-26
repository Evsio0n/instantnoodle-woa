/* SPDX-License-Identifier: MIT */
/* PEP_Feature.h -- registry parameters and status values */
#pragma once
#include "op8pep.h"

typedef struct _OP8PEP_FEATURES {
    ULONG AcceptDevices; /* 1 = own GPU0, MMU0 and MMU1; decided by Op8ApplyAcpiGate, 0 until then */
    ULONG EvaluateStnd;  /* 1 = read PEP0.STND and its methods; owning devices needs it */
    ULONG GmuPrepare;    /* 1 = may switch the GMU clock on for GPU0, 0 = only record its state */
    ULONG RotPrepare;    /* 1 = may switch the rotator clocks on for GPU0, 0 = only record their state */
    ULONG DpClocks; /* 1 = sets the DisplayPort link and pixel clocks as qcdx asks, 0 = only records the requests */
    ULONG RpmhVote; /* 1 = hold the MMCX rail with a vote of our own */
} OP8PEP_FEATURES;

extern OP8PEP_FEATURES g_Op8Features;
VOID Op8ReadFeatures(_In_ WDFDRIVER Driver);
VOID Op8ApplyAcpiGate(_In_ WDFDEVICE Device);
VOID Op8SaveStatus(_In_ WDFDRIVER Driver);
VOID PutBinary(WDFKEY Key, PCWSTR Name, const VOID *Data, ULONG Bytes);
