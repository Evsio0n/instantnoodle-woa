/** @file
  UsbSid0.c: re-create UEFI's SID-0 SMMU route for USB kernel debugging at
  the end of ExitBootServices (QHEE_EL2_USB_SID0_ROUTE, 'USBE').

  Moved verbatim from Mu_Basecore MdeModulePkg/Core/Dxe/Dispatcher/Dispatcher.c
  (開發記錄, 重構計畫, 2026-12-11) with its
  comments, which follow unchanged (they still say "Dispatcher.c",
  "CoreDispatcher", "DxeMain.c" and "stays 0 here; build-desktop.py ... sets
  it in its staged copy" where they did).  What the move changed:
    - The QHEE_EL2_* default that stood here ("#ifndef ... #define ... 0")
      is in Op8El2Config.h; build-desktop.py gives the switch to the
      staged Op8El2Dxe compile (build-op8el2.sh -D), no longer to
      Dispatcher.c.  The #error checks kept their place and text.
    - QheeEl2UsbSid0Route is called from Op8El2Dxe.c's EbsLast callback in
      its old place (right after the watchdog arming); no longer STATIC.
    - Record addresses use OP8_REC_USBE_BASE and OP8_REC_SMMUEBS_BASE (same
      values).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

//
// 2026-12-10 (開發記錄, 開發記錄): UEFI's own SID-0 route
// (SMR 3 -> bank 4) is removed before EBS; re-create it here so the USB stream
// (kernel debugging over USB) survives qcsmmu8250 setting USFCFG.
// Iteration 11 (啟動工具 #2152) read in BDS: SMR 3 = 0x80000000 (SID 0, mask 0),
// S2CR 0x00000004, bank 4 SCTLR 0x000000E0 (M 0), CBAR 0x0001F000, TTBR0/TCR 0;
// at EBS the kept SMRs were [5, 7, 102] and none matched SID 0.  The handoff
// clears sCR0.USFCFG, so Windows runs fine until qcsmmu8250 sets it again
// (about EBS+20 s); then the KD transport's DWC3 DMA on SID 0 has no SMR and faults.
// QheeEl2UsbSid0Route runs from QheeEl2SmmuHandoff after the SMR drops, the
// USFCFG clear and the watchdog arming (a stalled access still ends in the
// bite):
//   - any valid SMR (< NUMSMRG) matching SID 0 ((0 ^ ID) & ~MASK == 0): nothing
//     is written (sCR0.SMCFCFG is set: a second match would be a conflict fault);
//   - else the highest invalid SMR index and a free bank, 62 down to 57 (63 is
//     the Wi-Fi bank of Pcie0Hold.c pcie0_stream), whose GR1 CBAR reads
//     0x00020000 (EL2 "unused") and that no valid S2CR names; the bank is set
//     like UEFI's bank 4 (SCTLR 0x000000E0, CBAR 0x0001F000, no TTBR/TCR
//     writes), then S2CR = bank (TYPE translate), then SMR = 0x80000000 last,
//     and the index is added to the EBS record's kept bitmap and count
//     (0xC0001B98, 0xC0001B60), so that record still lists every SMR Windows
//     starts with.
// Record 'USBE', 16 x u32 at DRAM 0xC0001440..0xC000147F (ArchSec.c's record
// ends at 0xC0001437, 'USB1' starts at 0xC0001480), cleaned to DRAM:
//   [0] 'USBE' 0x45425355 [1] decision: 0 entered, no exit recorded, 1 a valid
//   SMR already matches SID 0, 2 no free SMR, 3 no free bank in 62..57, 4 routed,
//   5 GR1 or bank page not mapped, 6 ID registers refused; [2] SMR index
//   (matched or chosen) [3] its SMR readback [4] its S2CR readback [5] bank
//   (chosen, or the matched S2CR's CBNDX) [6] that bank's SCTLR readback [7] its
//   GR1 CBAR readback [8] SMR 5 [9] S2CR 5 [10] SMR 7 [11] S2CR 7 [12] sCR0 at
//   this point [13] NUMSMRG (sIDR0 [7:0]) [14] valid SMRs at the end
//   [15] 0x600D0000 when done.  Words not written stay 0xDEADDEAD.
//
// QHEE_EL2_USB_SID0_ROUTE stays 0 here; build-desktop.py --el2-usb-sid0 (RAM
// variants only, with --el2-wdog, not with --usb-sid0) sets it in its staged
// copy.
//
// (: the QHEE_EL2_USB_SID0_ROUTE default is in Op8El2Config.h)
 #if QHEE_EL2_USB_SID0_ROUTE && !QHEE_EL2_WDOG_BITE_MS
  #error QHEE_EL2_USB_SID0_ROUTE needs QHEE_EL2_WDOG_BITE_MS (it runs after the watchdog is armed, and the bite is how the record is read)
 #endif

 #if QHEE_EL2_USB_SID0_ROUTE
#define QHEE_USBE_REC       OP8_REC_USBE_BASE
#define QHEE_USBE_WORDS     16U

STATIC
VOID
QheeUsbeFinish (
  IN UINT32  Num,
  IN UINT32  Decision
  )
{
  volatile UINT32  *Gr0;
  volatile UINT32  *Out;
  UINT32           Index;
  UINT32           Valid;

  Gr0   = (volatile UINT32 *)(UINTN)QHEE_SMMU_GR0;
  Out   = (volatile UINT32 *)(UINTN)QHEE_USBE_REC;
  Valid = 0;
  for (Index = 0; Index < Num; Index++) {
    if ((Gr0[(0x800 / 4) + Index] & 0x80000000U) != 0) {
      Valid++;
    }
  }

  Out[1]  = Decision;
  Out[14] = Valid;
  Out[15] = 0x600D0000U;
  QheeSmmuClean (QHEE_USBE_REC, QHEE_USBE_REC + 4 * QHEE_USBE_WORDS);
}

VOID
QheeEl2UsbSid0Route (
  VOID
  )
{
  volatile UINT32  *Gr0;
  volatile UINT32  *Out;
  volatile UINT64  *Hdr;
  UINT32           Idr0;
  UINT32           Idr1;
  UINT32           Num;
  UINT32           Banks;
  UINT32           Index;
  UINT32           Other;
  UINT32           Smr;
  UINT32           Slot;
  UINT32           Bank;
  UINT32           Attr;
  UINT32           MapGr1;
  UINT32           MapCb;
  UINT64           Page;
  UINT64           Cb0;
  BOOLEAN          Routed;

  Gr0 = (volatile UINT32 *)(UINTN)QHEE_SMMU_GR0;
  Out = (volatile UINT32 *)(UINTN)QHEE_USBE_REC;
  Hdr = (volatile UINT64 *)(UINTN)OP8_REC_SMMUEBS_BASE;
  for (Index = 0; Index < QHEE_USBE_WORDS; Index++) {
    Out[Index] = 0xDEADDEADU;
  }

  Out[0] = 0x45425355U;                     // 'USBE'
  Out[1] = 0;                               // entered, no exit recorded
  QheeSmmuClean (QHEE_USBE_REC, QHEE_USBE_REC + 4 * QHEE_USBE_WORDS);

  Idr0  = Gr0[0x20 / 4];
  Idr1  = Gr0[0x24 / 4];
  Num   = Idr0 & 0xFF;
  Banks = Idr1 & 0xFF;
  if (Num > QHEE_SMMU_MAX_SMR) {
    Num = QHEE_SMMU_MAX_SMR;
  }

  Out[12] = Gr0[0x00 / 4];
  Out[13] = Idr0 & 0xFF;
  if (Num > 5) {
    Out[8] = Gr0[(0x800 / 4) + 5];
    Out[9] = Gr0[(0xC00 / 4) + 5];
  }

  if (Num > 7) {
    Out[10] = Gr0[(0x800 / 4) + 7];
    Out[11] = Gr0[(0xC00 / 4) + 7];
  }

  QheeSmmuClean (QHEE_USBE_REC, QHEE_USBE_REC + 4 * QHEE_USBE_WORDS);

  // stream matching (sIDR0.SMS), 15-bit SMRs (sCR0.EXIDENABLE clear), groups and banks present
  if ((Idr0 == 0xFFFFFFFFU) || ((Idr0 & BIT27) == 0) || ((Out[12] & BIT3) != 0) || (Num == 0) || (Banks == 0)) {
    QheeUsbeFinish (Num, 6);
    return;
  }

  Page   = ((Idr1 & BIT31) != 0) ? 0x10000ULL : 0x1000ULL;
  Cb0    = QHEE_SMMU_GR0 + Page * (2ULL << ((Idr1 >> 28) & 7));
  Attr   = QheeDeviceAttrIndex ();
  MapGr1 = 0;
  MapCb  = 0;

  Slot = 0xFFFFFFFFU;
  for (Index = Num; Index-- > 0; ) {
    Smr = Gr0[(0x800 / 4) + Index];
    if ((Smr & 0x80000000U) == 0) {
      if (Slot == 0xFFFFFFFFU) {
        Slot = Index;                       // highest invalid SMR
      }

      continue;
    }

    if (((Smr & 0x7FFFU) & ~((Smr >> 16) & 0x7FFFU)) == 0) {   // (0 ^ ID) & ~MASK == 0: SID 0 matched already
      Out[2] = Index;
      Out[3] = Smr;
      Out[4] = Gr0[(0xC00 / 4) + Index];
      Out[5] = Out[4] & 0xFF;
      if ((Out[5] < Banks) && (((Out[4] >> 16) & 3) == 0)) {
        MapGr1 = QheeTmpMap (QHEE_SMMU_GR0 + Page, Attr);
        MapCb  = QheeTmpMap (Cb0 + Page * Out[5], Attr);
        if (MapCb != 0) {
          Out[6] = QheeRead32 (Cb0 + Page * Out[5]);
        }

        if (MapGr1 != 0) {
          Out[7] = Gr0[(Page / 4) + Out[5]];
        }

        if ((MapGr1 == 2) || (MapCb == 2)) {
          QheeTmpUnmapAll ();
        }
      }

      QheeUsbeFinish (Num, 1);
      return;
    }
  }

  if (Slot == 0xFFFFFFFFU) {
    QheeUsbeFinish (Num, 2);
    return;
  }

  Out[2] = Slot;
  MapGr1 = QheeTmpMap (QHEE_SMMU_GR0 + Page, Attr);
  if (MapGr1 == 0) {
    QheeUsbeFinish (Num, 5);
    return;
  }

  Bank = 0;
  for (Index = (Banks < 63) ? Banks - 1 : 62; (Index >= 57) && (Bank == 0); Index--) {
    if (Gr0[(Page / 4) + Index] != 0x00020000U) {   // GR1 CBAR: 0x00020000 is an unused bank at EL2
      continue;
    }

    Routed = FALSE;
    for (Other = 0; (Other < Num) && !Routed; Other++) {
      Routed = (BOOLEAN)(((Gr0[(0x800 / 4) + Other] & 0x80000000U) != 0) &&
                         ((Gr0[(0xC00 / 4) + Other] & 0x300FFU) == Index));
    }

    if (!Routed) {
      Bank = Index;
    }
  }

  if (Bank == 0) {
    if (MapGr1 == 2) {
      QheeTmpUnmapAll ();
    }

    QheeUsbeFinish (Num, 3);
    return;
  }

  Out[5] = Bank;
  MapCb  = QheeTmpMap (Cb0 + Page * Bank, Attr);
  if (MapCb == 0) {
    if (MapGr1 == 2) {
      QheeTmpUnmapAll ();
    }

    QheeUsbeFinish (Num, 5);
    return;
  }

  *(volatile UINT32 *)(UINTN)(Cb0 + Page * Bank) = 0x000000E0U;   // SCTLR: M 0, as UEFI's bank 4
  Gr0[(Page / 4) + Bank]                         = 0x0001F000U;   // GR1 CBAR: S1 translate / S2 bypass, as UEFI's bank 4
  __asm__ volatile ("dsb sy" ::: "memory");
  Gr0[(0xC00 / 4) + Slot] = Bank;                                  // S2CR: TYPE translate, CBNDX bank
  __asm__ volatile ("dsb sy" ::: "memory");
  Gr0[(0x800 / 4) + Slot] = 0x80000000U;                           // SMR last: valid, SID 0, mask 0
  __asm__ volatile ("dsb sy\n isb" ::: "memory");

  Out[3] = Gr0[(0x800 / 4) + Slot];
  Out[4] = Gr0[(0xC00 / 4) + Slot];
  Out[6] = QheeRead32 (Cb0 + Page * Bank);
  Out[7] = Gr0[(Page / 4) + Bank];
  if ((MapGr1 == 2) || (MapCb == 2)) {
    QheeTmpUnmapAll ();
  }

  if ((Out[3] & 0x80000000U) != 0) {        // EBS record: the new SMR is one Windows starts with
    Hdr[11 + Slot / 64] |= 1ULL << (Slot % 64);
    Hdr[4]++;
    QheeSmmuClean (0xC0001B40ULL, 0xC0001BC0ULL);
  }

  QheeUsbeFinish (Num, 4);
}

 #endif
