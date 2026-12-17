/* SPDX-License-Identifier: MIT */
/* op8route.h -- shared, header-only (Windows kernel drivers: op8adsp from iteration 37; op8slpi and op8usb are to
   include it in later iterations): does the firmware's APPS SMMU route for a stream exist?  EL2 only.

   Written 2026-12-11 for the plan "SMMU routes, one owner per
   layer": when our firmware owns EL2 (no Qualcomm hypervisor; the ACPI table QHE2 says so, CurrentEL 0x8), the APPS
   SMMU stream routes our DSP drivers depend on are built by the firmware only, from generated data (Mu-Silicium
   Platforms/OnePlus/Op8Pkg Drivers/Op8El2Dxe/StreamRoutes.c: the DSPs' own streams from QHEE's recorded table, the
   OS-side streams such as the audio DMA stream 0x1801 from the phone's device tree, Op8DtStreams.h).  A driver at EL2
   only checks that the route it needs is there, and stops its own work cleanly when it is not.  At EL1 (under QHEE)
   the drivers keep their own route code (op8adsp stream.inc, op8slpi route.inc); this file is not used there.

   What it touches: the APPS SMMU's global register space 0 (GR0, the 4 KB page at 0x15000000), mapped PAGE_READONLY |
   PAGE_NOCACHE for the call and unmapped before it returns; only READ_REGISTER_ULONG of sCR0 (+0x00), sIDR0 (+0x20),
   sIDR1 (+0x24), SMR[n] (+0x800 + 4n) and S2CR[n] (+0xC00 + 4n).  It never writes an SMMU register.  Callable at
   IRQL <= DISPATCH_LEVEL (MmMapIoSpaceEx).

   Op8RouteEl2Verify(Sid, &Info) is TRUE when exactly one valid SMR matches Sid (the SMR's ID agrees with Sid on every
   bit its MASK does not cover; ARM SMMUv2 stream matching with 15-bit IDs) and that SMR's S2CR routes the stream:
   TYPE 0 (translate) through a context bank below sIDR1.NUMCB, or TYPE 1 (bypass).  Two matching SMRs would be a
   stream-match conflict (the firmware sets sCR0.SMCFCFG), so that is FALSE as well.  Info (may be NULL) says what was
   found, Info->Why why it is FALSE (OP8_ROUTE_*; Op8RouteWhy gives a short text for logs).  Info->Bank is the bank of
   a TYPE 0 route (0xFFFFFFFF for bypass), for read-only fault reads (bank FSR at bank page +0x58). */
#ifndef OP8_ROUTE_H
#define OP8_ROUTE_H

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
    ULONG Type;         /* S2CR TYPE [17:16]: 0 translate, 1 bypass, 2 fault */
    ULONG Bank;         /* S2CR CBNDX [7:0] for TYPE 0, else 0xFFFFFFFF */
    ULONG Matches;      /* valid SMRs that match the stream */
    ULONG Groups;       /* sIDR0.NUMSMRG */
    ULONG Banks;        /* sIDR1.NUMCB */
    ULONG Scr0, Idr0, Idr1;
} OP8_ROUTE_INFO;

static __inline const char *Op8RouteWhy(ULONG why)
{
    switch (why) {
    case OP8_ROUTE_OK:         return "route present";
    case OP8_ROUTE_NO_MAP:     return "SMMU GR0 not mappable";
    case OP8_ROUTE_BAD_SMMU:   return "unexpected SMMU ID/configuration";
    case OP8_ROUTE_NONE:       return "no valid SMR matches the stream";
    case OP8_ROUTE_CONFLICT:   return "more than one valid SMR matches the stream";
    case OP8_ROUTE_NOT_ROUTED: return "the matching SMR's S2CR does not route it";
    default:                   return "?";
    }
}

static __inline BOOLEAN Op8RouteEl2Verify(ULONG sid, OP8_ROUTE_INFO *info)
{
    OP8_ROUTE_INFO r;
    PHYSICAL_ADDRESS pa;
    volatile UCHAR *g;
    ULONG i;

    RtlZeroMemory(&r, sizeof(r));
    r.Slot = 0xFFFFFFFFu; r.Bank = 0xFFFFFFFFu; r.Type = 0xFFFFFFFFu;
    pa.QuadPart = (LONGLONG)OP8_ROUTE_SMMU_PHYS;
    g = (volatile UCHAR *)MmMapIoSpaceEx(pa, 0x1000, PAGE_READONLY | PAGE_NOCACHE);
    if (!g) {
        r.Why = OP8_ROUTE_NO_MAP;
    } else {
        r.Scr0 = READ_REGISTER_ULONG((volatile ULONG *)(g + 0x00));
        r.Idr0 = READ_REGISTER_ULONG((volatile ULONG *)(g + 0x20));
        r.Idr1 = READ_REGISTER_ULONG((volatile ULONG *)(g + 0x24));
        r.Groups = r.Idr0 & 0xff;
        r.Banks = r.Idr1 & 0xff;
        if (r.Idr0 == 0xffffffffu || !(r.Idr0 & 1u << 27) || (r.Scr0 & 1u << 3) || !r.Groups) {
            r.Why = OP8_ROUTE_BAD_SMMU;   /* sIDR0.SMS clear, or sCR0.EXIDENABLE set (other SMR format) */
        } else {
            for (i = 0; i < r.Groups; i++) {   /* NUMSMRG <= 255: SMRs end below +0xC00, S2CRs below +0x1000 */
                ULONG smr = READ_REGISTER_ULONG((volatile ULONG *)(g + 0x800 + 4 * i)), id = smr & 0x7fff, mask = smr >> 16 & 0x7fff;
                if (!(smr & 1u << 31) || ((id ^ sid) & ~mask & 0x7fff) != 0) continue;
                if (r.Matches++ == 0) { r.Slot = i; r.Smr = smr; r.S2cr = READ_REGISTER_ULONG((volatile ULONG *)(g + 0xc00 + 4 * i)); }
            }
            if (!r.Matches) r.Why = OP8_ROUTE_NONE;
            else if (r.Matches > 1) r.Why = OP8_ROUTE_CONFLICT;
            else {
                r.Type = r.S2cr >> 16 & 3;
                if (r.Type == 0) r.Bank = r.S2cr & 0xff;
                r.Why = (r.Type == 1 || (r.Type == 0 && r.Bank < r.Banks)) ? OP8_ROUTE_OK : OP8_ROUTE_NOT_ROUTED;
            }
        }
        MmUnmapIoSpace((PVOID)g, 0x1000);
    }
    if (info) *info = r;
    return r.Why == OP8_ROUTE_OK;
}

#endif /* OP8_ROUTE_H */
