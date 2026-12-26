/* SPDX-License-Identifier: GPL-2.0-only */
/* platform.h -- power, clocks and memory of the decoder */
#pragma once
#include "venus.h"

void CacheSync(CTX *c, volatile UCHAR *va, ULONG bytes);

#ifdef _KERNEL_MODE
void PowerGate(VD4_RESULT *r);
NTSTATUS Probe(PDRIVER_OBJECT driver, CTX *c);
#endif
