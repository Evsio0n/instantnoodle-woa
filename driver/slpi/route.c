/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_slpi_boot.c). Modified 2026-12-02 to 2026-12-18; see
 * NOTICE.md and ../adsp/LICENSE-APSL-2.0.txt. */
/* Map FastRPC stream 0x541 with IOVA = PA. EL2 only verifies the firmware route.
 * At EL1 serialize allocation with the other DSP driver and use a free bank in 57..62
 * with SCTLR.M clear. Record the selected slot and bank in the service key. */
#include "op8slpi.h"
#include "boot.h"
#include "../common/op8route.h"

#define SMMU_SMR  0x800u
#define SMMU_S2CR 0xc00u

static ULONG RouteSlot = ~0u, RouteBank;

static BOOLEAN AssignSdspRoute(VOID)
{
    volatile UCHAR *g = MapRw(SMMU_PHYS, 0x2000);
    if (!g)
        return FALSE;
    ULONG scr0 = ReadReg(g, 0), idr0 = ReadReg(g, 0x20), idr1 = ReadReg(g, 0x24);
    ULONG groups = idr0 & 0xff, banks = idr1 & 0xff, page = (idr1 & 1u << 31) ? 0x10000 : 0x1000;
    LogPrint("smmu: scr0 %#lx idr0 %#lx idr1 %#lx: %lu groups, %lu banks, page %#lx\n", scr0, idr0, idr1, groups, banks,
             page);
    if (idr0 == 0xffffffff || !(idr0 & 1u << 27) || (scr0 & 1u << 3) || !groups || groups > 128 || banks < 63) {
        MmUnmapIoSpace((PVOID)g, 0x2000);
        return FALSE;
    }
    LONG slot = -1;
    for (LONG i = (LONG)groups - 1; i >= 0; i--) {
        ULONG smr = ReadReg(g, SMMU_SMR + 4 * i);
        if (!(smr & 1u << 31)) {
            if (slot < 0)
                slot = i;
            continue;
        }
        ULONG id = smr & 0x7fff, mask = smr >> 16 & 0x7fff;
        if (((id ^ SDSP_SID) & ~mask & 0x7fff) == 0) {
            LogPrint("smmu: slot %ld already matches 0x541 (smr %#lx s2cr %#lx)\n", i, smr,
                     ReadReg(g, SMMU_S2CR + 4 * i));
            MmUnmapIoSpace((PVOID)g, 0x2000);
            return FALSE;
        }
    }
    MmUnmapIoSpace((PVOID)g, 0x2000);
    if (slot < 0)
        return FALSE;
    SIZE_T span = (SIZE_T)page * (2u << (idr1 >> 28 & 7)) * 2; /* global space + context banks */
    volatile UCHAR *m = MapRw(SMMU_PHYS, span);
    if (!m)
        return FALSE;
    ULONG cb = 0;
    for (ULONG c = 62; c >= 57 && !cb; c--) {
        if (ReadReg(m, page + 4 * c) != 0)
            continue; /* GR1 CBAR not at reset */
        BOOLEAN routed = FALSE;
        for (ULONG i = 0; i < groups && !routed; i++)
            routed = (ReadReg(m, SMMU_SMR + 4 * i) & 1u << 31) && (ReadReg(m, SMMU_S2CR + 4 * i) & 0x300ff) == c;
        if (!routed)
            cb = c;
    }
    if (!cb) {
        LogPrint("smmu: no free bank in 57..62\n");
        MmUnmapIoSpace((PVOID)m, span);
        return FALSE;
    }
    ULONG cbregs = page * (2u << (idr1 >> 28 & 7)) + page * cb;
    WriteReg(m, cbregs,
             2u << 22 | 1u << 20 | 0xfu << 16); /* SCTLR: M 0, bypass attributes Normal WB, inner shareable */
    WriteReg(m, page + 4 * cb, 1u << 16);       /* GR1 CBAR: S1 translate, S2 bypass */
    WriteReg(m, SMMU_S2CR + 4 * slot, cb);      /* translate through that bank */
    WriteReg(m, SMMU_SMR + 4 * slot, 1u << 31 | SDSP_SID);
    __asm__ volatile("dsb sy; isb" ::: "memory");
    RouteSlot = (ULONG)slot;
    RouteBank = cb;
    LogPrint("smmu: stream 0x541 -> slot %ld (smr %#lx s2cr %#lx) -> bank %lu (cbar %#lx sctlr %#lx fsr %#lx)\n", slot,
             ReadReg(m, SMMU_SMR + 4 * slot), ReadReg(m, SMMU_S2CR + 4 * slot), cb, ReadReg(m, page + 4 * cb),
             ReadReg(m, cbregs), ReadReg(m, cbregs + 0x58));
    SaveValue(L"SdspSlot", (ULONG)slot);
    SaveValue(L"SdspBank", cb);
    MmUnmapIoSpace((PVOID)m, span);
    return TRUE;
}

static BOOLEAN RouteSdspEl2(VOID)
{
    OP8_ROUTE_INFO r;
    BOOLEAN ok = Op8RouteEl2Verify(SDSP_SID, &r);
    LogPrint(
        "[%6lu ms] smmu (EL2, verify only): stream %#x: %s (why %lu): SMR[%ld] %#lx S2CR %#lx type %ld bank %ld; %lu matching, "
        "%lu groups, %lu banks, sCR0 %#lx\n",
        ElapsedMs(), SDSP_SID, Op8RouteWhy(r.Why), r.Why, (LONG)r.Slot, r.Smr, r.S2cr, (LONG)r.Type, (LONG)r.Bank,
        r.Matches, r.Groups, r.Banks, r.Scr0);
    SaveValue(L"SdspRouteWhy", r.Why);
    if (!ok) {
        LogPrint(
            "[%6lu ms] smmu (EL2): no firmware route for stream %#x (Op8El2Dxe --el2-dsp-streams bit 3): FastRPC not started\n",
            ElapsedMs(), SDSP_SID);
        LogFlush();
        return FALSE;
    }
    RouteSlot = r.Slot;
    RouteBank = r.Type == 0 ? r.Bank : 0; /* bypass type: no bank of its own */
    SaveValue(L"SdspSlot", RouteSlot);
    SaveValue(L"SdspBank", RouteBank);
    return TRUE;
}

BOOLEAN RouteSdsp(VOID)
{
    if (El2Path)
        return RouteSdspEl2();
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\BaseNamedObjects\\OP8SmmuRouteV1");
    HANDLE handle = NULL;
    PKEVENT gate = IoCreateSynchronizationEvent(&name, &handle);
    if (!gate)
        return FALSE;
    LARGE_INTEGER limit;
    limit.QuadPart = -900000000LL;
    BOOLEAN ok = FALSE;
    if (KeWaitForSingleObject(gate, Executive, KernelMode, FALSE, &limit) == STATUS_SUCCESS) {
        ok = AssignSdspRoute();
        KeSetEvent(gate, IO_NO_INCREMENT, FALSE);
    }
    ZwClose(handle);
    return ok;
}
