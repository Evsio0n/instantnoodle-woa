/* SPDX-License-Identifier: MIT */
/* PEP_Rpmh.h -- the vote for the display and video rail */
#pragma once
#include "op8pep.h"

#define OP8_RPMH_STATUS_WORDS 12 /* Status_RpmhV1 */
VOID Op8RpmhStart(VOID);
VOID Op8RpmhStatus(ULONG *Out);
