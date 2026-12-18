/* SPDX-License-Identifier: MIT */
/* Named kernel callback leases for the port state and resync channels. */
#pragma once
#include <ntifs.h>

/* The callback object's pointer and its kernel handle have different jobs.
 * The pointer protects the object; the handle keeps its name discoverable
 * after the temporary directory entry would otherwise lose its last handle. */
typedef struct {
    PCALLBACK_OBJECT Object;
    HANDLE Handle;
} OP8_DP_BUS_LEASE;

_IRQL_requires_(PASSIVE_LEVEL) VOID Op8DpBusClose(OP8_DP_BUS_LEASE *lease);
_IRQL_requires_(PASSIVE_LEVEL) NTSTATUS Op8DpBusOpen(PCWSTR name, OP8_DP_BUS_LEASE *lease);
