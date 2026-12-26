/* SPDX-License-Identifier: MIT */
/* pd.h -- Power Delivery messages, the phone as source and data host */
#pragma once
#include "op8dp.h"

BOOLEAN PdFind(VOID);
VOID PdStart(VOID);
VOID PdStop(VOID);
BOOLEAN PdSend(USHORT type, ULONG count, const ULONG *objects);
BOOLEAN PdReceive(USHORT *header, ULONG objects[7]);
BOOLEAN PdWait(ULONG ms, USHORT *header, ULONG objects[7]);
BOOLEAN PdVdm(ULONG svid, ULONG command, ULONG position, const ULONG *extra, ULONG reply[7], ULONG *count);
BOOLEAN PdWasReset(VOID);
