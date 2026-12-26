/** @file
  Op8El2Dxe: the OnePlus 8 EL2 work that DxeCore calls out to
  (重構計畫, 2026-12-11).

  APRIORI, right after PcdDxe (instantnoodlePkg Include/APRIORI.inc), so the
  protocol is there before HALIOMMUDxe and every later driver starts.

  At EL1 (under QHEE: the daily boot, or an EL2 takeover that did not happen)
  it installs nothing and DxeCore's call sites stay no-ops.  At EL2 it
  installs OP8_DXE_CORE_HOOK_PROTOCOL.

  Plan step 5: the four call-outs do nothing yet.  The blocks still in
  Dispatcher.c move here one at a time (step 6 on: MemProtectScm + RAM wipe
  first, then QHE2/GPU, SMMU, dload/PON/watchdog, UART/PSCI, USB, SID0 route).

  Step 6 (開發記錄, 2026-12-11): DriverDone calls SIP SCM
  6/8 (MemProtect.c, moved from Dispatcher.c) and the RAM wipe it asks for
  (MemWipe.c) once, when RamManagerDxe returns: the first moment all DRAM is
  in the memory map.  Only with QHEE_EL2_MEMPROTECT_SCM (Op8El2Config.h, a -D
  from build-desktop.py through build-op8el2.sh for RAM variants); without
  it the callbacks are empty as before.

  Iteration 25 (開發記錄, plan step 6 completed, 2026-12-11): every
  other block that was still in Dispatcher.c moved here, one file each, with
  its comments (Probe.c, Smmu.c, Gpu.c, Qhe2.c, Dload.c, Pon.c, Wdog.c,
  DbgUart.c, PsciProbe.c, UsbProbe.c, UsbSid0.c; list in Op8El2Internal.h).
  Dispatcher.c keeps the hook helper, H1/H2 and the probe stage marks;
  DxeMain.c keeps H3/H4 and DxeMark.  Same order and conditions as before:
    entry point  what CoreDispatcher did when it started, before the first
                 driver: QheeEl2SmmuPrepare (EL2), the QHE2 notify
                 registration (EL1 and EL2), QheeEl2ResetStubPrepare, the
                 dispatch watchdog arming (compiled out).  Now after PcdDxe
                 and still before HALIOMMUDxe (APRIORI).
    DriverStart  DxeProbeDriver, which CoreDispatcher called right before H1
    EbsBegin     QheeEl2UsbProbe (0), which DxeMain.c called right before H3
    EbsLast      QheeEl2SmmuHandoff, which DxeMain.c called right before H4,
                 and the calls it ended with, in the same order, EL2 only
  So the protocol is installed at EL1 too (the change to the first paragraph
  above): the probe marks ran at EL1, and the other three callbacks check the
  EL themselves as the code in Dispatcher.c did.  DriverStart takes the
  driver's file path (OP8_DXE_CORE_HOOK_REVISION 0x00020000).  The probe
  ordinal no longer counts PcdDxe and Op8El2Dxe (重構計畫, risks).
  Every QHEE_EL2_* switch reaches this driver only (Op8El2Config.h defaults,
  -D from build-desktop.py through build-op8el2.sh).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/Op8Lib.h>
#include <Protocol/Op8DxeCoreHook.h>
#include "Op8El2Internal.h"

 #if QHEE_EL2_MEMPROTECT_SCM
//
// RamManagerDxe's FILE_GUID (SiliciumPkg Drivers/RamManagerDxe; the RAM
// image's RamSafe replacement, build-ram.sh, keeps it).
//
STATIC CONST EFI_GUID  mOp8RamManagerDxeFile = {
  0xF4C010C0, 0x96F1, 0x4B49, { 0xBF, 0xDA, 0xE9, 0x82, 0xB8, 0x07, 0xF4, 0x4E }
};

STATIC BOOLEAN  mOp8MemProtectDone = FALSE;

STATIC
BOOLEAN
Op8SameGuid (
  IN CONST EFI_GUID  *A,
  IN CONST EFI_GUID  *B
  )
{
  UINTN  Index;

  if ((A->Data1 != B->Data1) || (A->Data2 != B->Data2) || (A->Data3 != B->Data3)) {
    return FALSE;
  }

  for (Index = 0; Index < 8; Index++) {
    if (A->Data4[Index] != B->Data4[Index]) {
      return FALSE;
    }
  }

  return TRUE;
}

 #endif

STATIC
VOID
EFIAPI
Op8El2DriverStart (
  IN EFI_DEVICE_PATH_PROTOCOL  *FilePath
  )
{
  DxeProbeDriver (FilePath);                   // CoreDispatcher called it right before H1 (Probe.c)
}

STATIC
VOID
EFIAPI
Op8El2DriverDone (
  IN CONST EFI_GUID  *FileGuid
  )
{
 #if QHEE_EL2_MEMPROTECT_SCM
  UINT64  X0;
  UINT64  X1;
  UINT32  Resumes;

  if (mOp8MemProtectDone || (FileGuid == NULL) || !Op8SameGuid (FileGuid, &mOp8RamManagerDxeFile) || !Op8IsEl2 ()) {
    return;
  }

  mOp8MemProtectDone = TRUE;
  QheeEl2MemProtectScm (&X0, &X1, &Resumes);   // was at EBS in Dispatcher.c (el2k19, 開發記錄)
  Op8El2MemWipe (X0, X1, Resumes);             // wipes when SCM 6/8 reports the PMIC bit set, or when forced (test)
 #else
  (VOID)FileGuid;
 #endif
}

STATIC
VOID
EFIAPI
Op8El2EbsBegin (
  VOID
  )
{
  // DxeMain.c CoreExitBootServices made this call right before H3 (UsbProbe.c)
  // el2k11 (2026-12-10): no-op unless QHEE_EL2_USB_PROBE (Dispatcher.c); USB state before the EBS handlers
  QheeEl2UsbProbe (0);
}

STATIC
VOID
EFIAPI
Op8El2EbsLast (
  VOID
  )
{
  //
  // EL2 Windows boot (2026-12-09, el2c): hand Windows an APPS SMMU without
  // QHEE's stream mappings.  See QheeEl2SmmuHandoff in Dispatcher.c.
  //
  // DxeMain.c CoreExitBootServices made this call right before
  // H4; QheeEl2SmmuHandoff (now Smmu.c) returned at once at EL1 and otherwise
  // ended with the calls after it here, so they run at EL2 only, in its order.
  //
  if (!Op8IsEl2 ()) {
    return;
  }

  QheeEl2SmmuHandoff ();
  QheeEl2GpuSmmuRecord ();
  QheeEl2ArmDload ();                       // el2k: no-op unless QHEE_EL2_ARM_DLOAD; before QHE2 so it carries the record
  QheeEl2PonBootloader ();                  // el2k6: no-op unless QHEE_EL2_PON_BOOTLOADER
  QheeEl2WdogBite ();                       // el2k7: no-op unless QHEE_EL2_WDOG_BITE_MS; last, the count starts here
 #if QHEE_EL2_USB_SID0_ROUTE
  QheeEl2UsbSid0Route ();                   // el2k17 (開發記錄): SID-0 route for USB KD, after the watchdog is armed
 #endif
 #if QHEE_EL2_DSP_STREAMS
  QheeEl2StreamRoutes ();                   // QHEE's SLPI (bit 0) / ADSP (bit 1) stream entries re-created after the handoff (DspStreams.c)
                                            // + DT-generated OS-side streams (bits 2, 3); StreamRoutes.c, was QheeEl2DspStreams ()
 #endif
 #if QHEE_EL2_VENUS_FW
  QheeEl2VenusRoute ();                     // video firmware stream on its translating bank (VenusRoute.inc)
 #endif
 #if QHEE_EL2_HOST_STREAMS
  QheeEl2HostRoutes ();                     // USB-C controller and PCIe2 (modem), after every other route (HostRoutes.inc)
 #endif
  QheeEl2UsbProbe (1);                      // el2k11: no-op unless QHEE_EL2_USB_PROBE; USB state after the EBS handlers
  QheeEl2DbgUart ();                        // el2k9: no-op unless QHEE_EL2_DBG_UART; after the watchdog is armed
  QheeEl2PsciProbe ();                      // el2k10: no-op unless QHEE_EL2_PSCI_PROBE; after the watchdog is armed
  QheeEl2PublishQhe2 ();
}

STATIC OP8_DXE_CORE_HOOK_PROTOCOL  mOp8DxeCoreHook = {
  OP8_DXE_CORE_HOOK_REVISION,
  Op8El2DriverStart,
  Op8El2DriverDone,
  Op8El2EbsBegin,
  Op8El2EbsLast
};

EFI_STATUS
EFIAPI
Op8El2DxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  //
  // what CoreDispatcher did when it started (Dispatcher.c), in its
  // order.  QheeEl2SmmuPrepare skips the SMMU work at EL1; QHE2 is registered at
  // EL1 too ("Classification build", the tail of QheeEl2SmmuPrepare before).
  //
  QheeEl2SmmuPrepare ();                       // EL2: drop QHEE's UFS SMR (see above)
 #if QHEE_EL2_VENUS_FW
  QheeEl2VenusPrepare ();                      // EL2 only: the video firmware's tables in reserved memory (VenusRoute.inc)
 #endif
  QheeEl2Qhe2Register ();                      // EL1 and EL2: QHE2 when the ACPI table protocol appears (Qhe2.c)
  QheeEl2ResetStubPrepare ();                  // el2k4: no-op unless QHEE_EL2_ARM_DLOAD
  QheeDispatchWatchdogArm ();                  // no-op unless QHEE_DISPATCH_WATCHDOG (Probe.c)

  //
  // installed at EL1 too (it was "if (!Op8IsEl2 ()) return
  // EFI_SUCCESS;" here): DriverStart's probe marks ran at EL1 before the move.
  //
  return gBS->InstallMultipleProtocolInterfaces (
                &ImageHandle,
                &gOp8DxeCoreHookProtocolGuid,
                &mOp8DxeCoreHook,
                NULL
                );
}
