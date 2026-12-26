/* SPDX-License-Identifier: GPL-2.0-only */
/* session.h -- one decoding session and the memory it needs */
#pragma once
#include "venus.h"

ULONG BufDev(CTX *c, ULONG i);
ULONG64 PlanPictures(ULONG codec, ULONG w, ULONG h);
ULONG64 PlanBytes(ULONG codec, ULONG w, ULONG h);
void Session(CTX *c);
