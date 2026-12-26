/* SPDX-License-Identifier: MIT */
/* PEP_DState_Mgmt.h -- device power management notifications */
#pragma once
#include "op8pep.h"

typedef struct _OP8_DPM_STATS {
    volatile LONG Prepare, PrepareAccepted, Register, RegisterAccepted, Other;
    volatile LONG ByCode[0x30];
} OP8_DPM_STATS;

extern OP8_DPM_STATS g_Op8Dpm;

/* Device ids PoFx offered. Kind: 1 = PREPARE, 3 = REGISTER; | 0x100 = one of our devices; REGISTER also | components
 * << 16. */
#define OP8_IDS_MAX   64
#define OP8_IDS_CHARS 120
typedef struct _OP8_IDS {
    volatile LONG Count;
    struct {
        ULONG Kind;
        ULONG Bytes;
        WCHAR Text[OP8_IDS_CHARS];
    } Entry[OP8_IDS_MAX];
} OP8_IDS;

extern OP8_IDS g_Op8Ids;
BOOLEAN Op8AcceptDeviceNotification(_In_ ULONG Notification, _In_ PVOID Data);
