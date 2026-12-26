/**
  Copyright (c) 2011-2012, ARM Limited. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/IoLib.h>
#include <Library/ArmLib.h>
#include <Library/PlatformSecLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/ArmSmmuDetachLib.h>

#include "PlatformRegisters.h"

//
// Temporary: EL1 PSCI comparison run.  Probes PSCI from SEC while QHEE is still
// handling SMCs, then lets the watchdog bite so the answers can be read from a
// 900E dump.  Set back to 0 when this run is over.
//
#ifndef QHEE_EL1_PSCI_PROBE
#define QHEE_EL1_PSCI_PROBE  0
#endif

STATIC
VOID
WdtTrace (
  IN UINT64  Value
  )
{
  *(volatile UINT64 *)(UINTN)0xC0000260ULL = Value;
  __asm__ volatile ("dc civac, %0" :: "r" ((UINT64)(UINTN)0xC0000260ULL) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory");
}

VOID
DisableWatchDogTimer ()
{
  EFI_STATUS                   Status;
  EFI_MEMORY_REGION_DESCRIPTOR ApssRegion;
  UINT64                       Base;
  UINT32                       EnBefore;
  UINT32                       EnAfter;

  ApssRegion.Address = 0;
  ApssRegion.Length  = 0;

  // Locate "APSS_HM" Memory Region
  Status = LocateMemoryRegionByName ("APSS_HM", &ApssRegion);

  // Record what the lookup found: 1 = found, 0 = not found, then the base.
  WdtTrace (Status == EFI_SUCCESS ? 1ULL : 0xE0E0ULL);

  if (EFI_ERROR (Status)) {
    return;
  }

  Base = ApssRegion.Address + APSS_WDT_OFFSET;

  // Snapshot the watchdog registers so a 900E dump shows the real state:
  //   [0] base, [1] WDT_RST, [2] WDT_EN, [3] WDT_BARK, [4] WDT_BITE, [5] WDT_STS
  *(volatile UINT64 *)(UINTN)0xC0000268ULL = Base;
  *(volatile UINT64 *)(UINTN)0xC0000270ULL = MmioRead32 (Base + 0x00);
  EnBefore                                 = MmioRead32 (Base + 0x08);
  *(volatile UINT64 *)(UINTN)0xC0000278ULL = EnBefore;
  *(volatile UINT64 *)(UINTN)0xC0000280ULL = MmioRead32 (Base + 0x0C);
  *(volatile UINT64 *)(UINTN)0xC0000288ULL = MmioRead32 (Base + 0x10);
  *(volatile UINT64 *)(UINTN)0xC0000290ULL = MmioRead32 (Base + 0x14);

  // Disable: clear WDT_EN.
  MmioWrite32 (Base + APSS_WDT_ENABLE_OFFSET, 0x0);
  __asm__ volatile ("dsb sy" ::: "memory");

  EnAfter = MmioRead32 (Base + 0x08);
  *(volatile UINT64 *)(UINTN)0xC0000298ULL = EnAfter;
  *(volatile UINT64 *)(UINTN)0xC00002A0ULL = (EnBefore != 0 || EnAfter != 0) ? 0xBAD2ULL : 0x600DULL;
  __asm__ volatile ("dsb sy" ::: "memory");
}

VOID
QheeEl2Handoff (
  VOID
  );

VOID
QheeEl1PsciProbe (
  VOID
  );

VOID
QheeMarkStage (
  UINT32  Stage
  );

VOID
QheeMarkStageRow (
  UINT32  Row,
  UINT32  Stage
  );

VOID
QheeMarkAuto (
  UINT32  Stage
  );

VOID
PlatformInitialize ()
{
  //
  // Screen progress for the second pass (EL2).  SecMain paints stage 0 before
  // calling us; these continue the same row so the count shows how far
  // PlatformInitialize got.
  //
  QheeMarkAuto (1);

  // Disable WatchDog Timer
  DisableWatchDogTimer ();
  QheeMarkAuto (2);

#if QHEE_EL1_PSCI_PROBE
  QheeEl1PsciProbe ();
#endif

  //
  // EL1 -> EL2 handoff for QHEE.  This must happen here, in SEC, while the EL1
  // MMU is still off; see QheeEl2.c for why.
  //
  //
  // The handoff is only meaningful on the first (EL1) pass; on the EL2 pass it
  // returns immediately by design, so skip the call outright.
  //
  {
    UINT64  Cel;

    __asm__ volatile ("mrs %0, currentel" : "=r" (Cel));
    if ((Cel & 0xC) != 0x8) {
      QheeEl2Handoff ();
      QheeMarkAuto (4);              // handoff returned (EL1 pass only)
    }
    QheeMarkAuto (3);                // handoff decision done
  }


  // Set MDP SIDs
  CONST UINT16 MdpStreams[] = { 0x820, 0x821, 0x822, 0xC20, 0xC21, 0xC22 };

  //
  // The display SMMU detach is an EL1-boot step; on the EL2 pass the SMMU is
  // handed over by the DXE-side QheeEl2Smmu* code instead.
  //
  QheeMarkAuto (5);
  if (ArmReadCurrentEL () != AARCH64_EL2) {
    // Detach IOMMU Domains
    ArmSmmuDetach (MdpStreams, ARRAY_SIZE (MdpStreams));
  }
  QheeMarkAuto (6);
}
