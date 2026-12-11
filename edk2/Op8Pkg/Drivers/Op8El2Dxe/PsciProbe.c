/** @file
  PsciProbe.c: TZ's answers to PSCI_VERSION, PSCI_FEATURES and MEM_PROTECT at
  ExitBootServices (QHEE_EL2_PSCI_PROBE, 'PSC1').

  Moved verbatim from Mu_Basecore MdeModulePkg/Core/Dxe/Dispatcher/Dispatcher.c
  (開發記錄, 重構計畫, 2026-12-11) with its
  comments, which follow unchanged (they still say "Dispatcher.c",
  "CoreDispatcher", "DxeMain.c" and "stays 0 here; build-desktop.py ... sets
  it in its staged copy" where they did).  What the move changed:
    - The QHEE_EL2_* default that stood here ("#ifndef ... #define ... 0")
      is in Op8El2Config.h; build-desktop.py gives the switch to the
      staged Op8El2Dxe compile (build-op8el2.sh -D), no longer to
      Dispatcher.c.  The #error checks kept their place and text.
    - QheeEl2PsciProbe is called from Op8El2Dxe.c's EbsLast callback in its
      old place (after the watchdog arming); no longer STATIC.  The record
      address uses OP8_REC_UAR1_BASE ('PSC1' shares the place, same value).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

//
// el2k10 (2026-12-10, 開發記錄): what TZ answers to the PSCI calls that
// stop hvaa64.
//
// 啟動工具 #2123 (el2k9, hypervisor debugger on the UART, watchdog 31 s) read
// hvaa64's error record: KeRaiseSystemError 0x22 (0, 0x8003, 0x84000013,
// 0xFFFFFFFFFFFFFFFF) from RVA 0x2737E0.  That is sub_273718: when the root
// partition's first VTL comes up it sends PSCI MEM_PROTECT (0x84000013, x1 = 1)
// if PSCI_FEATURES said the call exists, and any negative answer goes to the
// fatal handler sub_229D08.  hvaa64 asks PSCI_FEATURES only when PSCI_VERSION
// is 1.1 or later (its v1.0 table leaves MEM_PROTECT out).  So TZ here says
// "supported" to PSCI_FEATURES and then NOT_SUPPORTED (-1) to the call.
//
// This sends the same calls from UEFI at ExitBootServices and records the
// low halves of x0, to see TZ's answers without hvaa64 in the picture.
// MEM_PROTECT(1) asks the firmware to clear memory on the next reset; it is
// followed by MEM_PROTECT(0) so nothing is left asked for.
//
// Record at 0xC0001BE0 (6 x u32, the place of 'UAR1'): 'PSC1'; PSCI_VERSION;
// PSCI_FEATURES(0x84000013 MEM_PROTECT); PSCI_FEATURES(0xC4000014
// MEM_PROTECT_CHECK_RANGE); MEM_PROTECT(1); MEM_PROTECT(0).
//
// Result (啟動工具 #2124, Hyper-V off, record 'PSC1' 0x10001 0 0 0xFFFFFFFF
// 0xFFFFFFFF): PSCI_VERSION 1.1; PSCI_FEATURES answers 0 (supported) for
// MEM_PROTECT and for MEM_PROTECT_CHECK_RANGE; MEM_PROTECT answers
// NOT_SUPPORTED both for 1 and for 0.  The answers do not depend on hvaa64.
//
// QHEE_EL2_PSCI_PROBE stays 0 here; build-desktop.py --el2-psci-probe (RAM
// variants only, with --el2-wdog, not with --hv-serial) sets it in its staged
// copy.
//
// (: the QHEE_EL2_PSCI_PROBE default is in Op8El2Config.h)
 #if QHEE_EL2_PSCI_PROBE && QHEE_EL2_DBG_UART
  #error QHEE_EL2_PSCI_PROBE and QHEE_EL2_DBG_UART share 0xC0001BE0
 #endif
 #if QHEE_EL2_PSCI_PROBE && !QHEE_EL2_WDOG_BITE_MS
  #error QHEE_EL2_PSCI_PROBE needs QHEE_EL2_WDOG_BITE_MS (QheeScmFast, and the bite is how the record is read)
 #endif

VOID
QheeEl2PsciProbe (
  VOID
  )
{
 #if QHEE_EL2_PSCI_PROBE
  volatile UINT32  *Rec;
  UINT64           Res;

  Rec    = (volatile UINT32 *)(UINTN)OP8_REC_UAR1_BASE;
  Rec[0] = SIGNATURE_32 ('P', 'S', 'C', '1');
  Rec[1] = 0xEEEEEEEEU;                                     // not reached yet
  Rec[2] = 0xEEEEEEEEU;
  Rec[3] = 0xEEEEEEEEU;
  Rec[4] = 0xEEEEEEEEU;
  Rec[5] = 0xEEEEEEEEU;
  QheeSmmuClean (0xC0001BC0ULL, 0xC0001C00ULL);
  Res    = 0;
  Rec[1] = (UINT32)QheeScmFast (0x84000000ULL, 0, 0, 0, &Res);             // PSCI_VERSION
  QheeSmmuClean (0xC0001BC0ULL, 0xC0001C00ULL);
  Rec[2] = (UINT32)QheeScmFast (0x8400000AULL, 0x84000013ULL, 0, 0, &Res); // PSCI_FEATURES(MEM_PROTECT)
  QheeSmmuClean (0xC0001BC0ULL, 0xC0001C00ULL);
  Rec[3] = (UINT32)QheeScmFast (0x8400000AULL, 0xC4000014ULL, 0, 0, &Res); // PSCI_FEATURES(MEM_PROTECT_CHECK_RANGE)
  QheeSmmuClean (0xC0001BC0ULL, 0xC0001C00ULL);
  Rec[4] = (UINT32)QheeScmFast (0x84000013ULL, 1, 0, 0, &Res);             // MEM_PROTECT(1), as hvaa64 sends it
  QheeSmmuClean (0xC0001BC0ULL, 0xC0001C00ULL);
  Rec[5] = (UINT32)QheeScmFast (0x84000013ULL, 0, 0, 0, &Res);             // MEM_PROTECT(0): leave nothing asked for
  QheeSmmuClean (0xC0001BC0ULL, 0xC0001C00ULL);
 #endif
}
