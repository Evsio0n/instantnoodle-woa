/** @file
  Op8DxeCoreHook: four call-outs from DxeCore to Op8El2Dxe.

  DxeCore (Mu_Basecore Dispatcher.c / DxeMain.c) has only these call sites; the OnePlus 8 work
  behind them lives in Op8Pkg/Drivers/Op8El2Dxe:

    DriverStart(FilePath) dispatcher loop, right before CoreStartImage (progress marks, watchdog)
    DriverDone(FileGuid)  right after CoreStartImage returns (RamManagerDxe returning is the first
                          moment all DRAM is in the memory map: the RAM wipe goes here)
    EbsBegin              CoreExitBootServices, right before the ExitBootServices event group is
                          signalled
    EbsLast               CoreExitBootServices, after every ExitBootServices handler (an event cannot
                          promise to run last): the SMMU handoff and all other EL2 steps

  Dispatcher.c finds the protocol with CoreLocateProtocol (the first success is cached) and does
  nothing while it is absent.  It repeats the GUID and the structure locally so that DxeMain.inf
  needs no Op8Pkg.dec: keep both in step.  Op8El2Dxe installs the protocol at EL1 and at EL2; the
  callbacks check the exception level themselves.

  At EbsBegin and EbsLast the memory map is already terminated (no allocation, no events) and the
  timer is off.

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
