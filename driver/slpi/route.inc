/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_slpi_boot.c). Modified 2026-12-02 to 2026-12-15; see NOTICE.md and ../adsp/LICENSE-APSL-2.0.txt. */
/* op8slpi: give the SDSP FastRPC session stream 0x541 a way into memory, the way Pcie0Hold.c does for PCIe0.
   The apps SMMU (0x15000000) is qcsmmu's; the hypervisor refuses a bypass S2CR, so a free context bank emulates
   bypass (CBAR S1-translate/S2-bypass, SCTLR.M = 0 with forced Normal WB inner-shareable attributes, 0x9F0000).
   The bank must stay below 64 (qcsmmu's imported-SMR table); 63 is PCIe0's, so the highest free one in 57..62 is
   taken. One SMR (0x541, mask 0) in a free slot from the top. IOVA = PA: FastRPC pages must lie in
   [0x80000000, 0xF8000000) (hk_fastrpc_iova_valid) and the session id rides in address bits 32 and up.
   12-11 (iteration 38, EL2 only; plan "routes are built by firmware from generated data; drivers only
   verify at EL2; EL1 unchanged"): when our firmware owns EL2 (el2.inc El2Path, ACPI QHE2 CurrentEL 0x8) the route of
   0x541 is the firmware's (Mu Op8Pkg Op8El2Dxe StreamRoutes.c, --el2-dsp-streams bit 3, the device tree's SLPI
   FastRPC streams 0x541-0x543, bypass bank 61). RouteSdsp then only checks that it exists with the shared helper
   ../common/op8route.h (register reads only): no SMMU write and no OP8SmmuRouteV1 gate (nothing is assigned), like
   op8adsp's RouteAudioEl2 (iteration 37). New REG_DWORD SdspRouteWhy = Op8RouteEl2Verify's reason (0 = present);
   SdspSlot / SdspBank are the firmware entry's. A missing route logs why and flushes the log (then Fail(20) as before).
   At EL1 RouteSdspEl2 is never called and RouteSdsp / AssignSdspRoute are as before. */
#define SMMU_SMR        0x800u
#define SMMU_S2CR       0xc00u
#define SDSP_SID        0x541u

static ULONG RouteSlot = ~0u, RouteBank;

static BOOLEAN AssignSdspRoute(VOID)
{
    volatile UCHAR *g = MapRw(SMMU_PHYS, 0x2000);
    if (!g) return FALSE;
    ULONG scr0 = Rd(g, 0), idr0 = Rd(g, 0x20), idr1 = Rd(g, 0x24);
    ULONG groups = idr0 & 0xff, banks = idr1 & 0xff, page = (idr1 & 1u << 31) ? 0x10000 : 0x1000;
    Say("smmu: scr0 %#lx idr0 %#lx idr1 %#lx: %lu groups, %lu banks, page %#lx\n", scr0, idr0, idr1, groups, banks, page);
    if (idr0 == 0xffffffff || !(idr0 & 1u << 27) || (scr0 & 1u << 3) || !groups || groups > 128 || banks < 63) {
        MmUnmapIoSpace((PVOID)g, 0x2000); return FALSE;
    }
    LONG slot = -1;
    for (LONG i = (LONG)groups - 1; i >= 0; i--) {
        ULONG smr = Rd(g, SMMU_SMR + 4 * i);
        if (!(smr & 1u << 31)) { if (slot < 0) slot = i; continue; }
        ULONG id = smr & 0x7fff, mask = smr >> 16 & 0x7fff;
        if (((id ^ SDSP_SID) & ~mask & 0x7fff) == 0) {
            Say("smmu: slot %ld already matches 0x541 (smr %#lx s2cr %#lx)\n", i, smr, Rd(g, SMMU_S2CR + 4 * i));
            MmUnmapIoSpace((PVOID)g, 0x2000); return FALSE;
        }
    }
    MmUnmapIoSpace((PVOID)g, 0x2000);
    if (slot < 0) return FALSE;
    SIZE_T span = (SIZE_T)page * (2u << (idr1 >> 28 & 7)) * 2;   /* global space + context banks */
    volatile UCHAR *m = MapRw(SMMU_PHYS, span);
    if (!m) return FALSE;
    ULONG cb = 0;
    for (ULONG c = 62; c >= 57 && !cb; c--) {
        if (Rd(m, page + 4 * c) != 0) continue;   /* GR1 CBAR not at reset */
        BOOLEAN routed = FALSE;
        for (ULONG i = 0; i < groups && !routed; i++)
            routed = (Rd(m, SMMU_SMR + 4 * i) & 1u << 31) && (Rd(m, SMMU_S2CR + 4 * i) & 0x300ff) == c;
        if (!routed) cb = c;
    }
    if (!cb) { Say("smmu: no free bank in 57..62\n"); MmUnmapIoSpace((PVOID)m, span); return FALSE; }
    ULONG cbregs = page * (2u << (idr1 >> 28 & 7)) + page * cb;
    Wr(m, cbregs, 2u << 22 | 1u << 20 | 0xfu << 16);   /* SCTLR: M 0, bypass attributes Normal WB, inner shareable */
    Wr(m, page + 4 * cb, 1u << 16);                     /* GR1 CBAR: S1 translate, S2 bypass */
    Wr(m, SMMU_S2CR + 4 * slot, cb);                    /* translate through that bank */
    Wr(m, SMMU_SMR + 4 * slot, 1u << 31 | SDSP_SID);
    __asm__ volatile("dsb sy; isb" ::: "memory");
    RouteSlot = (ULONG)slot; RouteBank = cb;
    Say("smmu: stream 0x541 -> slot %ld (smr %#lx s2cr %#lx) -> bank %lu (cbar %#lx sctlr %#lx fsr %#lx)\n", slot,
        Rd(m, SMMU_SMR + 4 * slot), Rd(m, SMMU_S2CR + 4 * slot), cb, Rd(m, page + 4 * cb), Rd(m, cbregs), Rd(m, cbregs + 0x58));
    Put(L"SdspSlot", (ULONG)slot); Put(L"SdspBank", cb);
    MmUnmapIoSpace((PVOID)m, span);
    return TRUE;
}

/* iteration 38: EL2 only, the firmware's route of 0x541 is checked, never written (header above) */
static BOOLEAN RouteSdspEl2(VOID)
{
    OP8_ROUTE_INFO r;
    BOOLEAN ok = Op8RouteEl2Verify(SDSP_SID, &r);
    Say("[%6lu ms] smmu (EL2, verify only): stream %#x: %s (why %lu): SMR[%ld] %#lx S2CR %#lx type %ld bank %ld; %lu matching, "
        "%lu groups, %lu banks, sCR0 %#lx\n", Ms(), SDSP_SID, Op8RouteWhy(r.Why), r.Why, (LONG)r.Slot, r.Smr, r.S2cr,
        (LONG)r.Type, (LONG)r.Bank, r.Matches, r.Groups, r.Banks, r.Scr0);
    Put(L"SdspRouteWhy", r.Why);
    if (!ok) {
        Say("[%6lu ms] smmu (EL2): no firmware route for stream %#x (Op8El2Dxe --el2-dsp-streams bit 3): FastRPC not started\n", Ms(), SDSP_SID);
        LogFlush();
        return FALSE;
    }
    RouteSlot = r.Slot; RouteBank = r.Type == 0 ? r.Bank : 0;   /* bypass type: no bank of its own */
    Put(L"SdspSlot", RouteSlot); Put(L"SdspBank", RouteBank);
    return TRUE;
}

static BOOLEAN RouteSdsp(VOID)
{
    if (El2Path) return RouteSdspEl2();   /* iteration 38: EL2 only, the firmware's route is checked, never written */
#ifdef OP8_QRTR_EDGE
    UNICODE_STRING name=RTL_CONSTANT_STRING(L"\\BaseNamedObjects\\OP8SmmuRouteV1");
    HANDLE handle=NULL;
    PKEVENT gate=IoCreateSynchronizationEvent(&name,&handle);
    if(!gate)return FALSE;
    LARGE_INTEGER limit;limit.QuadPart=-900000000LL;
    BOOLEAN ok=FALSE;
    if(KeWaitForSingleObject(gate,Executive,KernelMode,FALSE,&limit)==STATUS_SUCCESS) {
        ok=AssignSdspRoute(); KeSetEvent(gate,IO_NO_INCREMENT,FALSE);
    }
    ZwClose(handle);return ok;
#else
    return AssignSdspRoute();
#endif
}
