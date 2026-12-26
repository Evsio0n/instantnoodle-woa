/** @file
  Op8El2Internal.h: what the Op8El2Dxe files share (重構計畫,
  開發記錄, 2026-12-11).

    MemProtect.c  QheeEl2MemProtectScm  SIP SCM 6/8 ('MPSC'), moved from
                                        Dispatcher.c
    MemWipe.c     Op8El2MemWipe         the RAM wipe SCM 6/8 asks for ('WIPE')

  Both exist only with QHEE_EL2_MEMPROTECT_SCM (Op8El2Config.h); Op8El2Dxe.c
  calls them from its DriverDone callback when RamManagerDxe returns.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef OP8_EL2_INTERNAL_H_
#define OP8_EL2_INTERNAL_H_

#include <Op8El2Config.h>

#if QHEE_EL2_MEMPROTECT_SCM

/**
  Issues SIP SCM 6/8 (enables TZ's PSCI MEM_PROTECT) and writes 'MPSC'.

  @param[out]  X0       x0 returned (status, 0 = success).
  @param[out]  X1       x1 returned (1 = PMIC 0x6009 bit 7 was already set).
  @param[out]  Resumes  how many QCOM_SCM_INTERRUPTED returns were resumed.
**/
VOID
QheeEl2MemProtectScm (
  OUT UINT64  *X0,
  OUT UINT64  *X1,
  OUT UINT32  *Resumes
  );

/**
  Decides on and does the RAM wipe after SCM 6/8 and writes 'WIPE'.

  @param[in]  ScmX0       x0 SCM 6/8 returned.
  @param[in]  ScmX1       x1 SCM 6/8 returned; 1 asks for the wipe.
  @param[in]  ScmResumes  QCOM_SCM_INTERRUPTED resumes, for the record.
**/
VOID
Op8El2MemWipe (
  IN UINT64  ScmX0,
  IN UINT64  ScmX1,
  IN UINT32  ScmResumes
  );

#endif

//
// Iteration 25 (開發記錄, 重構計畫, 2026-12-11): the rest of
// the EL2 code that was in Mu_Basecore Dispatcher.c, one file per block (each
// file's header says what the move changed):
//
//   Probe.c      DxeProbeDriver, QheeDispatchWatchdogArm, QheeProbeForceDump
//   Smmu.c       QheeSmmuClean, QheeEl2SmmuPrepare, QheeEl2SmmuHandoff
//   Gpu.c        QheeDeviceAttrIndex, QheeTmpMap, QheeTmpUnmapAll, QheeRead32,
//                QheeEl2GpuSmmuRecord, mQheeGpuRec
//   Qhe2.c       QheeEl2Qhe2Register, QheeEl2PublishQhe2
//   Dload.c      QheeScmFast, QheeEl2ResetStubPrepare, QheeEl2ArmDload
//   Pon.c        QheeSpinUs, QheePonReg, QheePonChannel, QheeEl2PonBootloader
//   Wdog.c       QheeEl2WdogBite
//   DbgUart.c    QheeEl2DbgUart
//   PsciProbe.c  QheeEl2PsciProbe
//   UsbProbe.c   QheeEl2UsbProbe
//   UsbSid0.c    QheeEl2UsbSid0Route
//
// Op8El2Dxe.c calls them from its entry point (what CoreDispatcher did before
// the first driver), DriverStart, EbsBegin and EbsLast.  Functions another
// file uses are no longer STATIC; their #if guards are the ones they had.
// The defines below were in Dispatcher.c and are used by two files each; the
// ones with an Op8Records.h name use it (same values).
//
#include <Op8Records.h>

#define QHEE_SMMU_GR0           0x15000000ULL
#define QHEE_SMMU_MAX_SMR       OP8_SMMU_MAX_SMR      // 160U
#define QHEE_GPU_REC_WORDS      OP8_QHE2_GPU_WORDS    // 256U
#define QHEE_APPS_REC_WORDS     OP8_QHE2_APPS_WORDS   // 368U, 0xC0001600..0xC0001BBF
#define QHEE_QHE2_LENGTH        OP8_QHE2_LENGTH       // (36U + 4U * (QHEE_GPU_REC_WORDS + QHEE_APPS_REC_WORDS))
#define QHEE_TCSR_BOOT_MISC     0x01FD3000ULL

// Probe.c
VOID
QheeProbeForceDump (
  IN UINT64  Tag
  );

VOID
DxeProbeDriver (
  IN EFI_DEVICE_PATH_PROTOCOL  *FilePath
  );

VOID
QheeDispatchWatchdogArm (
  VOID
  );

// Smmu.c
VOID
QheeSmmuClean (
  IN UINT64  Start,
  IN UINT64  End
  );

VOID
QheeEl2SmmuPrepare (
  VOID
  );

VOID
QheeEl2SmmuHandoff (
  VOID
  );

// Gpu.c
extern UINT32  mQheeGpuRec[QHEE_GPU_REC_WORDS];

UINT32
QheeDeviceAttrIndex (
  VOID
  );

UINT32
QheeTmpMap (
  IN UINT64  Pa,
  IN UINT32  AttrIndex
  );

VOID
QheeTmpUnmapAll (
  VOID
  );

UINT32
QheeRead32 (
  IN UINT64  Address
  );

VOID
QheeEl2GpuSmmuRecord (
  VOID
  );

// Qhe2.c
VOID
QheeEl2Qhe2Register (
  VOID
  );

VOID
QheeEl2PublishQhe2 (
  VOID
  );

// Dload.c
 #if QHEE_EL2_ARM_DLOAD || QHEE_EL2_WDOG_BITE_MS
UINT64
QheeScmFast (
  IN  UINT64  Function,
  IN  UINT64  ArgInfo,
  IN  UINT64  Arg0,
  IN  UINT64  Arg1,
  OUT UINT64  *Result1
  );

 #endif

VOID
QheeEl2ResetStubPrepare (
  VOID
  );

VOID
QheeEl2ArmDload (
  VOID
  );

// Pon.c
 #if QHEE_EL2_ARM_DLOAD || QHEE_EL2_PON_BOOTLOADER
VOID
QheeSpinUs (
  IN UINT32  Us
  );

BOOLEAN
QheePonReg (
  IN     INT32    Ch,
  IN     UINT8    Reg,
  IN     BOOLEAN  Write,
  IN OUT UINT8    *Value
  );

INT32
QheePonChannel (
  VOID
  );

 #endif

VOID
QheeEl2PonBootloader (
  VOID
  );

// Wdog.c
VOID
QheeEl2WdogBite (
  VOID
  );

// DbgUart.c
VOID
QheeEl2DbgUart (
  VOID
  );

// PsciProbe.c
VOID
QheeEl2PsciProbe (
  VOID
  );

// UsbProbe.c
VOID
QheeEl2UsbProbe (
  IN UINT32  Stage
  );

// UsbSid0.c
 #if QHEE_EL2_USB_SID0_ROUTE
VOID
QheeEl2UsbSid0Route (
  VOID
  );

 #endif

//
// DspStreams.c (開發記錄, 2026-12-11): QHEE's SLPI / ADSP
// stream-match entries re-created after the handoff ('DSPS'); exists only
// with QHEE_EL2_DSP_STREAMS, called from EbsLast right after UsbSid0.c's step.
//
// Iteration 37: the file is StreamRoutes.c and the function
// QheeEl2StreamRoutes (was QheeEl2DspStreams); it also builds the OS-side
// streams generated from the phone's device tree (Op8DtStreams.h, switch
// bits 2 and 3).  Same switch, same call site.
//
 #if QHEE_EL2_DSP_STREAMS
VOID
QheeEl2StreamRoutes (
  VOID
  );

 #endif

//
// VenusRoute.inc (2026-12-15), included at the end of StreamRoutes.c: the
// video firmware's own stream (QHEE's recorded entry in the video block,
// SID 0x2102 mask 0x400) on a translating bank that maps device address
// 0 .. carveout size to the VIDEO carveout, as QHEE's stage 2 did for VMID 14.
// QheeEl2VenusPrepare (entry point) builds the tables in reserved memory;
// QheeEl2VenusRoute (EbsLast, after QheeEl2StreamRoutes) writes the bank,
// S2CR and SMR.
//
 #if QHEE_EL2_VENUS_FW
VOID
QheeEl2VenusPrepare (
  VOID
  );

VOID
QheeEl2VenusRoute (
  VOID
  );

 #endif

//
// HostRoutes.inc, included at the end of StreamRoutes.c: the USB-C controller's
// and PCIe2's streams on one bypass bank (EbsLast, after every other route).
//
 #if QHEE_EL2_HOST_STREAMS
VOID
QheeEl2HostRoutes (
  VOID
  );

 #endif

#endif // OP8_EL2_INTERNAL_H_
