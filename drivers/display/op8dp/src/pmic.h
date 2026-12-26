/* SPDX-License-Identifier: MIT */
/* pmic.h -- the power chips over the SPMI arbiter */
#pragma once
#include "op8dp.h"

/* About 1 in 200 transfers is lost or answers with a wrong value, so a read counts only when the next one says the
   same, and a lost write is written again. */
LONG SpmiChannel(ULONG peripheral, BOOLEAN writable);
BOOLEAN SpmiRead(LONG channel, UCHAR reg, UCHAR *value);
BOOLEAN SpmiReadOnce(LONG channel, UCHAR reg, UCHAR *value);
BOOLEAN SpmiWrite(LONG channel, UCHAR reg, UCHAR value);
VOID SpmiUnmap(VOID);
volatile UCHAR *SpmiWritePage(LONG channel);
