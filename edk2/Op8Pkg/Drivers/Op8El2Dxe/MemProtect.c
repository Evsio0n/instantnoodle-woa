/** @file
  MemProtect.c: SIP SCM 6/8, which turns on TZ's PSCI MEM_PROTECT
  (QHEE_EL2_MEMPROTECT_SCM; 重構計畫, 開發記錄,
  2026-12-11).

  Moved from Mu_Basecore MdeModulePkg/Core/Dxe/Dispatcher/Dispatcher.c
  (QheeEl2MemProtectScm, added in 開發記錄) with
  its comments, which follow below unchanged.  What the move changed:

    - Call site.  In Dispatcher.c it ran inside QheeEl2SmmuHandoff at the end
      of ExitBootServices, right after QheeEl2UsbSid0Route; the call line
      read "el2k19 (開發記錄): SCM 6/8 enables TZ's PSCI
      MEM_PROTECT, after the watchdog is armed".  Now Op8El2Dxe.c calls it
      from its DriverDone callback when RamManagerDxe returns (early DXE, at
      EL2 only, once): that is the first moment all DRAM is in the memory
      map, so the RAM wipe the handshake asks for (MemWipe.c) can follow
      right away, before any later driver allocates.  hvaa64 calls PSCI
      MEM_PROTECT long after this, so enabling it earlier changes nothing
      for it.  The 31 s watchdog is not armed yet at this point (it is armed
      at EBS); a hang here has no automatic way out.
    - The SMC and the record writes use Op8Lib (Op8Smc64, Op8RecordStart,
      Op8RecordClean, Op8RecordDone: the same pre-fill, writes and DC CIVAC
      cleans as before); the record address, size and tag come from
      Op8Records.h.  Same 'MPSC' format.
    - Interrupts are on in DXE (they were off at EBS) and 0x42000608 is a
      yielding call: an NS interrupt while TZ runs it can end the call with
      x0 = QCOM_SCM_INTERRUPTED (1).  That is resumed the way Linux
      drivers/firmware/qcom/qcom_scm-smc.c does it: the same arguments again
      with x0 = 1 and x6 = the x6 TZ returned (the "A6 quirk").  The number of
      resumes goes to the WIPE record ([7]); 'MPSC' keeps the final x0..x3.
    - It returns x0, x1 and the resume count so the caller can decide on the
      wipe (x1 == 1: PMIC 0x6009 bit 7 already set, per the TZ analysis).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

//
// 12-11 (開發記錄): SIP SCM 6/8 (0x42000608, no args) sets TZ's
// MEM_PROTECT enable flag; without it PSCI MEM_PROTECT returns NOT_SUPPORTED
// and hvaa64 stops with 0x22.  RAM test only; the RAM wipe it implies when it
// reports the PMIC bit already set is not implemented yet.
// Record 'MPSC', 16 x u32 at DRAM 0xC0001380..0xC00013BF (nothing else writes
// 0xC0000A00..0xC00013FF: the marker rows end at 0xC00009FF, ArchSec.c's
// record starts at 0xC0001400), cleaned to DRAM: [0] 'MPSC' [1] 0 SMC issued,
// no return recorded, 1 returned; [2..9] x0, x1, x2, x3 returned (lo, hi);
// [10] function ID sent; [15] 0x600D0000 when done.  Words not written stay
// 0xDEADDEAD.
// QHEE_EL2_MEMPROTECT_SCM stays 0 here; build-desktop.py --el2-memprotect-scm
// (RAM variants only, with --el2-wdog) sets it in its staged copy.
//
// 2026-12-11 (, after the move): the wipe is implemented now
// (MemWipe.c, right after this call), and 0xC0000A00..0xC0000A7F is its 'WIPE'
// record, the one other writer in the range named above.  The default 0 is
// in Op8El2Config.h (the #ifndef that stood here); build-desktop.py passes
// -DQHEE_EL2_MEMPROTECT_SCM=1 to the staged Op8El2Dxe compile
// (build-op8el2.sh), no longer to Dispatcher.c.  The #error below kept its
// text: the call no longer comes after the watchdog arming, but the bite is
// still how both records are read, so the requirement stays.
//
//
// 2026-12-11 (owner: EL2 + Hyper-V as the daily system): QHEE_EL2_DAILY
// (build-desktop.py --el2-daily, Op8El2Config.h) lifts this rule for the daily
// candidate, which has no test bite; its records stay in RAM unread.  The
// condition was "QHEE_EL2_MEMPROTECT_SCM && !QHEE_EL2_WDOG_BITE_MS".
//
 #if QHEE_EL2_MEMPROTECT_SCM && !QHEE_EL2_WDOG_BITE_MS && !QHEE_EL2_DAILY
  #error QHEE_EL2_MEMPROTECT_SCM needs QHEE_EL2_WDOG_BITE_MS (it runs after the watchdog is armed, and the bite is how the record is read)
 #endif

 #if QHEE_EL2_MEMPROTECT_SCM
#define QHEE_MPSC_REC       OP8_REC_MPSC_BASE
#define QHEE_MPSC_WORDS     (OP8_REC_MPSC_SIZE / 4)

#define QCOM_SCM_INTERRUPTED  1ULL           // Linux qcom_scm-smc.c
#define QHEE_MPSC_MAX_RESUME  100000U        // bound, so a TZ that keeps answering 1 cannot hold the boot forever

VOID
QheeEl2MemProtectScm (
  OUT UINT64  *X0,
  OUT UINT64  *X1,
  OUT UINT32  *Resumes
  )
{
  volatile UINT32  *Out;
  OP8_SMC_REGS     Regs;
  UINT64           A6;
  UINT32           Index;

  for (Index = 0; Index < 8; Index++) {
    Regs.X[Index] = 0;
  }

  Regs.X[0] = 0x42000608ULL;     // SMC64, yielding, SIP (OEN 2), service 6, command 8
  Regs.X[1] = 0;                 // arginfo: no arguments (nonzero gives -10)

  Out     = Op8RecordStart (QHEE_MPSC_REC, QHEE_MPSC_WORDS, OP8_REC_MPSC_TAG);
  Out[1]  = 0;                              // SMC issued, no return recorded
  Out[10] = (UINT32)Regs.X[0];
  Op8RecordClean (QHEE_MPSC_REC, 4 * QHEE_MPSC_WORDS);

  Op8Smc64 (&Regs);

  *Resumes = 0;
  while ((Regs.X[0] == QCOM_SCM_INTERRUPTED) && (*Resumes < QHEE_MPSC_MAX_RESUME)) {
    A6 = Regs.X[6];
    for (Index = 0; Index < 8; Index++) {
      Regs.X[Index] = 0;                    // the same (no) arguments again
    }

    Regs.X[0] = QCOM_SCM_INTERRUPTED;       // resume
    Regs.X[6] = A6;                         // TZ's session state
    Op8Smc64 (&Regs);
    (*Resumes)++;
  }

  Out[1] = 1;
  Out[2] = (UINT32)Regs.X[0];
  Out[3] = (UINT32)(Regs.X[0] >> 32);
  Out[4] = (UINT32)Regs.X[1];
  Out[5] = (UINT32)(Regs.X[1] >> 32);
  Out[6] = (UINT32)Regs.X[2];
  Out[7] = (UINT32)(Regs.X[2] >> 32);
  Out[8] = (UINT32)Regs.X[3];
  Out[9] = (UINT32)(Regs.X[3] >> 32);
  Op8RecordDone (QHEE_MPSC_REC, QHEE_MPSC_WORDS, 15);

  *X0 = Regs.X[0];
  *X1 = Regs.X[1];
}

 #endif
