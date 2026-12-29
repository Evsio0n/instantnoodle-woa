/* SPDX-License-Identifier: MIT
 *  Private in-kernel interface, not an IOCTL.
 * Provider reserves the union, pins mappings and prevents any conflicting producer
 * (including firmware) until finish. A lost reservation retains all old resources.
 */
#pragma once
#include "Op8Island.h"
#include "Op8Envelope.h"
typedef struct {
    PVOID device;
    ULONG64 generation;
    ULONG64 writable;
    BOOLEAN (*acquire)(PVOID,ULONG64,const OP8_ISLAND_PLAN *,const OP8_ISLAND_PLAN *);
    BOOLEAN (*budget)(PVOID,OP8_ENVELOPE *);
    BOOLEAN (*current)(PVOID,ULONG64);
    VOID (*finish)(PVOID,BOOLEAN);
    BOOLEAN (*observe)(PVOID,ULONG,ULONG64 *);
    BOOLEAN (*change)(PVOID,ULONG,ULONG64);
    /* For branches: a private AP vote in a mapped page already owned by this
     * provider. A shared bit or read-only _CRS is never a writable lease. */
    BOOLEAN (*branch)(PVOID,ULONG,PHYSICAL_ADDRESS *,volatile ULONG **,BOOLEAN *);
    BOOLEAN (*commitBranch)(PVOID,ULONG,ULONG);
    BOOLEAN (*quiescent)(PVOID,ULONG);
    BOOLEAN (*reset)(PVOID,BOOLEAN);
    BOOLEAN (*ready)(PVOID);
} OP8_KONA_PORT;
BOOLEAN Op8KonaAttach(const OP8_KONA_PORT *);
BOOLEAN Op8KonaDetach(ULONG64);
BOOLEAN Op8KonaRecover(ULONG64);
ULONG Op8MmcxClient(ULONG client,ULONG level);
BOOLEAN Op8MmcxRead(ULONG client,ULONG *level);
VOID Op8MmcxStop(VOID);
