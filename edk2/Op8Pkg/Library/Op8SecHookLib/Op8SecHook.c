/** @file
  Op8SecHookLib, the SEC-only part: what SiliciumPkg Sec.c and ArchSec.c,
  QcomPkg PlatformPei.c and EmbeddedPkg PrePiLib.c did for the OnePlus 8 EL2
  takeover, moved here unchanged (2026-12-11, 開發記錄,
  重構計畫).  Each hook names the place it came from; the code
  and its comments are as they were there, with the literal addresses
  replaced by their Include/Op8Records.h names.

  The markers themselves (QheeMarkAuto, QheeMarkStageRow, QheeForceDump) are
  in the OnePlus 8 PlatformSecLib (QheeEl2.c), which the SEC module links.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/ArmLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/SecPlatformHookLib.h>

#include "Op8SecHookInternal.h"

//
// Moved from Sec.c (with the four prototypes below):
//
// On-screen / DRAM progress markers exported by PlatformSecLib.
//
VOID
QheeMarkStage (
  UINT32  Stage
  );

VOID
QheeMarkAuto (
  UINT32  Stage
  );

VOID
QheeMarkStageRow (
  UINT32  Row,
  UINT32  Stage
  );

VOID
QheeForceDump (
  UINT64  Tag
  );

//
// AArch64/Op8SecEl2Vectors.S (moved from SiliciumPkg Exception.S).
//
extern CONST UINT8 SecEl2VectorTable[];

/**
  Sec.c SecEntry, the block before "Disable Data Cache".
**/
VOID
EFIAPI
SecPlatformHookEntry (
  VOID
  )
{
  //
  // Taken-over-boot marker: proves the firmware entry point was reached after
  // the EL1 -> EL2 handoff (probe/qheeprobe images only).  Ordinary DRAM.
  //
  *(volatile UINT64 *)(UINTN)OP8_WORD_SEC_ENTRY = OP8_WORD_SEC_ENTRY_VALUE;

  //
  // Boot-epoch marker.  DRAM survives a reset, so every progress word can be
  // stale from a previous boot.  This word is written first thing on entry; if
  // it reads back as the magic, the other markers are from THIS boot.
  //
  //
  // v204: before the clear below, keep the PREVIOUS boot's DXE dispatch record
  // (0xC0000700: ordinal, name, watchdog readback; 0xC0000900: DxeMain row 6).
  // A silent hang leaves the hung driver there, and this boot's 900E dump
  // (TRACE.BIN covers 0xC0000000-0xC0002000) then carries it at 0xC0001E00 /
  // 0xC0001F00, with the previous epoch word at 0xC0001DF0 and 0xC0B1E5 at
  // 0xC0001DF8.  First (EL1) pass only: the EL2 pass would copy this boot's
  // own zeros.  MMU and D-cache are off here, so these are plain DRAM accesses.
  //
  {
    UINT64  PrevEl;
    UINTN   Cp;
    __asm__ volatile ("mrs %0, currentel" : "=r" (PrevEl));
    if (PrevEl == 0x4) {
      for (Cp = 0; Cp < OP8_REC_PREVBOOT_COPY_SIZE; Cp += 8) {
        *(volatile UINT64 *)(UINTN)(OP8_REC_PREVBOOT_ROW4 + Cp) = *(volatile UINT64 *)(UINTN)(OP8_REC_PREVBOOT_ROW4_SRC + Cp);
        *(volatile UINT64 *)(UINTN)(OP8_REC_PREVBOOT_ROW6 + Cp) = *(volatile UINT64 *)(UINTN)(OP8_REC_PREVBOOT_ROW6_SRC + Cp);
      }
      *(volatile UINT64 *)(UINTN)OP8_REC_PREVBOOT_EPOCH = *(volatile UINT64 *)(UINTN)OP8_WORD_EPOCH;
      *(volatile UINT64 *)(UINTN)OP8_REC_PREVBOOT_MARK = OP8_REC_PREVBOOT_MARK_VALUE;
      for (Cp = 0; Cp < OP8_REC_PREVBOOT_SIZE; Cp += OP8_REC_CACHE_LINE) {
        __asm__ volatile ("dc civac, %0" :: "r" ((UINT64)(UINTN)(OP8_REC_PREVBOOT_BASE + Cp)) : "memory");
      }
      __asm__ volatile ("dsb sy" ::: "memory");
    } else if (FALSE && (PrevEl == 0x8)) {
      //
      // v205 residue reader: on the EL2 pass dump at once (proven EL2 path),
      // so the 900E carries the copy made on the EL1 pass.  This image never
      // reaches DXE.  v206: disabled with FALSE; drop the FALSE to rebuild the
      // reader (it was qhee-v205-residue-reader.img).
      //
      QheeForceDump (0xECULL);
    }
  }

  //
  // Clear every record area first.  DRAM survives a reset, and stale values from
  // a previous boot repeatedly produced misleading conclusions.
  //
  {
    UINTN  Clr;
    for (Clr = 0; Clr < OP8_SEC_CLEAR_SIZE; Clr += 8) {
      *(volatile UINT64 *)(UINTN)(OP8_SEC_CLEAR_BASE + Clr) = 0;
    }
    for (Clr = 0; Clr < OP8_SEC_CLEAN_SIZE; Clr += OP8_REC_CACHE_LINE) {
      __asm__ volatile ("dc civac, %0" :: "r" ((UINT64)(UINTN)(OP8_SEC_CLEAR_BASE + Clr)) : "memory");
    }
    __asm__ volatile ("dsb sy" ::: "memory");
  }

  *(volatile UINT64 *)(UINTN)OP8_WORD_EPOCH = OP8_WORD_EPOCH_VALUE;

  {
    UINT64  ArmCel;
    __asm__ volatile ("mrs %0, currentel" : "=r" (ArmCel));

  }
  __asm__ volatile ("dc civac, %0" :: "r" ((UINT64)(UINTN)OP8_WORD_EPOCH) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory");
}

/**
  Sec.c SecEntry, between the stack and the FD invalidates.
**/
VOID
EFIAPI
SecPlatformHookCacheMaintenance (
  VOID
  )
{
  // The DXE Heap holds the HOB list.  Invalidate it as well: XBL/QHEE left
  // stale cache lines for these addresses, and once ArmConfigureMmu turns the
  // data cache back on those stale lines would shadow the HOBs that
  // HobConstructor just wrote with the cache off.
  InvalidateDataCacheRange ((VOID *)(UINTN)OP8_DXE_HEAP_BASE, OP8_DXE_HEAP_SIZE);
  SecPlatformHookTrace (7);
}

/**
  Sec.c SecEntry, after ArmWriteVBar (SecVectorTable).
**/
VOID
EFIAPI
SecPlatformHookExceptionVectors (
  VOID
  )
{
  //
  // At EL2 point VBAR_EL2 at our own 16-entry vector table in the firmware
  // image.  Every entry records the vector index, ESR/ELR/FAR, SPSR and
  // CurrentEL to DRAM, then hands the fault back to QHEE for a 900E dump.
  //
  if (ArmReadCurrentEL () == AARCH64_EL2) {
    __asm__ volatile ("msr vbar_el2, %0" :: "r" ((UINT64)(UINTN)SecEl2VectorTable) : "memory");
    __asm__ volatile ("isb" ::: "memory");
  }
}

/**
  Sec.c SecMain, the block after QheeTrace (0x10) (now SecPlatformHookTrace)
  and before PlatformInitialize.
**/
VOID
EFIAPI
SecPlatformHookMainEntry (
  VOID
  )
{
  {
    UINT64  PassCel;
    __asm__ volatile ("mrs %0, currentel" : "=r" (PassCel));
    *(volatile UINT64 *)(UINTN)OP8_WORD_PASS =
      ((PassCel & 0xC) == 0x8) ? OP8_WORD_PASS_EL2 : OP8_WORD_PASS_EL1;   // 0x600E = EL2 pass
    __asm__ volatile ("dc civac, %0" :: "r" ((UINT64)(UINTN)OP8_WORD_PASS) : "memory");
    __asm__ volatile ("dsb sy" ::: "memory");
  }
  QheeMarkAuto (0);    // SecMain entered

#if QHEE_PROBE_MARKS
  //
  // Probe build only: arm the APSS watchdog right at the start of SecMain so
  // that a hang anywhere after this point still leaves DRAM intact and lands
  // in 900E, where the per-stage record rows can be read.
  //   +0x08 EN, +0x0C STS, +0x10 BARK, +0x14 BITE (32768 Hz)
  //
  #define QHEE_SEC_TRACE_WDOG_MS  25000U
  {
    volatile UINT32  *Wdt = (volatile UINT32 *)(UINTN)OP8_APSS_WDT_BASE;
    UINT32           Ticks;

    Ticks = (QHEE_SEC_TRACE_WDOG_MS * OP8_APSS_WDT_HZ) / 1000U;
    Wdt[OP8_APSS_WDT_EN / 4] = 0;
    __asm__ volatile ("dsb sy" ::: "memory");
    Wdt[OP8_APSS_WDT_RST / 4] = 1;
    Wdt[OP8_APSS_WDT_BARK / 4] = Ticks - (Ticks / 8U);
    Wdt[OP8_APSS_WDT_BITE / 4] = Ticks;
    __asm__ volatile ("dsb sy" ::: "memory");
    Wdt[OP8_APSS_WDT_EN / 4] = 1;
    __asm__ volatile ("dsb sy" ::: "memory");
  }
#endif
}

/**
  The marker calls of Sec.c (SecMain, InitializeMemory), PlatformPei.c and
  PrePiLib.c.  The row numbers are the OnePlus 8 marker rows
  (Op8Records.h OP8_REC_MARKS_*).
**/
VOID
EFIAPI
SecPlatformHookCheckpoint (
  IN UINT32  Group,
  IN UINT32  Step
  )
{
  switch (Group) {
    case SEC_HOOK_GROUP_SEC_MAIN:
      // Sec.c SecMain: QheeMarkAuto picks row 0 on the EL1 pass, row 3 on
      // the EL2 pass.
      QheeMarkAuto (Step);
      break;

    case SEC_HOOK_GROUP_INIT_MEMORY:
      // Sec.c InitializeMemory: row 2.
      QheeMarkStageRow (2, Step);
      break;

    case SEC_HOOK_GROUP_PLATFORM_PEIM:
      //
      // Moved from QcomPkg PlatformPei.c:
      //
      // Progress marker exported by the SEC module (PlatformSecLib).  Row 4 is the
      // PlatformPeim row: 0 = entry, 1 = BuildFvHob, 2 = GetXblHobAddresses,
      // 3 = BuildXblHobs.
      //
#if QHEE_PROBE_MARKS
      QheeMarkStageRow (4, Step);
#endif
      break;

    case SEC_HOOK_GROUP_DXE_LOAD:
      //
      // Moved from EmbeddedPkg PrePiLib.c:
      //
      // Progress markers exported by the SEC module: row 5 tracks DXE Core loading.
      //
#if QHEE_PROBE_MARKS
      QheeMarkStageRow (5, Step);
#endif
      break;

    default:
      break;
  }
}

/**
  ArchSec.c SecCommonExceptionEntry, the block before the message.
**/
VOID
EFIAPI
SecPlatformHookException (
  IN UINT32  Type,
  IN UINTN   LR
  )
{
  UINT64 CurrentEl;
  UINT64 Esr;
  UINT64 Far;
  UINT64 Spsr;

  //
  // Record the exception to DRAM before anything else, so a 900E dump shows
  // the real EL1/EL2 crash site.  Without this the default handler only prints
  // to the serial port and spins, which looks like a hang.
  //
  __asm__ volatile ("mrs %0, currentel" : "=r" (CurrentEl));
  Esr  = 0;
  Far  = 0;
  Spsr = 0;
  if ((CurrentEl & 0xC) == 0x4) {
    __asm__ volatile ("mrs %0, esr_el1"  : "=r" (Esr));
    __asm__ volatile ("mrs %0, far_el1"  : "=r" (Far));
    __asm__ volatile ("mrs %0, spsr_el1" : "=r" (Spsr));
  } else if ((CurrentEl & 0xC) == 0x8) {
    __asm__ volatile ("mrs %0, esr_el2"  : "=r" (Esr));
    __asm__ volatile ("mrs %0, far_el2"  : "=r" (Far));
    __asm__ volatile ("mrs %0, spsr_el2" : "=r" (Spsr));
  }

  {
    volatile UINT64 *Rec;
    Rec = (volatile UINT64 *)(UINTN)OP8_REC_ARCHEXC_BASE;
    Rec[0] = OP8_REC_ARCHEXC_MAGIC64;      // magic
    Rec[1] = Type;
    Rec[2] = LR;
    Rec[3] = Esr;
    Rec[4] = Far;
    Rec[5] = Spsr;
    Rec[6] = CurrentEl;
    __asm__ volatile ("dc civac, %0" :: "r" ((UINT64)(UINTN)Rec) : "memory");
    __asm__ volatile ("dsb sy" ::: "memory");
  }
}
