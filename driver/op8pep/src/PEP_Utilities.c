/* SPDX-License-Identifier: MIT */
/*
 * Event log. Safe at any IRQL: an interlocked increment picks the slot, then plain stores fill it. A reader can see a
 * slot that is not complete yet.
 */
#include "op8pep.h"
#include "PEP_Utilities.h"

OP8LOG g_Op8Log;

VOID Op8Log(ULONG Code, NTSTATUS Status, ULONG64 A, ULONG64 B)
{
    LONG i = InterlockedIncrement(&g_Op8Log.Next) - 1;
    OP8LOG_ENTRY *e = &g_Op8Log.Entry[(ULONG)i % OP8LOG_ENTRIES];
    e->Time = KeQueryInterruptTime();
    e->Code = Code;
    e->Status = (ULONG)Status;
    e->A = A;
    e->B = B;
}
