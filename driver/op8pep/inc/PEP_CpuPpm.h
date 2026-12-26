/* SPDX-License-Identifier: MIT */
/* PEP_CpuPpm.h -- processor performance states */
#pragma once
#include "op8pep.h"

#define OP8_CPU_STATUS_WORDS (32 + 3 * 32 + 28) /* Status_CpuPpmV1 */
PEPCALLBACKNOTIFYPPM Op8CpuPpmNotify;
VOID Op8CpuGate(WDFDEVICE Device);
ULONG Op8CpuPpmMode(VOID);
BOOLEAN Op8CpuPpmDpm(ULONG Notification, PVOID Data, BOOLEAN *Result);
BOOLEAN Op8CpuPpmWork(PPEP_WORK Work, BOOLEAN *More);
VOID Op8CpuPpmStatus(ULONG *Out);
