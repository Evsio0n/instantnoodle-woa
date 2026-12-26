/** @file
  Dload.c: download mode and the ResetSystem stub at ExitBootServices
  (QHEE_EL2_ARM_DLOAD, 'DLD3'), and the fast SIP call helper QheeScmFast.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"
#include <Library/CacheMaintenanceLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

// Arm download mode, so that a reset during an EL2 test ends in 900E, where the
// TZ log, the TRACE window and the CPU records can still be read.
//
// Three things are needed:
//   - TCSR_BOOT_MISC_DETECT (0x01FD3000, tcsr-boot-misc-detect in the device
//     tree) = QCOM_DLOAD_FULLDUMP (0x10).  As in Linux qcom_scm_set_download_mode:
//     ask INFO (0xC2000601) whether the BOOT call 0x02000110 exists and use it,
//     else write with the secure IO call 0xC2000502 and read back with
//     0xC2000501.  This phone has only the secure IO call.
//   - A warm PS_HOLD reset, because a hard reset loses the TCSR value.  PM8150
//     PON (SID 0, 0x800): PS_HOLD_RST_CTL 0x85A [3:0] = 1 warm, and
//     PS_HOLD_RST_CTL2 0x85B bit 7 enables it.  Clear the enable bit, wait, set
//     the type, enable again.
//   - A reset that does not go through PSCI SYSTEM_RESET: TZ treats that call as
//     a clean reboot, and download mode does not survive it.  The stub below
//     replaces the runtime ResetSystem and asks TZ for a secure watchdog bite
//     first.  Shutdown stays PSCI SYSTEM_OFF.
//
// A reset that calls PSCI directly still comes back clean; this includes a plain
// Windows restart and the hypervisor's own reset.
//
// Record, inside the window that QHE2 carries, so Windows at EL2 can read it:
//   0xC0001BB0 u32 magic 'DLD3'; u32 [7:0] call available (x1 of the INFO
//              call), [15:8] PS_HOLD_RST_CTL and [23:16] CTL2 before, [31:24]
//              PON result (1 warm set and read back, 0x80 no apps channel,
//              0x81 read failed, 0x82 write failed); u32 status of the
//              arming call (x0); u32 [15:0] TCSR read back, [23:16]
//              PS_HOLD_RST_CTL and [31:24] CTL2 after
//   0xC0001BC0 (not in QHE2): x0/x1 of INFO, of the arming call, of IO read

 #if QHEE_EL2_ARM_DLOAD || QHEE_EL2_WDOG_BITE_MS
UINT64
QheeScmFast (
  IN  UINT64  Function,
  IN  UINT64  ArgInfo,
  IN  UINT64  Arg0,
  IN  UINT64  Arg1,
  OUT UINT64  *Result1
  )
{
  register UINT64  X0 __asm__ ("x0") = Function;
  register UINT64  X1 __asm__ ("x1") = ArgInfo;
  register UINT64  X2 __asm__ ("x2") = Arg0;
  register UINT64  X3 __asm__ ("x3") = Arg1;

  __asm__ volatile (
    "smc #0"
    : "+r" (X0), "+r" (X1), "+r" (X2), "+r" (X3)
    :
    : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13",
      "x14", "x15", "x16", "x17", "memory"
    );
  *Result1 = X1;
  return X0;
}

 #endif

 #if QHEE_EL2_ARM_DLOAD
//
// Recompute the CRC of a table header, as DxeCore's CalculateEfiHdrCrc does.
//
STATIC
VOID
QheeCalculateEfiHdrCrc (
  IN  OUT EFI_TABLE_HEADER  *Hdr
  )
{
  UINT32  Crc;

  Hdr->CRC32 = 0;

  //
  // The CRC stays 0 if CalculateCrc32 is not available.
  //
  Crc = 0;
  gBS->CalculateCrc32 ((UINT8 *)Hdr, Hdr->HeaderSize, &Crc);
  Hdr->CRC32 = Crc;
}

 #endif

#if QHEE_EL2_ARM_DLOAD
//
// The ResetSystem stub: position independent, no memory writes.  It keeps the
// call in registers for the dump: x19 type, x20 status, x21 data size, x22 data,
// x23 caller, x24 sp, x25 CurrentEL, x26 fp, x27 'RSTHOOK5'.
//
// For a shutdown it calls PSCI SYSTEM_OFF.  For any other type it writes
// TCSR_BOOT_MISC_DETECT = 0x10 again (secure IO write 0xC2000502, x1 2,
// x2 0x01FD3000, x3 0x10), then tries in this order; each call returns only if
// it failed:
//   TZ_SECURE_WDOG_TRIGGER 0x02000108, x1 = 1
//   the same call in its SMC64 form 0xC2000108
//   PSCI SYSTEM_RESET2 warm 0xC4000012, type 0, cookie 0
//   PSCI SYSTEM_RESET 0x84000009
// Assembled with clang -target aarch64-none-elf.
//
STATIC CONST UINT32  mQheeResetStub[] = {
  0xAA0003F3, 0xAA0103F4, 0xAA0203F5, 0xAA0303F6, 0xAA1E03F7, 0x910003F8, 0xD5384259, 0xAA1D03FA,
  0x5800045B, 0x71000A7F, 0x54000380, 0x58000420, 0xD2800041, 0x58000422, 0xD2800203, 0xD4000003,
  0x58000400, 0xD2800021, 0xD2800002, 0xD2800003, 0xD4000003, 0x580003A0, 0xD2800021, 0xD2800022,
  0xD2800003, 0xD4000003, 0x58000340, 0xD2800001, 0xD2800002, 0xD2800003, 0xD4000003, 0x580002E0,
  0xD2800001, 0xD2800002, 0xD2800003, 0xD4000003, 0xD503207F, 0x17FFFFFF, 0x58000240, 0xD4000003,
  0xD503207F, 0x17FFFFFF, 0x48545352, 0x354B4F4F, 0xC2000502, 0x00000000, 0x01FD3000, 0x00000000,
  0x02000108, 0x00000000, 0xC2000108, 0x00000000, 0xC4000012, 0x00000000, 0x84000009, 0x00000000,
  0x84000008, 0x00000000
};
STATIC EFI_PHYSICAL_ADDRESS  mQheeResetStubPage;
#endif

//
// Called once from the entry point: at ExitBootServices an allocation would
// change the map key.  RuntimeDxe converts gRT->ResetSystem like any runtime
// pointer.
//
VOID
QheeEl2ResetStubPrepare (
  VOID
  )
{
 #if QHEE_EL2_ARM_DLOAD
  UINT64                CurrentEl;
  EFI_PHYSICAL_ADDRESS  Page;

  __asm__ volatile ("mrs %0, CurrentEL" : "=r" (CurrentEl));
  if ((CurrentEl != 8) || (mQheeResetStubPage != 0)) {
    return;
  }

  if (EFI_ERROR (gBS->AllocatePages (AllocateAnyPages, EfiRuntimeServicesCode, 1, &Page))) {
    return;
  }

  SetMem ((VOID *)(UINTN)Page, EFI_PAGE_SIZE, 0);
  CopyMem ((VOID *)(UINTN)Page, mQheeResetStub, sizeof (mQheeResetStub));
  InvalidateInstructionCacheRange ((VOID *)(UINTN)Page, EFI_PAGE_SIZE);
  mQheeResetStubPage = Page;
 #endif
}

VOID
QheeEl2ArmDload (
  VOID
  )
{
 #if QHEE_EL2_ARM_DLOAD
  volatile UINT32  *Rec;
  volatile UINT64  *Raw;
  UINT64           Avail;
  UINT64           Status;
  UINT64           Res;
  UINT64           Tcsr;
  UINT64           InfoX0;
  INT32            PonCh;
  UINT8            Ctl;
  UINT8            Ctl2;
  UINT8            Val;
  UINT32           Pon;

  Rec    = (volatile UINT32 *)(UINTN)OP8_REC_DLD3_BASE;
  Raw    = (volatile UINT64 *)(UINTN)OP8_REC_DLD3RAW_BASE;
  Rec[0] = SIGNATURE_32 ('D', 'L', 'D', '3');

  InfoX0 = QheeScmFast (0xC2000601ULL, 1, 0x02000110ULL, 0, &Avail);        // INFO_IS_CALL_AVAIL(BOOT dload)
  if ((InfoX0 == 0) && (Avail != 0)) {
    Status = QheeScmFast (0xC2000110ULL, 2, 0x10, 0, &Res);                 // BOOT dload, FULLDUMP
  } else {
    Status = QheeScmFast (0xC2000502ULL, 2, QHEE_TCSR_BOOT_MISC, 0x10, &Res);  // IO write TCSR_BOOT_MISC_DETECT
  }

  Raw[0] = InfoX0;
  Raw[1] = Avail;
  Raw[2] = Status;
  Raw[3] = Res;
  Raw[4] = QheeScmFast (0xC2000501ULL, 1, QHEE_TCSR_BOOT_MISC, 0, &Tcsr);  // IO read back
  Raw[5] = Tcsr;

  // PS_HOLD reset type warm (1), so that TCSR survives and XBL sees download mode
  Ctl   = 0;
  Ctl2  = 0;
  PonCh = QheePonChannel ();
  if (PonCh < 0) {
    Pon = 0x80;
  } else if (!QheePonReg (PonCh, 0x5A, FALSE, &Ctl) || !QheePonReg (PonCh, 0x5B, FALSE, &Ctl2)) {
    Pon = 0x81;
  } else {
    Pon = 0x82;
    Val = Ctl2 & 0x7F;
    if (QheePonReg (PonCh, 0x5B, TRUE, &Val)) {
      QheeSpinUs (500);
      Val = (Ctl & 0xF0) | 1;
      if (QheePonReg (PonCh, 0x5A, TRUE, &Val)) {
        Val = Ctl2 | 0x80;
        if (QheePonReg (PonCh, 0x5B, TRUE, &Val)) {
          Pon = 1;
        }
      }
    }
  }

  Rec[1] = (UINT32)(Avail & 0xFF) | (UINT32)Ctl << 8 | (UINT32)Ctl2 << 16 | Pon << 24;
  Rec[2] = (UINT32)Status;
  Ctl    = 0xEE;
  Ctl2   = 0xEE;
  if (PonCh >= 0) {
    QheePonReg (PonCh, 0x5A, FALSE, &Ctl);
    QheePonReg (PonCh, 0x5B, FALSE, &Ctl2);
  }

  Rec[3] = (UINT32)(Tcsr & 0xFFFF) | (UINT32)Ctl << 16 | (UINT32)Ctl2 << 24;

  // From here on a reset through EFI ResetSystem asks TZ for a secure watchdog bite.
  Raw[6] = mQheeResetStubPage;
  if (mQheeResetStubPage != 0) {
    gRT->ResetSystem = (EFI_RESET_SYSTEM)(UINTN)mQheeResetStubPage;
    QheeCalculateEfiHdrCrc (&gRT->Hdr);
    Rec[1] |= 0x10000000u;                  // top byte bit 4: stub installed
  }

  QheeSmmuClean (0xC0001B80ULL, 0xC0001C00ULL);
 #endif
}
