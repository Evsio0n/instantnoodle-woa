/** @file
  Smmu.c: the APPS SMMU work at EL2: QHEE's UFS stream-match entry dropped
  before the first driver (QheeEl2SmmuPrepare) and QHEE's entries dropped at
  ExitBootServices (QheeEl2SmmuHandoff); the record clean helper.

  Moved verbatim from Mu_Basecore MdeModulePkg/Core/Dxe/Dispatcher/Dispatcher.c
  (開發記錄, 重構計畫, 2026-12-11) with its
  comments, which follow unchanged (they still say "Dispatcher.c",
  "CoreDispatcher", "DxeMain.c" and "stays 0 here; build-desktop.py ... sets
  it in its staged copy" where they did).  What the move changed:
    - QheeEl2SmmuPrepare is called from Op8El2DxeEntryPoint (Op8El2Dxe runs
      right after PcdDxe in APRIORI, before HALIOMMUDxe and UfsDxe) instead of
      when CoreDispatcher started; still once.  Its EL1 branch jumped to a
      "PublishQhe2:" label that registered the QHE2 notify; that registration
      is QheeEl2Qhe2Register (Qhe2.c), which the entry point calls right
      after this function at EL1 and at EL2, so the label is gone and the
      EL1 branch returns.
    - QheeEl2SmmuHandoff ends after its own record; the calls it ended with
      are in Op8El2Dxe.c's EbsLast callback (DxeCore hook H4, which runs
      right where DxeMain.c called this function), same order, EL2 only.
    - QheeAtEl2 is gone: Op8Lib Op8IsEl2 is the same test.  QheeSmmuClean is
      no longer STATIC (the other files use it).  QHEE_SMMU_GR0 and
      QHEE_SMMU_MAX_SMR moved to Op8El2Internal.h.
    - Record addresses and magics use their Op8Records.h names (same
      values): OP8_REC_SMMUE0_*, OP8_REC_SMMUEBS_*.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

//
// EL2 Windows boot, 2026-12-09.  QHEE leaves its own APPS SMMU stream-match
// entries in the hardware.  At EL1 QHEE traps the UEFI's SMMU programming and
// merges it; at EL2 nothing does, so when UfsDriver.efi had HALIOMMU attach an
// IOMMU domain for UFS (SID 0xE0) a second SMR matched the same stream and the
// first UFS DMA raised a stream match conflict.  TZ log of run-el2win
// 20261209-180424: "APPS_TCU 80000004 0 b2dfd000 0 e000e0" (sGFSR MULTI|SMCF,
// SID 0xE0), then "A1NOC 104 1f 1c4", then the 900E.
//
// Before the first driver runs, at EL2 only: record the stream-match table at
// DRAM 0xC0001600 (inside the 900E TRACE.BIN window) and invalidate the
// leftover SMRs that match SID 0xE0, so HALIOMMU's entry is the only one.
//   0xC0001600 magic 0x534D4D5545304531, sCR0, sIDR0, sIDR1, NUMSMRG,
//              invalidated count, first invalidated index, 0
//   0xC0001640 SMR[0..159] (u32), 0xC00018C0 S2CR[0..159] (u32), as found
// (el2b had 128 slots here; the hardware has 150 SMRs, so it is now 160.)
//
// el2c, same day.  el2b got past UFS and into Windows, then bugchecked 0x7E in
// qcsmmu8250.sys+0xbe58 (minidump 120926-20578-01): at driver start the SMMU
// driver walks every valid SMR and files it under the context bank its S2CR
// names, in a table of 64 banks.  SMR 109 (SID 0x180B, S2CR 0x3000034B) names
// bank 75, a bank QHEE uses for a remote processor; the list head there was
// never set (0x1) and the insert faulted.  Its range check compares the bank of
// the previous entry, so it does not stop this.  Under QHEE the driver only
// sees what the UEFI programmed.  So at ExitBootServices (QheeEl2SmmuHandoff,
// called from CoreExitBootServices) every SMR that is still QHEE's (same SMR
// and S2CR as in the table above) or names bank 64 or higher is invalidated,
// and unmatched streams are set to bypass (sCR0.USFCFG = 0; since el2i the
// display SMRs are dropped only after that, see QheeEl2SmmuHandoff) so the display
// scanout and anything else QHEE had mapped keep running untranslated, as on
// Linux booted at EL2.  Record:
//   0xC0001B40 magic 0x534D4D5545425331, sCR0 before, sCR0 after, NUMSMRG,
//              kept, dropped as QHEE's, dropped for bank >= 64, table seen
//   0xC0001B80 dropped bitmap (3 x u64), 0xC0001B98 kept bitmap (3 x u64)
//
// QHEE_SMMU_GR0 0x15000000ULL: Op8El2Internal.h (UsbSid0.c uses it too)
#define QHEE_SMMU_UFS_SID       0xE0U
#define QHEE_SMMU_MDSS_SID      0x820U      // display (MDP) stream, dropped last
// QHEE_SMMU_MAX_SMR 160U: Op8El2Internal.h (= OP8_SMMU_MAX_SMR; UsbSid0.c uses it too)
#define QHEE_SMMU_DRIVER_CBS    64U

STATIC BOOLEAN  mQheeSmmuPrepared = FALSE;

VOID
QheeSmmuClean (
  IN UINT64  Start,
  IN UINT64  End
  )
{
  UINT64  Line;

  for (Line = Start; Line < End; Line += 64) {
    __asm__ volatile ("dc civac, %0" :: "r" (Line) : "memory");
  }

  __asm__ volatile ("dsb sy" ::: "memory");
}

VOID
QheeEl2SmmuPrepare (
  VOID
  )
{
  volatile UINT32  *Gr0;
  volatile UINT64  *Rec;
  volatile UINT32  *Tab;
  UINT32           Num;
  UINT32           Index;
  UINT32           Smr;
  UINT32           Killed;

  if (mQheeSmmuPrepared) {
    return;
  }

  mQheeSmmuPrepared = TRUE;

  if (!Op8IsEl2 ()) {
    //
    // Classification build: still install QHE2 so the boot can be classified.
    // The SMMU work below is EL2-only, so skip it.
    //
    return;                                 // : Op8El2DxeEntryPoint then registers QHE2 (Qhe2.c)
  }

  Gr0 = (volatile UINT32 *)(UINTN)QHEE_SMMU_GR0;
  Rec = (volatile UINT64 *)(UINTN)OP8_REC_SMMUE0_BASE;
  Tab = (volatile UINT32 *)(UINTN)OP8_REC_SMMUE0_SMR;

  Num = Gr0[0x20 / 4] & 0xFF;               // sIDR0.NUMSMRG
  if (Num > QHEE_SMMU_MAX_SMR) {
    Num = QHEE_SMMU_MAX_SMR;
  }

  Rec[0] = OP8_REC_SMMUE0_MAGIC64;
  Rec[1] = Gr0[0x00 / 4];                   // sCR0
  Rec[2] = Gr0[0x20 / 4];                   // sIDR0
  Rec[3] = Gr0[0x24 / 4];                   // sIDR1
  Rec[4] = Num;
  Rec[6] = 0xFFFFFFFFULL;

  Killed = 0;
  for (Index = 0; Index < QHEE_SMMU_MAX_SMR; Index++) {
    Tab[Index]                     = (Index < Num) ? Gr0[(0x800 / 4) + Index] : 0;
    Tab[QHEE_SMMU_MAX_SMR + Index] = (Index < Num) ? Gr0[(0xC00 / 4) + Index] : 0;
  }

  for (Index = 0; Index < Num; Index++) {
    Smr = Gr0[(0x800 / 4) + Index];
    if (((Smr & 0x80000000U) != 0) &&
        ((((Smr & 0xFFFFU) ^ QHEE_SMMU_UFS_SID) & ~((Smr >> 16) & 0x7FFFU) & 0x7FFFU) == 0))
    {
      Gr0[(0x800 / 4) + Index] = Smr & ~0x80000000U;
      __asm__ volatile ("dsb sy" ::: "memory");
      if (Killed == 0) {
        Rec[6] = Index;
      }

      Killed++;
    }
  }

  Rec[5] = Killed;
  QheeSmmuClean (OP8_REC_SMMUE0_BASE, OP8_REC_SMMUE0_BASE + OP8_REC_SMMUE0_SIZE);
}

VOID
QheeEl2SmmuHandoff (
  VOID
  )
{
  volatile UINT32  *Gr0;
  volatile UINT64  *Rec;
  volatile UINT32  *Tab;
  volatile UINT64  *Hdr;
  UINT32           Num;
  UINT32           Index;
  UINT32           Smr;
  UINT32           S2cr;
  UINT32           Scr0;
  BOOLEAN          Seen;
  BOOLEAN          Qhee;
  BOOLEAN          HighCb;
  UINT64           Kept;
  UINT64           DropQhee;
  UINT64           DropHigh;
  UINT64           Display[3];

  if (!Op8IsEl2 ()) {
    return;
  }

  Display[0] = 0;
  Display[1] = 0;
  Display[2] = 0;
  Gr0 = (volatile UINT32 *)(UINTN)QHEE_SMMU_GR0;
  Rec = (volatile UINT64 *)(UINTN)OP8_REC_SMMUE0_BASE;
  Tab = (volatile UINT32 *)(UINTN)OP8_REC_SMMUE0_SMR;
  Hdr = (volatile UINT64 *)(UINTN)OP8_REC_SMMUEBS_BASE;

  Seen = (BOOLEAN)(Rec[0] == OP8_REC_SMMUE0_MAGIC64);
  Num  = Gr0[0x20 / 4] & 0xFF;
  if (Num > QHEE_SMMU_MAX_SMR) {
    Num = QHEE_SMMU_MAX_SMR;
  }

  for (Index = 0; Index < 14; Index++) {
    Hdr[Index] = 0;
  }

  Hdr[0] = OP8_REC_SMMUEBS_MAGIC64;
  Hdr[1] = Gr0[0x00 / 4];

  //
  // el2h/el2i (2026-12-09): the display stream must not see a window with its
  // SMR gone while unmatched streams still fault.  el2g cleared USFCFG after
  // this loop; on the 22:10 boot (run-el2g2-20261209-221101) the record
  // stopped right after SMR 6 (SID 0x820 mask 0x402, the display, S2CR CB 5)
  // was dropped, and TZ logged "MMSS_NOC 3105 ff 90 1004 9c305e00" and
  // "APPS_TCU 80000002 0 9c305e00 4 8200820 0 2a0406": an unidentified-stream
  // fault for SID 0x820 reading the UEFI framebuffer at 0x9C305E00 while sCR0
  // still had USFCFG set, then the 900E.  The MDP was still scanning out the
  // boot screen.  el2f and el2g (13:08Z) got through this window.
  // el2h cleared USFCFG before the loop instead: two boots (14:27Z, 14:36Z)
  // both reset to the daily system about 35 s after the RAM boot, around this
  // point, with no 900E.  So el2i keeps the el2g order for every other SMR
  // (USFCFG still set while they go) and only holds the display entries back:
  // USFCFG is cleared, then the display SMRs are dropped.
  //
  Kept     = 0;
  DropQhee = 0;
  DropHigh = 0;
  for (Index = 0; Index < Num; Index++) {
    Smr = Gr0[(0x800 / 4) + Index];
    if ((Smr & 0x80000000U) == 0) {
      continue;
    }

    S2cr   = Gr0[(0xC00 / 4) + Index];
    Qhee   = (BOOLEAN)(Seen && (Tab[Index] == Smr) && (Tab[QHEE_SMMU_MAX_SMR + Index] == S2cr));
    HighCb = (BOOLEAN)((((S2cr >> 16) & 3) == 0) && ((S2cr & 0xFF) >= QHEE_SMMU_DRIVER_CBS));
    if (Qhee || HighCb) {
      if ((((Smr & 0x7FFFU) ^ QHEE_SMMU_MDSS_SID) & ~((Smr >> 16) & 0x7FFFU) & 0x7FFFU) == 0) {
        Display[Index / 64] |= 1ULL << (Index % 64);
        Hdr[8 + Index / 64] |= 1ULL << (Index % 64);
        DropQhee += Qhee ? 1 : 0;
        DropHigh += Qhee ? 0 : 1;
        continue;
      }

      Gr0[(0x800 / 4) + Index] = Smr & ~0x80000000U;
      Hdr[8 + Index / 64] |= 1ULL << (Index % 64);
      if (Qhee) {
        DropQhee++;
      } else {
        DropHigh++;
      }
    } else {
      Hdr[11 + Index / 64] |= 1ULL << (Index % 64);
      Kept++;
    }
  }

  __asm__ volatile ("dsb sy" ::: "memory");

  Scr0 = Gr0[0x00 / 4];
  if ((Scr0 & (1U << 10)) != 0) {           // USFCFG: unmatched streams fault
    Gr0[0x00 / 4] = Scr0 & ~(1U << 10);
    __asm__ volatile ("dsb sy" ::: "memory");
  }

  for (Index = 0; Index < Num; Index++) {   // display SMRs last, now bypass
    if ((Display[Index / 64] & (1ULL << (Index % 64))) != 0) {
      Gr0[(0x800 / 4) + Index] = Gr0[(0x800 / 4) + Index] & ~0x80000000U;
    }
  }

  __asm__ volatile ("dsb sy" ::: "memory");

  Hdr[2] = Gr0[0x00 / 4];
  Hdr[3] = Num;
  Hdr[4] = Kept;
  Hdr[5] = DropQhee;
  Hdr[6] = DropHigh;
  Hdr[7] = Seen;
  QheeSmmuClean (0xC0001B40ULL, 0xC0001BC0ULL);

  //
  // : the calls that followed here (QheeEl2GpuSmmuRecord ...
  // QheeEl2PublishQhe2) are made by Op8El2Dxe.c's EbsLast callback right after
  // this function returns, in the same order and also at EL2 only.
  //
}
