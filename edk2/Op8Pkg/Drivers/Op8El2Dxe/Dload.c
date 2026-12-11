/** @file
  Dload.c: download mode and the ResetSystem stub at ExitBootServices
  (QHEE_EL2_ARM_DLOAD, 'DLD3'), and the fast SIP call helper QheeScmFast.

  Moved verbatim from Mu_Basecore MdeModulePkg/Core/Dxe/Dispatcher/Dispatcher.c
  (開發記錄, 重構計畫, 2026-12-11) with its
  comments, which follow unchanged (they still say "Dispatcher.c",
  "CoreDispatcher", "DxeMain.c" and "stays 0 here; build-desktop.py ... sets
  it in its staged copy" where they did).  What the move changed:
    - The QHEE_EL2_* default that stood here ("#ifndef ... #define ... 0")
      is in Op8El2Config.h; build-desktop.py gives the switch to the
      staged Op8El2Dxe compile (build-op8el2.sh -D), no longer to
      Dispatcher.c.  The #error checks kept their place and text.
    - QheeEl2ResetStubPrepare (once when CoreDispatcher started) is called
      from Op8El2DxeEntryPoint; QheeEl2ArmDload from Op8El2Dxe.c's EbsLast
      callback, in its old place in the chain.  CoreAllocatePages ->
      gBS->AllocatePages, gDxeCoreRT -> gRT, DxeMain.c CalculateEfiHdrCrc ->
      QheeCalculateEfiHdrCrc (its copy below).
    - QheeScmFast (also used by Wdog.c and PsciProbe.c), QheeEl2ResetStubPrepare
      and QheeEl2ArmDload are no longer STATIC.  QheeSpinUs and the PON
      helpers QheeEl2ArmDload uses are in Pon.c; QHEE_TCSR_BOOT_MISC is in
      Op8El2Internal.h.  'DLD3' addresses use OP8_REC_DLD3_BASE and
      OP8_REC_DLD3RAW_BASE (same values).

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

//
// el2k (2026-12-10, RAM test only): catch the reset that follows winload's
// Hyper-V launch at EL2 (開發記錄, no 900E, no
// event 41).  winload exits boot services in OslFwKernelSetup(1) and only then
// launches the hypervisor (OslVirtSetup(3) -> OslArchHypervisorSetup(1)), so
// ExitBootServices is early enough.  Here the download mode is armed so that
// a later PSCI or PS_HOLD reset lands in 900E, where capture_900e.py keeps the
// TZ diag log, the TRACE window and the CPU records before anything resets.
//   el2k first used the BOOT service dload call alone (SIP fast SMC64
//   0xC2000110, args 0x10 and 0, as the phone's Android kernel does in
//   msm-poweroff set_dload_mode); neither the Hyper-V reset nor a plain
//   Windows restart then reached 900E.  Qualcomm's scm_sip_interface.h lists
//   that call under "Deprecated Command IDs" ("Functionality moved to Secure IO
//   syscall"), and Linux qcom_scm_set_download_mode uses it only when
//   INFO_IS_CALL_AVAIL says it exists, else it writes QCOM_DLOAD_FULLDUMP
//   (0x10, field 5:4 = 1) to TCSR_BOOT_MISC_DETECT (0x01FD3000, the board
//   DT's tcsr-boot-misc-detect) with the secure IO write call.  el2k2 does
//   the same: query 0x02000110 (INFO 0xC2000601), use it if present, else IO
//   write 0xC2000502 (address, value), and read TCSR back (IO read 0xC2000501).
//   el2k2 result (hv-off): INFO said the BOOT call is gone (x1 0), the IO
//   write returned 0 and TCSR read back 0x10, yet a plain Windows restart
//   still came back to the daily desktop, not 900E.  Linux msm-poweroff
//   enters download mode only through a WARM reset: msm_restart_prepare sets
//   need_warm_reset when download mode is on and calls
//   qpnp_pon_system_pwr_off(PON_POWER_OFF_WARM_RESET), which writes the
//   PM8150 PON PS_HOLD reset type (SID 0, PON 0x800: PS_HOLD_RST_CTL 0x85A
//   [3:0] = 1 warm, PS_HOLD_RST_CTL2 0x85B bit 7 enable; clear the enable,
//   wait, set the type, enable again, as the firmware's ReturnFastboot does
//   for type 7 hard).  PSCI SYSTEM_RESET only drops PS_HOLD, so the PMIC does
//   whatever type was last written, and a hard reset loses the TCSR value.
//   el2k3 also sets the warm type, over the apps SPMI channel that owns PON
//   (arbiter v5, as ReturnFastboot.c spmi_channel / pon_reg).
//   el2k3 results: PS_HOLD was already warm before the write (CTL 0x01, CTL2
//   0x80), TCSR 0x10; a plain Windows restart (hv-off) still came back to the
//   daily desktop, and with Hyper-V on the launch reset (56 s after the RAM
//   boot) was clean too, no 900E.  So both go through PSCI SYSTEM_RESET, which
//   TZ treats as a clean reboot: download mode does not survive it.  (UEFI's
//   own ResetSystem is ArmPsciResetSystemLib, PSCI as well.)
//   el2k4: replace the runtime ResetSystem with a small stub (one page of
//   EfiRuntimeServicesCode allocated when the dispatcher starts, installed at
//   ExitBootServices; RuntimeDxe converts gRT->ResetSystem at
//   SetVirtualAddressMap like any runtime pointer).  For cold, warm and
//   platform resets it keeps the call in registers (x19 type, x20 status,
//   x21 data size, x22 data, x23 caller, x24 sp, x25 CurrentEL, x26 fp, x27
//   'RSTHOOK1') and asks TZ for a secure watchdog bite
//   (TZ_SECURE_WDOG_TRIGGER 0x02000108 x1 = 1, as QheeForceDump; then the
//   SMC64 form 0xC2000108), which lands in 900E; only if both return does it
//   do the PSCI reset.  Shutdown stays PSCI SYSTEM_OFF.  A reset that passes
//   through EFI ResetSystem (winload, hvloader, Windows if it uses EFI) then
//   becomes a 900E; a reset that still comes back clean went to PSCI directly.
// QHEE_EL2_ARM_DLOAD stays 0 here; build-desktop.py --el2-dload (RAM
// variants only) sets it to 1 in its staged copy, so no other build changes.
// Record, inside the window QHE2 carries (so Windows at EL2 can read it):
//   0xC0001BB0 u32 magic 'DLD3'; u32 [7:0] call available (x1 of the INFO
//              call), [15:8] PS_HOLD_RST_CTL and [23:16] CTL2 before, [31:24]
//              PON result (1 warm set and read back, 0x80 no apps channel,
//              0x81 read failed, 0x82 write failed); u32 status of the
//              arming call (x0); u32 [15:0] TCSR read back, [23:16]
//              PS_HOLD_RST_CTL and [31:24] CTL2 after
//   0xC0001BC0 (not in QHE2): x0/x1 of INFO, of the arming call, of IO read
//
// (: the QHEE_EL2_ARM_DLOAD default is in Op8El2Config.h)
// QHEE_TCSR_BOOT_MISC 0x01FD3000ULL: Op8El2Internal.h (Wdog.c uses it too)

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
// : DxeMain.c CalculateEfiHdrCrc (upstream DxeCore), which QheeEl2ArmDload
// used on gDxeCoreRT; the same steps on gRT (the same table).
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
  // If gBS->CalculateCrce32 () == CoreEfiNotAvailableYet () then
  //  Crc will come back as zero if we set it to zero here
  //
  Crc = 0;
  gBS->CalculateCrc32 ((UINT8 *)Hdr, Hdr->HeaderSize, &Crc);
  Hdr->CRC32 = Crc;
}

 #endif

#if QHEE_EL2_ARM_DLOAD
//
// el2k4 ResetSystem stub, position independent, no memory writes (assembled
// with clang -target aarch64-none-elf; source in the comment):
//   mov x19..x22, x0..x3; mov x23, x30; mov x24, sp; mrs x25, CurrentEL;
//   mov x26, x29; ldr x27, magic; cmp w19, #2; b.eq off
//   ldr x0, =0x02000108; mov x1, #1; mov x2, #0; mov x3, #0; smc #0
//   ldr x0, =0xC2000108; mov x1, #1; mov x2, #1; mov x3, #0; smc #0
//   ldr x0, =0x84000009; mov x1..x3, #0; smc #0; 1: wfi; b 1b
//   off: ldr x0, =0x84000008; smc #0; 2: wfi; b 2b
//   magic .quad 'RSTHOOK1'
// el2k4 result (hv-off): the stub was installed (record bit) and EL2 Windows
// booted with it, but a plain restart still came back clean: either Windows
// resets through PSCI itself, or the stub ran and both watchdog calls
// returned.  el2k5 (the words below, magic 'RSTHOOK5') narrows that: before
// the watchdog calls it writes TCSR_BOOT_MISC_DETECT = 0x10 again (secure IO
// write 0xC2000502, x1 2, x2 0x01FD3000, x3 0x10), and after them it tries
// PSCI SYSTEM_RESET2 warm (0xC4000012, type 0, cookie 0) before plain
// SYSTEM_RESET, so a call that reaches the stub has three ways into 900E.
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
// el2k4: called once when the dispatcher starts (memory services are still
// up then; at ExitBootServices an allocation would change the map key).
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

  // el2k3: PS_HOLD reset type warm (1), so a PSCI reset keeps TCSR and XBL sees download mode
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

  // el2k4: from here on a reset through EFI ResetSystem asks TZ for a secure watchdog bite (900E)
  Raw[6] = mQheeResetStubPage;
  if (mQheeResetStubPage != 0) {
    gRT->ResetSystem = (EFI_RESET_SYSTEM)(UINTN)mQheeResetStubPage;
    QheeCalculateEfiHdrCrc (&gRT->Hdr);
    Rec[1] |= 0x10000000u;                  // top byte bit 4: stub installed
  }

  QheeSmmuClean (0xC0001B80ULL, 0xC0001C00ULL);
 #endif
}
