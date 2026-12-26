/* SPDX-License-Identifier: MIT */
/* ext_source.h -- qcdx's display clock source requests */
#pragma once
#include "op8pep.h"
#include "owner.h"

#define OP8_EXT_STATUS_WORDS (12 + 8 + 23 * 16) /* Status_ExtSourceV1 */
BOOLEAN Op8ExtIsRequest(const GUID *Code);
VOID Op8ExtSource(OP8_OWNED *o, PPEP_POWER_CONTROL_REQUEST p);
VOID Op8ReadExtSource(ULONG *Out);
