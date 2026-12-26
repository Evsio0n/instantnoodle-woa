/** @file
  MemProtect.c: SIP SCM 6/8, which turns on TZ's PSCI MEM_PROTECT
  (QHEE_EL2_MEMPROTECT_SCM, 'MPSC').

  Windows' hypervisor calls PSCI MEM_PROTECT when it starts and stops with error
  0x22 if TZ answers NOT_SUPPORTED, which TZ does until this call is made.

  It is called from DriverDone when RamManagerDxe returns, at EL2 only and once:
  all DRAM is then in the memory map, and the RAM wipe the call can ask for
  (MemWipe.c) can follow before any later driver allocates.  The watchdog is
  armed only at ExitBootServices, so nothing ends a hang here.

  0x42000608 is a yielding call and interrupts are on in DXE: an interrupt while
  TZ runs it can end the call with x0 = QCOM_SCM_INTERRUPTED (1).  It is resumed
  as Linux drivers/firmware/qcom/qcom_scm-smc.c does it: the same arguments
  again with x0 = 1 and x6 = the x6 TZ returned.  The number of resumes goes to
  the WIPE record ([7]); 'MPSC' keeps the final x0..x3.  The caller decides on
  the wipe from x1 (1: PMIC register 0x6009 bit 7 was already set).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

//
// Record 'MPSC', 16 x u32 at DRAM 0xC0001380..0xC00013BF, cleaned to DRAM:
// [0] 'MPSC' [1] 0 SMC issued, no return recorded, 1 returned; [2..9] x0, x1,
// x2, x3 returned (lo, hi); [10] function ID sent; [15] 0x600D0000 when done.
// Words not written stay 0xDEADDEAD.
//
// A test build needs the watchdog bite to read the record.  QHEE_EL2_DAILY is
// the exception: that build has no test bite and its records stay in RAM unread.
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
