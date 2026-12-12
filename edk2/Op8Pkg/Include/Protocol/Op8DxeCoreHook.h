/** @file
  Op8DxeCoreHook: four call-outs from DxeCore to Op8El2Dxe (重構計畫,
  2026-12-11).

  DxeCore (Mu_Basecore Dispatcher.c / DxeMain.c) keeps only these call sites;
  the OnePlus 8 EL2 work behind them lives in Op8Pkg/Drivers/Op8El2Dxe:

    DriverStart          dispatcher loop, right before CoreStartImage
                         (per-driver probe and watchdog)
    DriverDone(FileGuid) right after CoreStartImage returns (RamManagerDxe
                         returning is the first moment all DRAM is in the
                         memory map: the RAM wipe goes here)
    EbsBegin             CoreExitBootServices, right before the
                         ExitBootServices event group is signalled
    EbsLast              CoreExitBootServices, after every EBS handler and
                         after the EL2 SMMU handoff (an event cannot promise
                         to run last)

  Dispatcher.c finds the protocol with CoreLocateProtocol (first success is
  cached) and does nothing while it is absent.  It repeats the GUID and the
  structure locally so DxeMain.inf needs no Op8Pkg.dec: keep both in step.
  Op8El2Dxe installs the protocol at EL2 only.

  2026-12-11 (開發記錄): DriverStart takes the driver's file
  path (DriverEntry->FvFileDevicePath; Op8El2Dxe's DxeProbeDriver records its
  name), so OP8_DXE_CORE_HOOK_REVISION is 0x00020000.  Op8El2Dxe installs
  the protocol at EL1 too now (the per-driver probe marks ran at EL1); the
  callbacks check the EL where the code did.  The EL2 SMMU handoff that
  EbsLast followed is now EbsLast's own first call (Op8El2Dxe Smmu.c), and
  EbsBegin does the USB probe stage 0 that DxeMain.c called right before it.

  The call-outs run inside DxeCore: at EbsBegin/EbsLast the memory map is
  already terminated (no allocation, no events), timer off.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef OP8_DXE_CORE_HOOK_H_
#define OP8_DXE_CORE_HOOK_H_

#define OP8_DXE_CORE_HOOK_PROTOCOL_GUID \
  { 0x9658cec9, 0xe689, 0x44e4, { 0x96, 0xeb, 0x53, 0x2d, 0xcd, 0xf2, 0x4e, 0x7a } }

#define OP8_DXE_CORE_HOOK_REVISION  0x00020000ULL     // 0x00010000 until  (DriverStart had no argument)

typedef struct _OP8_DXE_CORE_HOOK_PROTOCOL OP8_DXE_CORE_HOOK_PROTOCOL;

typedef
VOID
(EFIAPI *OP8_DXE_CORE_HOOK_DRIVER_START)(
  IN EFI_DEVICE_PATH_PROTOCOL  *FilePath
  );

typedef
VOID
(EFIAPI *OP8_DXE_CORE_HOOK_DRIVER_DONE)(
  IN CONST EFI_GUID  *FileGuid
  );

typedef
VOID
(EFIAPI *OP8_DXE_CORE_HOOK_EBS_BEGIN)(
  VOID
  );

typedef
VOID
(EFIAPI *OP8_DXE_CORE_HOOK_EBS_LAST)(
  VOID
  );

struct _OP8_DXE_CORE_HOOK_PROTOCOL {
  UINT64                            Revision;
  OP8_DXE_CORE_HOOK_DRIVER_START    DriverStart;
  OP8_DXE_CORE_HOOK_DRIVER_DONE     DriverDone;
  OP8_DXE_CORE_HOOK_EBS_BEGIN       EbsBegin;
  OP8_DXE_CORE_HOOK_EBS_LAST        EbsLast;
};

extern EFI_GUID  gOp8DxeCoreHookProtocolGuid;

#endif // OP8_DXE_CORE_HOOK_H_
