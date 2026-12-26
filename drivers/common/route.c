/* SPDX-License-Identifier: MIT */
/*
 * Check the EL2 firmware's APPS SMMU routes (firmware/Op8Pkg/Drivers/Op8El2Dxe/StreamRoutes.c).
 * Read GR0 only. A single matching SMR must route the stream through a valid
 * context bank or bypass translation. Multiple matches are a conflict.
 */
#include "route.h"

const char *Op8RouteWhy(ULONG why)
{
    switch (why) {
    case OP8_ROUTE_OK:
        return "route present";
    case OP8_ROUTE_NO_MAP:
        return "SMMU GR0 not mappable";
    case OP8_ROUTE_BAD_SMMU:
        return "unexpected SMMU ID/configuration";
    case OP8_ROUTE_NONE:
        return "no valid SMR matches the stream";
    case OP8_ROUTE_CONFLICT:
        return "more than one valid SMR matches the stream";
    case OP8_ROUTE_NOT_ROUTED:
        return "the matching SMR's S2CR does not route it";
    default:
        return "?";
    }
}

BOOLEAN Op8RouteEl2Verify(ULONG sid, OP8_ROUTE_INFO *info)
{
    OP8_ROUTE_INFO r;
    PHYSICAL_ADDRESS pa;
    volatile UCHAR *g;
    ULONG i;

    RtlZeroMemory(&r, sizeof(r));
    r.Slot = 0xFFFFFFFFu;
    r.Bank = 0xFFFFFFFFu;
    r.Type = 0xFFFFFFFFu;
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
            r.Why =
                OP8_ROUTE_BAD_SMMU; /* unreadable sIDR0, sIDR0.SMS clear, sCR0.EXIDENABLE set (other SMR format) or no stream groups */
        } else {
            for (i = 0; i < r.Groups; i++) { /* NUMSMRG <= 255: SMRs end below +0xC00, S2CRs below +0x1000 */
                ULONG smr = READ_REGISTER_ULONG((volatile ULONG *)(g + 0x800 + 4 * i)), id = smr & 0x7fff,
                      mask = smr >> 16 & 0x7fff;
                if (!(smr & 1u << 31) || ((id ^ sid) & ~mask & 0x7fff) != 0)
                    continue;
                if (r.Matches++ == 0) {
                    r.Slot = i;
                    r.Smr = smr;
                    r.S2cr = READ_REGISTER_ULONG((volatile ULONG *)(g + 0xc00 + 4 * i));
                }
            }
            if (!r.Matches)
                r.Why = OP8_ROUTE_NONE;
            else if (r.Matches > 1)
                r.Why = OP8_ROUTE_CONFLICT;
            else {
                r.Type = r.S2cr >> 16 & 3;
                if (r.Type == 0)
                    r.Bank = r.S2cr & 0xff;
                r.Why = (r.Type == 1 || (r.Type == 0 && r.Bank < r.Banks)) ? OP8_ROUTE_OK : OP8_ROUTE_NOT_ROUTED;
            }
        }
        MmUnmapIoSpace((PVOID)g, 0x1000);
    }
    if (info)
        *info = r;
    return r.Why == OP8_ROUTE_OK;
}
