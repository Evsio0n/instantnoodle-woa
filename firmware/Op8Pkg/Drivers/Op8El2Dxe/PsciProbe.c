/** @file
  PsciProbe.c: TZ's answers to PSCI_VERSION, PSCI_FEATURES and MEM_PROTECT at
  ExitBootServices (QHEE_EL2_PSCI_PROBE, 'PSC1').

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

// Windows' hypervisor sends PSCI MEM_PROTECT when PSCI_FEATURES says the call
// exists, and stops with error 0x22 on a negative answer.  This sends the same
// calls from the firmware and records the low halves of x0.  MEM_PROTECT(1) asks
// the firmware to clear memory on the next reset; MEM_PROTECT(0) follows, so that
// nothing is left asked for.
//
// Record at 0xC0001BE0 (6 x u32, the place of 'UAR1'): 'PSC1'; PSCI_VERSION;
// PSCI_FEATURES(0x84000013 MEM_PROTECT); PSCI_FEATURES(0xC4000014
// MEM_PROTECT_CHECK_RANGE); MEM_PROTECT(1); MEM_PROTECT(0).
//
// Seen on this phone without SCM 6/8 (MemProtect.c): PSCI_VERSION is 1.1,
// PSCI_FEATURES says both calls are supported, and MEM_PROTECT still answers
// NOT_SUPPORTED for 1 and for 0.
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
  Rec[4] = (UINT32)QheeScmFast (0x84000013ULL, 1, 0, 0, &Res);             // MEM_PROTECT(1), as Windows' hypervisor sends it
  QheeSmmuClean (0xC0001BC0ULL, 0xC0001C00ULL);
  Rec[5] = (UINT32)QheeScmFast (0x84000013ULL, 0, 0, 0, &Res);             // MEM_PROTECT(0): leave nothing asked for
  QheeSmmuClean (0xC0001BC0ULL, 0xC0001C00ULL);
 #endif
}
