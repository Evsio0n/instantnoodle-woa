/* SPDX-License-Identifier: MIT */
/* Read-only check of a firmware route for a 15-bit APPS SMMU stream ID. */
#ifndef OP8_ROUTE_H
#define OP8_ROUTE_H

#include <ntddk.h>

#define OP8_ROUTE_SMMU_PHYS     0x15000000ULL   /* APPS SMMU, GR0 */

#define OP8_ROUTE_OK            0u
#define OP8_ROUTE_NO_MAP        1u              /* MmMapIoSpaceEx of GR0 failed */
#define OP8_ROUTE_BAD_SMMU      2u              /* sIDR0 all ones, no stream matching, extended IDs on, or no groups */
#define OP8_ROUTE_NONE          3u              /* no valid SMR matches the stream */
#define OP8_ROUTE_CONFLICT      4u              /* more than one valid SMR matches (stream-match conflict) */
#define OP8_ROUTE_NOT_ROUTED    5u              /* the matching SMR's S2CR is TYPE fault/reserved, or its bank >= NUMCB */

typedef struct _OP8_ROUTE_INFO {
    ULONG Why;          /* OP8_ROUTE_* */
    ULONG Slot;         /* SMR index of the (first) match, 0xFFFFFFFF if none */
    ULONG Smr;          /* its SMR value */
    ULONG S2cr;         /* its S2CR value */
    ULONG Type;         /* S2CR TYPE [17:16] (0 translate, 1 bypass, 2 fault); decoded only for a single match, else 0xFFFFFFFF */
    ULONG Bank;         /* S2CR CBNDX [7:0] for a single TYPE 0 match, else 0xFFFFFFFF */
    ULONG Matches;      /* valid SMRs that match the stream */
    ULONG Groups;       /* sIDR0.NUMSMRG */
    ULONG Banks;        /* sIDR1.NUMCB */
    ULONG Scr0, Idr0, Idr1;
} OP8_ROUTE_INFO;

/* Optional info describes the first match and the reason for rejection, if any. */
BOOLEAN Op8RouteEl2Verify(ULONG sid, OP8_ROUTE_INFO *info);
const char *Op8RouteWhy(ULONG why);

#endif /* OP8_ROUTE_H */
