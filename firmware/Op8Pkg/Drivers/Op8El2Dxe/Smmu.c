/** @file
  Smmu.c: the APPS SMMU at EL2.  QheeEl2SmmuPrepare drops QHEE's UFS entry before
  the first driver; QheeEl2SmmuHandoff drops the rest at ExitBootServices.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

// QHEE leaves its own stream-match entries in the APPS SMMU.  At EL1 it traps the
// firmware's SMMU programming and merges it; at EL2 nothing does.
//
// Before the first driver: when UfsDriver.efi has HALIOMMU attach a domain for
// UFS (SID 0xE0), a second SMR would match the same stream, and the first UFS DMA
// would raise a stream match conflict.  So record the stream-match table at DRAM
// 0xC0001600 (inside the 900E window) and invalidate the leftover SMRs that match
// SID 0xE0:
//   0xC0001600 magic 0x534D4D5545304531, sCR0, sIDR0, sIDR1, NUMSMRG,
//              invalidated count, first invalidated index, 0
//   0xC0001640 SMR[0..159] (u32), 0xC00018C0 S2CR[0..159] (u32), as found
// The hardware has 150 SMRs.
//
// At ExitBootServices: qcsmmu8250 walks every valid SMR when it starts and files
// it under the context bank its S2CR names, in a table of 64 banks.  QHEE's
// entries for the remote processors name banks above that, and the driver then
// faults.  So every SMR that is still QHEE's (same SMR and S2CR as in the table
// above) or names bank 64 or higher is invalidated, and unmatched streams are set
// to bypass (sCR0.USFCFG = 0): the display scanout and everything else QHEE had
// mapped keep running untranslated, as on Linux booted at EL2.
//   0xC0001B40 magic 0x534D4D5545425331, sCR0 before, sCR0 after, NUMSMRG,
//              kept, dropped as QHEE's, dropped for bank >= 64, table seen
//   0xC0001B80 dropped bitmap (3 x u64), 0xC0001B98 kept bitmap (3 x u64)
#define QHEE_SMMU_UFS_SID       0xE0U
#define QHEE_SMMU_MDSS_SID      0x820U      // display (MDP) stream, dropped last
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
    // The SMMU work below is for EL2 only.
    //
    return;                                 // Op8El2DxeEntryPoint then registers QHE2 (Qhe2.c)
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
  // The display engine is still scanning out the boot screen, so its stream (SID
  // 0x820, mask 0x402) must never be without an SMR while unmatched streams fault:
  // that ends in a NoC error.  Clearing USFCFG before the whole loop is not the
  // answer, because it reset the phone at this point.  So every other SMR goes
  // first with USFCFG still set, then USFCFG is cleared, then the display SMRs go.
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

  for (Index = 0; Index < Num; Index++) {   // display SMRs last: their stream bypasses by now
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

}
