/* SPDX-License-Identifier: MIT */
/* PEP_GmuPrepare.h -- the GPU management unit's clock */
#pragma once
#include "op8pep.h"

#define OP8_GMU_STATUS_WORDS 16 /* Status_GmuPrepareV1 */
VOID Op8GmuPrepare(VOID);
VOID Op8GmuPrepareStatus(ULONG *Out);
