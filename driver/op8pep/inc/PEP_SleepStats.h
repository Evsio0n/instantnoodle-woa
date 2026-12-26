/* SPDX-License-Identifier: MIT */
/* PEP_SleepStats.h -- the always-on subsystem's count of deep sleeps */
#pragma once
#include "op8pep.h"

#define OP8_SLEEP_STATUS_WORDS 40 /* Status_SleepV1 */
VOID Op8SleepStatus(ULONG *Out);
VOID Op8SleepSave(WDFDRIVER Driver);
