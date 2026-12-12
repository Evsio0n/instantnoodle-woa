/*
 * PEP_Utilities.c — log ring (qcpep: WPP recorder + the internal 256-entry ring at RVA 0x128dc8, stride 40).
 * Safe at any IRQL: one interlocked increment and a plain store into non-paged .data.
 */
#include "../../../inc/op8pep.h"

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
