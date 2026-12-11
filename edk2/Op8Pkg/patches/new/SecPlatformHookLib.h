/** @file
  SecPlatformHookLib: optional platform call-outs from the SiliciumPkg SEC
  phase (Sec/Sec.c, Sec/AArch64/ArchSec.c) and from the libraries SEC links
  in (SiliciumPkg MemoryInitPeiLib, QcomPkg PlatformPeiLib, EmbeddedPkg
  PrePiLib, UefiCpuPkg ArmMmuLib).

  Why this class exists (2026-12-11): the OnePlus 8
  EL1 -> EL2 takeover needs progress words, marker rows and exception records
  in fixed DRAM during SEC, read after the fact from a 900E dump.  Those used
  to be written straight from Sec.c and the libraries above (QheeMark*,
  QheeTrace, QTRACE, raw stores), which tied generic code to one phone and
  to a symbol only Kona's PlatformSecLib exported.  The generic code now
  calls these hooks; what they do is the platform's business.

  Where this header lives and why: SiliciumPkg owns SecMain and every caller
  of these hooks, so the class is declared here, next to PlatformSecLib.h,
  with generic names only (no platform, SoC or hypervisor names).  A header
  in a platform package (Op8Pkg) would have made SiliciumPkg, and every
  device built from it, depend on that platform.  Instances:

    SiliciumNullPkg/Library/SecPlatformHookLibNull   does nothing (the default
                                                     in SiliciumPkg.dsc.inc)
    Op8Pkg/Library/Op8SecHookLib                     OnePlus 8 records and
                                                     markers (instantnoodle.dsc)

  Rules for an instance:
    - Every hook must work with the MMU and the data cache off (SecEntry calls
      SecPlatformHookEntry before it touches the caches) and must not use
      PCDs, HOBs, memory allocation or the serial port.
    - ArmMmuLib is also linked into DXE drivers (ArmCpuDxe, RamManagerDxe),
      so SecPlatformHookTrace and SecPlatformHookRecord can run after SEC as
      well.  Make the instance BASE and keep those two self-contained.
    - A hook returns normally; the caller's behaviour must not depend on it.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef _SEC_PLATFORM_HOOK_LIB_H_
#define _SEC_PLATFORM_HOOK_LIB_H_

//
// Checkpoint groups for SecPlatformHookCheckpoint (Group, Step).  Step is the
// caller's own numbering inside the group (0 = entered).
//
#define SEC_HOOK_GROUP_SEC_MAIN       0   // Sec.c SecMain, both passes if SEC runs twice
#define SEC_HOOK_GROUP_INIT_MEMORY    1   // Sec.c InitializeMemory
#define SEC_HOOK_GROUP_PLATFORM_PEIM  2   // PlatformPeiLib PlatformPeim
#define SEC_HOOK_GROUP_DXE_LOAD       3   // PrePiLib LoadDxeCoreFromFfsFile

//
// Record ids for SecPlatformHookRecord (Id, Value0..Value3).  The values are
// listed in the order the caller passes them; unused values are 0.
//
#define SEC_HOOK_RECORD_MEMMAP_SORTED   1   // MemoryInitPei ValidateMemoryMap: count, descriptor pointer, [0].Address
#define SEC_HOOK_RECORD_MEMMAP_PAIR     2   // MemoryInitPei ValidateMemoryMap: current address, length, next address, length
#define SEC_HOOK_RECORD_MEMMAP_INVALID  3   // MemoryInitPei ValidateMemoryMap: the map is invalid, CpuDeadLoop follows
#define SEC_HOOK_RECORD_MMU_REGION      4   // ArmMmuLib ArmConfigureMmu: MemoryTable->PhysicalBase, ->Length
#define SEC_HOOK_RECORD_MMU_BLOCK       5   // ArmMmuLib UpdateRegionMappingRecursive: Level, RegionStart, RegionEnd, BlockEnd

/**
  First thing in SecEntry, before the data cache is disabled and before any
  other hook.  The MMU and caches are as the previous boot stage left them.
**/
VOID
EFIAPI
SecPlatformHookEntry (
  VOID
  );

/**
  One progress code.  Callers use it as a "last code reached" trace word.

  @param[in] Code  The caller's code.
**/
VOID
EFIAPI
SecPlatformHookTrace (
  IN UINT64  Code
  );

/**
  SecEntry, right after the stack range has been invalidated and before the FD
  range is: a platform whose earlier boot stage can leave stale cache lines
  for memory SEC is about to use (for example the region the HOB list is built
  in) invalidates them here.
**/
VOID
EFIAPI
SecPlatformHookCacheMaintenance (
  VOID
  );

/**
  SecEntry, right after ArmWriteVBar (SecVectorTable).  A platform that wants
  its own vectors for an exception level SEC runs at installs them here.
**/
VOID
EFIAPI
SecPlatformHookExceptionVectors (
  VOID
  );

/**
  First thing in SecMain, before PlatformInitialize.
**/
VOID
EFIAPI
SecPlatformHookMainEntry (
  VOID
  );

/**
  A checkpoint inside one of the SEC_HOOK_GROUP_* groups.

  @param[in] Group  SEC_HOOK_GROUP_*.
  @param[in] Step   The caller's step number in that group.
**/
VOID
EFIAPI
SecPlatformHookCheckpoint (
  IN UINT32  Group,
  IN UINT32  Step
  );

/**
  Raw values from a caller, identified by a SEC_HOOK_RECORD_* id.

  @param[in] Id      SEC_HOOK_RECORD_*.
  @param[in] Value0  First value (see the id).
  @param[in] Value1  Second value.
  @param[in] Value2  Third value.
  @param[in] Value3  Fourth value.
**/
VOID
EFIAPI
SecPlatformHookRecord (
  IN UINT32  Id,
  IN UINT64  Value0,
  IN UINT64  Value1,
  IN UINT64  Value2,
  IN UINT64  Value3
  );

/**
  First thing in SecCommonExceptionEntry (the SEC default exception handler),
  before the message is printed.

  @param[in] Type  The exception type SecCommonExceptionEntry was given.
  @param[in] LR    The link register SecCommonExceptionEntry was given.
**/
VOID
EFIAPI
SecPlatformHookException (
  IN UINT32  Type,
  IN UINTN   LR
  );

#endif /* _SEC_PLATFORM_HOOK_LIB_H_ */
