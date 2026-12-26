/* SPDX-License-Identifier: MIT */
/* PEP_RotPrepare.h -- the display rotator's clocks */
#pragma once
#include "op8pep.h"

#define OP8_ROT_STATUS_WORDS 16 /* Status_RotPrepareV1 */
VOID Op8RotPrepare(VOID);
VOID Op8RotPrepareStatus(ULONG *Out);
