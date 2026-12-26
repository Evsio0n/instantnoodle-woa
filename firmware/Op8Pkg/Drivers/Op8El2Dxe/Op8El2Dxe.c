/** @file
  Op8El2Dxe.c: entry point and the callbacks DxeCore makes into this driver.

  The driver is in APRIORI right after PcdDxe, so its protocol
  (OP8_DXE_CORE_HOOK_PROTOCOL) exists before HALIOMMUDxe and every later
  driver starts.  It is installed at EL1 and at EL2: the probe marks work at
  both, everything else checks the exception level itself.

    entry point   prepare the APPS SMMU (EL2), register the QHE2 table, prepare
                  the ResetSystem stub
    DriverStart   progress marks, before each driver starts
    DriverDone    SIP SCM 6/8 and the RAM wipe it asks for, once, when
                  RamManagerDxe returns: the first moment all DRAM is in the
                  memory map (QHEE_EL2_MEMPROTECT_SCM)
    EbsBegin      USB probe, before the ExitBootServices handlers run
    EbsLast       hand the APPS SMMU to Windows, then the other EL2 steps, last
                  of all in ExitBootServices

  Which file does what is listed in Op8El2Internal.h.  The QHEE_EL2_* switches
  default to 0 in Op8El2Config.h; a build sets them with -D.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/Op8Lib.h>
#include <Protocol/Op8DxeCoreHook.h>
#include "Op8El2Internal.h"

 #if QHEE_EL2_MEMPROTECT_SCM
//
// FILE_GUID of RamManagerDxe (SiliciumPkg Drivers/RamManagerDxe)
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
  DxeProbeDriver (FilePath);                   // marks for test builds (Probe.c)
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
  QheeEl2MemProtectScm (&X0, &X1, &Resumes);   // turns on TZ's MEM_PROTECT (MemProtect.c)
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
  // USB state before the ExitBootServices handlers; nothing without QHEE_EL2_USB_PROBE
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
  // Give Windows an APPS SMMU without QHEE's stream mappings.  The calls after
  // QheeEl2SmmuHandoff rely on it and run at EL2 only.
  //
  if (!Op8IsEl2 ()) {
    return;
  }

  QheeEl2SmmuHandoff ();
  QheeEl2GpuSmmuRecord ();
  QheeEl2ArmDload ();                       // QHEE_EL2_ARM_DLOAD; before QHE2, which carries its record
  QheeEl2PonBootloader ();                  // QHEE_EL2_PON_BOOTLOADER
  QheeEl2WdogBite ();                       // QHEE_EL2_WDOG_BITE_MS; the steps after it could stall
 #if QHEE_EL2_USB_SID0_ROUTE
  QheeEl2UsbSid0Route ();                   // SID 0 for kernel debugging over USB (UsbSid0.c)
 #endif
 #if QHEE_EL2_DSP_STREAMS
  QheeEl2StreamRoutes ();                   // the DSPs and their Windows drivers (StreamRoutes.c)
 #endif
 #if QHEE_EL2_VENUS_FW
  QheeEl2VenusRoute ();                     // video firmware stream on its translating bank (VenusRoute.inc)
 #endif
 #if QHEE_EL2_HOST_STREAMS
  QheeEl2HostRoutes ();                     // USB-C controller and PCIe2 (modem), after every other route (HostRoutes.inc)
 #endif
  QheeEl2UsbProbe (1);                      // QHEE_EL2_USB_PROBE; USB state after the ExitBootServices handlers
  QheeEl2DbgUart ();                        // QHEE_EL2_DBG_UART
  QheeEl2PsciProbe ();                      // QHEE_EL2_PSCI_PROBE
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
  // Before the first driver that uses the SMMU.  QheeEl2SmmuPrepare does nothing
  // at EL1; QHE2 is registered at EL1 too, so Windows can tell which level it got.
  //
  QheeEl2SmmuPrepare ();                       // EL2 only: drop QHEE's UFS entry (Smmu.c)
 #if QHEE_EL2_VENUS_FW
  QheeEl2VenusPrepare ();                      // EL2 only: the video firmware's tables in reserved memory (VenusRoute.inc)
 #endif
  QheeEl2Qhe2Register ();                      // EL1 and EL2: QHE2 when the ACPI table protocol appears (Qhe2.c)
  QheeEl2ResetStubPrepare ();                  // QHEE_EL2_ARM_DLOAD
  QheeDispatchWatchdogArm ();                  // QHEE_DISPATCH_WATCHDOG (Probe.c)

  //
  // Installed at EL1 too: DriverStart's progress marks are used there.
  //
  return gBS->InstallMultipleProtocolInterfaces (
                &ImageHandle,
                &gOp8DxeCoreHookProtocolGuid,
                &mOp8DxeCoreHook,
                NULL
                );
}
