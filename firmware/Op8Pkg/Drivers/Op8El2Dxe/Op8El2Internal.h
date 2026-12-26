/** @file
  Op8El2Internal.h: what the files of Op8El2Dxe share.

    MemProtect.c    SIP SCM 6/8, which turns on TZ's PSCI MEM_PROTECT ('MPSC')
    MemWipe.c       the RAM wipe SCM 6/8 asks for ('WIPE')
    Probe.c         progress marks and the dispatch watchdog
    Smmu.c          the APPS SMMU: before the first driver, and for Windows
    StreamRoutes.c  SMMU routes of the DSPs and of Windows ('DSPS'), with
                    VenusRoute.inc and HostRoutes.inc
    Gpu.c           the Adreno SMMU record and the temporary mappings
    Qhe2.c          ACPI table 'QHE2'
    Dload.c         download mode and the ResetSystem stub ('DLD3')
    Pon.c           the PM8150 PON registers ('PONB')
    Wdog.c          the APSS watchdog ('WDG2')
    DbgUart.c       the debug UART for the hypervisor's debugger
    PsciProbe.c     what TZ answers to PSCI calls ('PSC1')
    UsbProbe.c      USB controller and PHY state around ExitBootServices
    UsbSid0.c       a route for the USB controller, for kernel debugging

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
// Registers and constants that more than one file uses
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
// StreamRoutes.c: the stream-match entries QHEE had for SLPI and ADSP, made
// again after the handoff ('DSPS'), and those Windows needs, generated from the
// phone's device tree (Op8DtStreams.h, bits 2 and 3 of QHEE_EL2_DSP_STREAMS).
//
 #if QHEE_EL2_DSP_STREAMS
VOID
QheeEl2StreamRoutes (
  VOID
  );

 #endif

//
// VenusRoute.inc, included at the end of StreamRoutes.c: the video firmware's
// own stream (SID 0x2102, mask 0x400) on a translating bank that maps device
// address 0 up to the carveout size to the video carveout, as QHEE's stage 2
// did.  QheeEl2VenusPrepare (entry point) builds the tables in reserved memory;
// QheeEl2VenusRoute (EbsLast, after QheeEl2StreamRoutes) writes the bank, S2CR
// and SMR.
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
