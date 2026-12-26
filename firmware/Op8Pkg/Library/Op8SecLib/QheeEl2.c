/** @file
  QHEE EL1 -> EL2 handoff, executed from the SEC phase.

  Why SEC: upstream (WOA-Project mu_andromeda_platforms, commit 203fa954
  "8150: Enable EL2 Handoff during PrePi") runs this handoff from PrePi/SEC,
  i.e. while the EL1 MMU is still off.  Two things depend on that:

   1. mem-protect stores SCTLR_EL1.M into QHEE's byte_800AAA18 and QHEE's KP
      fault handler branches on it.  With M=1 it converts the EL1 VA using
      "AT S1E1W" from EL2, whose table walk cannot reach the UEFI page tables
      in DRAM, so the hypervisor crashes.  With M=0 the VA is taken as the IPA
      and the normal allow/unprotect path runs.
   2. With the MMU off VA == PA, so fixed addresses are usable and no
      allocation services are needed.

  Flow (all at SEC, EL1 MMU off):

      build MP blob + DTB at fixed physical addresses
      notify (0x02001901)  -> QHEE parses the blob, maps the syscall page RO
      mem-protect (0x02001904) -> arms KP with SCTLR_EL1.M == 0
      paired STP into the fault slot -> KP unprotects the 0x80094000 page
      copy the stage-1 payload into QHEE's syscall slot, point the 0x02000601
      handler at it
      flush the firmware image, the stack and the syscall page to DRAM
      trigger (0x02000601) -> QHEE dispatches the payload AT EL2

  Stage 1 (AArch64/QheePayload.S) turns the EL2 MMU/caches off and jumps to
  stage 2 (in the same blob), which resets the EL2 registers QHEE left
  behind and re-enters _ModuleEntryPoint at EL2.  That entry point detects EL2
  and sets up EL2 page tables and stack itself, so the firmware carries on
  running at EL2; the second pass through PlatformInitialize() finds
  CurrentEL() == EL2 and skips this handoff.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/IoLib.h>

//
// Probe-only progress markers: these paint the framebuffer and write reserved
// DRAM on every boot, so a normal firmware must not run them.  Enable with
// -DQHEE_PROBE_MARKS=1 for probe images and RAM test variants.
//
#ifndef QHEE_PROBE_MARKS
#define QHEE_PROBE_MARKS  1
#endif

//
// Constants for THIS hyp image (OnePlus 8 / SM8250, TZ.XF.5.8-00274, dumped
// 2026-12-08, sha256 fbc289eea4105131...).  Derived with
// work/qhee-el2/tools/hyp_qhee_extract.py and the IDA dump in
// work/qhee-el2/out/op8-274-full.  They differ by -0x1000 from the
// 5.8.1-00061 image; do not reuse them for another hyp build.
//
#define QHEE_SYSCALL_PAGE    0x80094000ULL   // page holding the 45-entry dispatch table
#define QHEE_ENTRY_ADDR      (QHEE_SYSCALL_PAGE + 0x250ULL)  // id 0x02000601 entry
#define QHEE_HANDLER_SLOT    (QHEE_SYSCALL_PAGE + 0x260ULL)  // entry+0x10: the u64 handler
#define QHEE_PAYLOAD_SLOT    (QHEE_SYSCALL_PAGE + 0x688ULL)  // 0x978-byte zero run
#define QHEE_FAULT_SLOT      (QHEE_SYSCALL_PAGE + 0xA80ULL)  // any address in the page

//
// Fixed DRAM addresses for the MP blob and its DTB.  These must be ordinary
// HLOS RAM (the AC core resolves the blob's PA through the HLOS stage-2) and
// reachable with the MMU off.  0xB2C00000 is above every carved-out region in
// MemoryMapLib.c and is the address the DXE probe's AllocatePages consistently
// returned, so it is known to work with the notify call.
//
#define QHEE_MP_BLOB         0xB2C00000ULL
#define QHEE_MP_DTB          0xB2C01000ULL
#define QHEE_BLOCK_SIZE      0x1000ULL

//
// MP blob field offsets (the banner is 512 bytes in this image).
//
#define MP_BANNER_VA_OFF     (56 + 512)                // 568
#define MP_KERNEL_SIZE_OFF   (MP_BANNER_VA_OFF + 48)   // 616
#define MP_CHECKABLE_OFF     (MP_BANNER_VA_OFF + 56)   // 624
#define MP_FEATURES_OFF      (MP_BANNER_VA_OFF + 312)  // 880
//
// The asset table lives at blob+936 (u16 count) / blob+944 (40-byte entries) in
// this hyp, which collides with the upstream RO-section offset 944.  Move the
// RO entry to 984 and put the single "mp_kernel_task_struct_offsets_t" asset at
// 944; without it the KP fault path logs "task_struct sanity test failed" and
// crashes.
//
#define MP_ASSET_TABLE       944ULL
#define MP_ASSET_REL         0x300ULL                  // zeroed offsets record
#define MP_RO_SECTION        (MP_ASSET_TABLE + 40ULL)  // 984

#define RTIC_NOTIFY_SMC      0x02001901ULL
#define RTIC_NOTIFY_PARAM    0x43ULL
#define RTIC_NOTIFY_ARG      0x40ULL
#define HYP_MEM_PROTECT_SMC  0x02001904ULL
#define HYP_TRIGGER_SMC      0x02000601ULL

//
// Physical layout of this firmware, used for the pre-trigger flush and for the
// stack that stage 2 runs on (PcdCPUCoresStackBase + PcdCPUCorePrimaryStackSize).
//
#define QHEE_FD_BASE         0x9FC00000ULL
#define QHEE_FD_SIZE         0x00300000ULL
#define QHEE_STACK_BASE      0x9FF90000ULL
#define QHEE_STACK_SIZE      0x00040000ULL

//
// SEC has no console, so progress is reported as (Stage+1) white blocks painted
// straight into the framebuffer: block i sits at x = 20 + i*60, 40x60 px.
//
#define QHEE_FB_BASE         0x9C000000ULL   // "Display Reserved" in MemoryMapLib.c
#define QHEE_FB_WIDTH        1080ULL

//
// The stage-1 payload, assembled from AArch64/QheePayload.S.
//
extern CONST UINT8  QheePayloadBegin[];
extern CONST UINT8  QheePayloadEnd[];

// The SEC module's entry point; stage 2 re-enters it at EL2, where it detects
// the exception level, builds EL2 page tables and skips this handoff.
extern VOID
_ModuleEntryPoint (
  VOID
  );

VOID
QheeEl2Setup (
  VOID
  );

STATIC UINT64  mQheeResult[4];
#if QHEE_PROBE_MARKS
STATIC UINT32  mQheeLastStage;
#endif

STATIC
VOID
QheeMark (
  IN UINT32  Stage
  )
{
#if QHEE_PROBE_MARKS
  UINT64  X;
  UINT64  Y;
  UINT64  I;

  if (Stage > 13) {
    return;
  }

  for (I = 0; I <= Stage; I++) {
    for (Y = 150; Y < 210; Y++) {
      for (X = 20 + I * 60; X < 60 + I * 60; X++) {
        *(volatile UINT32 *)(UINTN)(QHEE_FB_BASE + ((Y * QHEE_FB_WIDTH) + X) * 4) =
          0x00FFFFFF;
      }
    }
  }

  mQheeLastStage = Stage;

#else
  (void)Stage;
#endif
}

/**
  Clears the on-screen marker band so leftover boxes from a previous boot cannot
  be mistaken for progress in this one.  DRAM records are cleared separately.
**/
VOID
QheeClearMarks (
  VOID
  )
{
#if QHEE_PROBE_MARKS
  UINT64  X;
  UINT64  Y;

  for (Y = 140; Y < 1200; Y += 4) {
    for (X = 0; X < QHEE_FB_WIDTH; X += 4) {
      *(volatile UINT32 *)(UINTN)(QHEE_FB_BASE + ((Y * QHEE_FB_WIDTH) + X) * 4) = 0;
    }
    __asm__ volatile (
      "dc civac, %0"
      :: "r" ((UINT64)(UINTN)(QHEE_FB_BASE + ((Y * QHEE_FB_WIDTH) + 0) * 4))
      : "memory"
      );
  }
  __asm__ volatile ("dsb sy" ::: "memory");

#else
#endif
}

VOID
QheeMarkStageRow (
  IN UINT32  Row,
  IN UINT32  Stage
  );

VOID
QheeMarkStage (
  IN UINT32  Stage
  )
{
  QheeMarkStageRow (0, Stage);
}

/**
  Progress marker that separates the two boot passes.

  SEC runs twice: once at EL1 (before the handoff) and once at EL2 (after it).
  Both passes execute the same code, so a shared marker row cannot show which
  pass drew what.  Row 0 is used at EL1 and row 3 at EL2; the box count is
  Stage + 1 either way.
**/
VOID
QheeMarkAuto (
  IN UINT32  Stage
  )
{
  UINT64  Cel;

  __asm__ volatile ("mrs %0, currentel" : "=r" (Cel));
  QheeMarkStageRow (((Cel & 0xC) == 0x8) ? 3 : 0, Stage);
}

/** Draws the stage bar.  Exported so Sec.c can trace the post-takeover pass. */
VOID
QheeMarkStageRow (
  IN UINT32  Row,
  IN UINT32  Stage
  )
{
#if QHEE_PROBE_MARKS
  UINT64  X;
  UINT64  Y;
  UINT64  I;

  //
  // Draws (Stage + 1) discrete white blocks in a row at y = 400, so the boot
  // progress is countable from a photo even when the machine hangs without
  // resetting (and therefore without a 900E dump).  Flushed to PoC because the
  // framebuffer may be mapped write-back at EL2.
  //
  if (Stage > 15) {
    return;
  }

  //
  // Also record the stage in DRAM at a per-(row,stage) address.  Unlike the
  // framebuffer this cannot be stale from a previous boot (the record area is
  // cleared at the start of each boot), so a watchdog-forced 900E dump gives an
  // authoritative picture of how far each pass got.
  //
  *(volatile UINT64 *)(UINTN)(0xC0000300ULL + ((UINT64)Row * 32 + Stage) * 8) = 1;
  __asm__ volatile (
    "dc civac, %0"
    :: "r" ((UINT64)(UINTN)(0xC0000300ULL + ((UINT64)Row * 32 + Stage) * 8))
    : "memory"
    );

  for (I = 0; I <= Stage; I++) {
    for (Y = 400 + Row * 120; Y < 460 + Row * 120; Y++) {
      for (X = 20 + I * 60; X < 60 + I * 60; X++) {
        *(volatile UINT32 *)(UINTN)(QHEE_FB_BASE + ((Y * QHEE_FB_WIDTH) + X) * 4) =
          0x00FFFFFF;
      }
    }
  }

  for (Y = 400 + Row * 120; Y < 460 + Row * 120; Y++) {
    __asm__ volatile (
      "dc civac, %0"
      :: "r" ((UINT64)(UINTN)(QHEE_FB_BASE + ((Y * QHEE_FB_WIDTH) + 20) * 4))
      : "memory"
      );
  }
  __asm__ volatile ("dsb sy" ::: "memory");

#else
  (void)Row;
  (void)Stage;
#endif
}

STATIC
VOID
QheeW32 (
  IN UINT64  Address,
  IN UINT32  Value
  )
{
  *(volatile UINT32 *)(UINTN)Address = Value;
}

STATIC
VOID
QheeW64 (
  IN UINT64  Address,
  IN UINT64  Value
  )
{
  *(volatile UINT64 *)(UINTN)Address = Value;
}

/** Clean and invalidate one range to the point of coherency. */
STATIC
VOID
QheeFlush (
  IN UINT64  Address,
  IN UINT64  Length
  )
{
  UINT64  Line;

  __asm__ volatile ("dsb sy" ::: "memory");
  for (Line = Address & ~0x3FULL; Line < Address + Length; Line += 64) {
    __asm__ volatile ("dc civac, %0" :: "r" (Line) : "memory");
  }
  __asm__ volatile ("dsb sy; ic iallu; dsb sy; isb" ::: "memory");
}

/** Current exception level (1 = EL1, 2 = EL2). */
STATIC
UINT32
QheeCurrentEl (
  VOID
  )
{
  UINT64  Value;

  __asm__ volatile ("mrs %0, currentel" : "=r" (Value));
  return (UINT32)((Value >> 2) & 0x3);
}

/** SMC with up to four arguments.  Returns x0 and keeps x1..x3 in mQheeResult. */
STATIC
UINT64
QheeSmc (
  IN  UINT64  Function,
  IN  UINT64  Arg1,
  IN  UINT64  Arg2,
  IN  UINT64  Arg3,
  IN  UINT64  Arg4
  )
{
  register UINT64 X0 __asm__ ("x0") = Function;
  register UINT64 X1 __asm__ ("x1") = Arg1;
  register UINT64 X2 __asm__ ("x2") = Arg2;
  register UINT64 X3 __asm__ ("x3") = Arg3;
  register UINT64 X4 __asm__ ("x4") = Arg4;

  __asm__ volatile (
    "smc #0"
    : "+r" (X0), "+r" (X1), "+r" (X2), "+r" (X3)
    : "r" (X4)
    : "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13",
      "x14", "x15", "x16", "x17", "memory"
    );

  mQheeResult[0] = X0;
  mQheeResult[1] = X1;
  mQheeResult[2] = X2;
  mQheeResult[3] = X3;
  return X0;
}

/**
  Builds the RTIC MP blob and the DTB that points at it.
**/
STATIC
VOID
QheeBuildBlob (
  VOID
  )
{
  CONST CHAR8  *Banner;
  UINT64        MpOffset;
  UINT64        Index;
  CONST CHAR8   Name[] = "mp_kernel_task_struct_offsets_t";

  for (Index = 0; Index < QHEE_BLOCK_SIZE; Index += 8) {
    QheeW64 (QHEE_MP_BLOB + Index, 0);
  }

  Banner = "--==!!!RTIC MP!!!==--";
  for (Index = 0; Banner[Index] != '\0'; Index++) {
    *(volatile UINT8 *)(UINTN)(QHEE_MP_BLOB + Index) = (UINT8)Banner[Index];
  }

  //
  // Offset of the blob from the syscall page, as QHEE sees it.  The notify
  // handler computes MP = B + x2 with B from DTB[8..15] and the RO asset
  // address as (start - (A-B)) + x2, so A == B == MpOffset gives an identity
  // kernel base and an RO asset of exactly the syscall page.
  //
  MpOffset = QHEE_MP_BLOB - QHEE_SYSCALL_PAGE;

  QheeW32 (QHEE_MP_BLOB + 24, 0x1E);                        // interface generation 30
  QheeW64 (QHEE_MP_BLOB + MP_BANNER_VA_OFF, MpOffset + 56); // banner VA -> blob+56
  QheeW64 (QHEE_MP_BLOB + MP_KERNEL_SIZE_OFF, 0x20000000ULL);
  QheeW32 (QHEE_MP_BLOB + MP_CHECKABLE_OFF, 1);             // map the page into HLOS

  QheeW32 (QHEE_MP_BLOB + MP_FEATURES_OFF + 24, (UINT32)MP_RO_SECTION);
  QheeW32 (QHEE_MP_BLOB + MP_FEATURES_OFF + 28, 0x48);
  QheeW64 (QHEE_MP_BLOB + MP_RO_SECTION + 24, 0);           // RO asset start = 0
  QheeW32 (QHEE_MP_BLOB + MP_RO_SECTION + 32, 0x1000);      // size = one page
  QheeW32 (QHEE_MP_BLOB + MP_RO_SECTION + 36, 0);

  for (Index = 0; Index < 32; Index++) {
    *(volatile UINT8 *)(UINTN)(QHEE_MP_BLOB + MP_ASSET_TABLE + Index) =
      (UINT8)(Index < sizeof (Name) - 1 ? Name[Index] : 0);
  }
  QheeW32 (QHEE_MP_BLOB + MP_ASSET_TABLE + 32, (UINT32)MP_ASSET_REL);
  QheeW32 (QHEE_MP_BLOB + MP_ASSET_TABLE + 36, 16);         // asset id must be 16
  *(volatile UINT16 *)(UINTN)(QHEE_MP_BLOB + 936) = 1;      // one asset
  for (Index = 0; Index < 0x48; Index++) {
    *(volatile UINT8 *)(UINTN)(QHEE_MP_BLOB + MP_ASSET_REL + Index) = 0;
  }

  QheeW64 (QHEE_MP_DTB + 0x00, MpOffset);
  QheeW64 (QHEE_MP_DTB + 0x08, MpOffset);
  QheeW32 (QHEE_MP_DTB + 0x10, (UINT32)QHEE_BLOCK_SIZE);

  QheeFlush (QHEE_MP_BLOB, QHEE_BLOCK_SIZE);
  QheeFlush (QHEE_MP_DTB, QHEE_BLOCK_SIZE);
}

/**
  Copies the stage-1 payload into QHEE's syscall slot, patches its two literals
  and points the 0x02000601 handler at it.

  The payload slot is inside the page the paired STP just unprotected, so this
  is only reachable after mem-protect + STP.
**/
STATIC
VOID
QheeInstallPayload (
  VOID
  )
{
  CONST UINT8  *Src;
  UINT8        *Dst;
  UINTN         Size;
  UINTN         Index;

  Src  = QheePayloadBegin;
  Dst  = (UINT8 *)(UINTN)QHEE_PAYLOAD_SLOT;
  Size = (UINTN)QheePayloadEnd - (UINTN)QheePayloadBegin;

  QheeMark (12);

  for (Index = 0; Index < Size; Index++) {
    Dst[Index] = Src[Index];
  }

  //
  // Patch the three literals the assembly loads.  They are the last 24 bytes
  // of the blob, in this order: {stack top, stage-2 address, progress word
  // address}.  (Patching past the end of the blob is what made the payload
  // store to address 0 and crash.)
  //
  Index = Size - 24;
  QheeW64 (QHEE_PAYLOAD_SLOT + Index, (UINT64)(UINTN)_ModuleEntryPoint);   // v98: own EL2 page tables
  QheeW64 (QHEE_PAYLOAD_SLOT + Index + 8, QHEE_MP_DTB + 0x1000);   // markers on the page AFTER the table page
  QheeW64 (QHEE_PAYLOAD_SLOT + Index + 16, QHEE_STACK_BASE + QHEE_STACK_SIZE);

  QheeMark (5);

  QheeFlush (QHEE_SYSCALL_PAGE, 0x1000);
  QheeW64 (QHEE_HANDLER_SLOT, QHEE_PAYLOAD_SLOT);
  QheeMark (6);
  QheeFlush (QHEE_SYSCALL_PAGE, 0x1000);
}

/**
  Stage 2 (v93 path): entered at EL2 with QHEE's page tables still live and the
  block covering this code patched executable.  Resets the EL2 state QHEE left
  behind, then re-enters the firmware entry point.

  HCR_EL2 becomes RW only: no stage-2, no trap routing, no TGE.  SCTLR_EL2 keeps
  its RES1 bits and drops WXN.  Everything here runs with the MMU ON, so only
  registers and the code's own page are touched.
**/
VOID
QheeEl2Setup (
  VOID
  )
{
  UINT64  Zero;
  UINT64  Hcr;
  UINT64  Sctlr;
  UINT64  Tcr;
  UINT64  Vtcr;

  Zero  = 0;
  Hcr   = 0x0000000080000000ULL;   // RW=1, VM/TGE/TSC/TVM all clear
  Sctlr = 0x0000000030C50830ULL;
  Tcr   = 0x0000000080800000ULL;
  Vtcr  = 0x0000000080000000ULL;

  __asm__ volatile (
    "msr  hcr_el2, %[hcr]\n"
    "isb\n"
    "tlbi alle1\n"
    "tlbi alle2is\n"
    "dsb  sy\n"
    "isb\n"
    "msr  cptr_el2, %[zero]\n"
    "msr  mdcr_el2, %[zero]\n"
    "msr  sctlr_el2, %[sctlr]\n"
    "msr  tcr_el2, %[tcr]\n"
    "msr  vtcr_el2, %[vtcr]\n"
    "msr  vttbr_el2, %[zero]\n"
    "msr  mair_el2, %[zero]\n"
    "msr  cntvoff_el2, %[zero]\n"
    "msr  cnthp_ctl_el2, %[zero]\n"
    "isb\n"
    :
    : [hcr] "r" (Hcr), [sctlr] "r" (Sctlr), [tcr] "r" (Tcr),
      [vtcr] "r" (Vtcr), [zero] "r" (Zero)
    : "memory"
    );

  __asm__ volatile ("b _ModuleEntryPoint" ::: "memory");
}

/**
  Runs the whole EL1 -> EL2 handoff.  Must be called with the EL1 MMU off and
  only on the primary core.  Returns only if QHEE refuses a step; on success the
  firmware re-enters at EL2 and this function is skipped by the CurrentEL check.
**/

/**
  Probes the PSCI MEM_PROTECT situation from EL1, while QHEE is still running and
  HCR_EL2.TSC makes every SMC trap to it.

  hvaa64 sends these same calls from EL2 and gets NOT_SUPPORTED for MEM_PROTECT.
  This tells us whether the answer is TZ's own limitation or a consequence of the
  EL2 takeover removing QHEE's PSCI layer.

  Records to 0xC0001BE0 and then lets the APSS watchdog bite so the record can be
  read from a 900E dump.
**/
VOID
QheeEl1PsciProbe (
  VOID
  )
{
#if QHEE_PROBE_MARKS
  volatile UINT32  *Rec = (volatile UINT32 *)(UINTN)0xC0001BE0ULL;
  volatile UINT32  *Wdt = (volatile UINT32 *)(UINTN)0x17C10000ULL;
  UINT64           Cel;
  UINT32           I;

  Rec[0] = SIGNATURE_32 ('P', 'S', 'C', '1');
  for (I = 1; I < 12; I++) {
    Rec[I] = 0xEEEEEEEEU;
  }

  __asm__ volatile ("mrs %0, currentel" : "=r" (Cel));
  Rec[6] = (UINT32)Cel;                                    // caller's CurrentEL

  QheeSmc (0x84000000ULL, 0, 0, 0, 0);                     // PSCI_VERSION
  Rec[1] = (UINT32)mQheeResult[0];

  QheeSmc (0x8400000AULL, 0x84000013ULL, 0, 0, 0);         // FEATURES(MEM_PROTECT)
  Rec[2] = (UINT32)mQheeResult[0];

  QheeSmc (0x8400000AULL, 0xC4000014ULL, 0, 0, 0);         // FEATURES(MEM_PROTECT_CHECK_RANGE)
  Rec[3] = (UINT32)mQheeResult[0];

  QheeSmc (0x84000013ULL, 1, 0, 0, 0);                     // MEM_PROTECT(1)   as hvaa64 sends it
  Rec[4] = (UINT32)mQheeResult[0];

  QheeSmc (0x84000013ULL, 0, 0, 0, 0);                     // MEM_PROTECT(0)   leave nothing asked for
  Rec[5] = (UINT32)mQheeResult[0];

  __asm__ volatile ("dc civac, %0" :: "r" ((UINT64)(UINTN)0xC0001BE0ULL) : "memory");
  __asm__ volatile ("dc civac, %0" :: "r" ((UINT64)(UINTN)0xC0001C00ULL) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory");

  //
  // APSS watchdog, 3 s bite (32768 Hz): the bite lands in 900E and the record
  // above survives.  +0x08 EN, +0x10 BARK, +0x14 BITE.
  //
  Wdt[0x08 / 4] = 0;
  Wdt[0x10 / 4] = 0x10000;                                 // bark ~2 s
  Wdt[0x14 / 4] = 0x18000;                                 // bite 3 s
  __asm__ volatile ("dsb sy" ::: "memory");
  Wdt[0x04 / 4] = 1;                                       // pet / reset counter
  __asm__ volatile ("dsb sy" ::: "memory");
  Wdt[0x08 / 4] = 1;                                       // enable
  __asm__ volatile ("dsb sy" ::: "memory");

  for ( ; ; ) {
    __asm__ volatile ("wfi" ::: "memory");
  }

#else
#endif
}

VOID
QheeEl2Handoff (
  VOID
  )
{
  // Row 1 of the on-screen markers tracks this function specifically.
  QheeMarkStageRow (1, 0);            // entered QheeEl2Handoff
  if (QheeCurrentEl () != 1) {
    QheeMarkStageRow (1, 1);          // CurrentEL != EL1, returning as designed
    return;
  }
  QheeMarkStageRow (1, 1);            // running at EL1

  QheeMark (0);
  QheeBuildBlob ();
  QheeMark (1);

  // Step 1: RTIC notify.  QHEE parses the blob and, because checkable != 0,
  // maps the syscall page into HLOS (read-only; mem-protect and the paired STP
  // are what open it for writing).
  QheeSmc (RTIC_NOTIFY_SMC, RTIC_NOTIFY_PARAM, QHEE_SYSCALL_PAGE, QHEE_MP_DTB, RTIC_NOTIFY_ARG);
  if (mQheeResult[1] != 0) {
    QheeMark (10);
    return;
  }
  QheeMark (2);

  // Step 2: mem-protect.  Because the EL1 MMU is off, QHEE records
  // SCTLR_EL1.M == 0 and its later fault takes the "VA is the IPA" path
  // instead of the AT path that cannot work from EL2.
  QheeSmc (HYP_MEM_PROTECT_SMC, 0, 0, 0, 0);
  if (mQheeResult[1] != 0) {
    QheeMark (11);
    return;
  }
  QheeMark (3);

  // Step 3: paired STP into the fault slot.  ESR_EL2.ISV is 0 only for paired
  // accesses, and that is what makes QHEE's handler unprotect the page.
  __asm__ volatile ("dsb sy" ::: "memory");
  __asm__ volatile ("stp xzr, xzr, [%0]" :: "r" (QHEE_FAULT_SLOT) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory");
  QheeMark (4);

  // Step 4: stage-1 payload in, handler repointed.
  QheeInstallPayload ();

  // Step 5: everything stage 1 and stage 2 will touch must be in DRAM, because
  // stage 1 turns the caches off before stage 2 runs.
  QheeFlush (QHEE_FD_BASE, QHEE_FD_SIZE);
  QheeFlush (QHEE_STACK_BASE, QHEE_STACK_SIZE);
  QheeFlush (QHEE_SYSCALL_PAGE, 0x1000);
  QheeMark (7);

  // Step 6: dispatch at EL2.  On success this does not return: stage 1 turns
  // EL2 off-ish and stage 2 re-enters the firmware at EL2.
  QheeSmc (HYP_TRIGGER_SMC, 1, 1, 0, 0);
  QheeMark (13);  // trigger returned: QHEE did not take the payload

  QheeW64 (QHEE_MP_DTB + 0x40, mQheeResult[0]);
  QheeFlush (QHEE_MP_DTB, 0x1000);
}

/**
  Forces a 900E dump from EL2 (see PlatformSec.c).  Lives here so the SEC module
  can reach it too.
**/
VOID
QheeForceDump (
  IN UINT64  Tag
  )
{
#if QHEE_PROBE_MARKS
  register UINT64 X0 __asm__ ("x0") = 0x02000108ULL;
  register UINT64 X1 __asm__ ("x1") = 1;
  register UINT64 X2 __asm__ ("x2") = 0;
  register UINT64 X3 __asm__ ("x3") = 0;

  *(volatile UINT64 *)(UINTN)0xC00002B0ULL = Tag;
  __asm__ volatile ("dc civac, %0" :: "r" ((UINT64)(UINTN)0xC00002B0ULL) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory");

  __asm__ volatile ("smc #0" : "+r" (X0), "+r" (X1), "+r" (X2), "+r" (X3) :: "memory");

  *(volatile UINT32 *)(UINTN)0x17C1000CULL = 0x80000;
  *(volatile UINT32 *)(UINTN)0x17C10010ULL = 0x40000;
  __asm__ volatile ("dsb sy" ::: "memory");
  *(volatile UINT32 *)(UINTN)0x17C10008ULL = 1;

  for ( ; ; ) {
    __asm__ volatile ("wfi" ::: "memory");
  }

#else
  (void)Tag;
#endif
}
