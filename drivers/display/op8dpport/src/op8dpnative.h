/* SPDX-License-Identifier: MIT */
/* Port-0 query interface, report delivery and statistics for the KMDF wrapper. */
#pragma once
#include <ntddk.h>

extern const GUID Op8DpNativeGuid;

/* The wrapper owns this object and serializes its PnP attach/removal against calls.
 * The session is separately allocated and survives remove while an interface is retained. */
typedef struct {
    struct _OP8_DP_SESSION *Session;
} OP8_DP_NATIVE;

typedef struct {
    ULONG State, References, Queries, StateCalls, IrqCalls;
    NTSTATUS LastStateStatus, LastIrqStatus;
} OP8_DP_NATIVE_STATS;

/* dpPin uses C=3, D=4, E=5. ccPin uses physical CC1=1, CC2=2.
 * No userspace ioctl is needed by this provider. */
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS Op8DpNativeInit(OP8_DP_NATIVE *, PDEVICE_OBJECT);
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS Op8DpNativeQuery(OP8_DP_NATIVE *, PIRP);
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS
    Op8DpNativeReport(OP8_DP_NATIVE *, BOOLEAN configured, ULONG ccPin, ULONG dpPin, BOOLEAN hpd, BOOLEAN irq);
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS Op8DpNativeSnapshot(OP8_DP_NATIVE *, OP8_DP_NATIVE_STATS *);
_IRQL_requires_(PASSIVE_LEVEL) VOID Op8DpNativeStop(OP8_DP_NATIVE *);
