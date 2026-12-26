/* SPDX-License-Identifier: MIT */
/* Stands in for src/display/rot_prepare.h, which needs the WDK. */
#pragma once
#include "op8pep.h"

#define OP8_ROT_STATUS_WORDS 16 /* Status_RotPrepareV1 */
VOID Op8RotPrepare(VOID);
VOID Op8RotPrepareStatus(ULONG *Out);
