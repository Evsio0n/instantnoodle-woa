/** @file
  Gpu.c: the Adreno SMMU record at ExitBootServices (QHE2 words 0..255, GPU
  window 0xC0001C00) and the temporary EL2 mappings it and the other
  ExitBootServices readers use (QheeTmpMap, QheeTmpUnmapAll).

  Moved verbatim from Mu_Basecore MdeModulePkg/Core/Dxe/Dispatcher/Dispatcher.c
  (開發記錄, 重構計畫, 2026-12-11) with its
  comments, which follow unchanged (they still say "Dispatcher.c",
  "CoreDispatcher", "DxeMain.c" and "stays 0 here; build-desktop.py ... sets
  it in its staged copy" where they did).  What the move changed:
    - QheeEl2GpuSmmuRecord is called from Op8El2Dxe.c's EbsLast callback
      (it was the first call after the SMR drops in QheeEl2SmmuHandoff).
    - QheeDeviceAttrIndex, QheeTmpMap, QheeTmpUnmapAll, QheeRead32,
      QheeEl2GpuSmmuRecord and mQheeGpuRec are no longer STATIC (DbgUart.c,
      UsbProbe.c, UsbSid0.c and Qhe2.c use them).  The QHE2 parts of this
      block (the ACPI table protocol, QheeQhe2Notify, QheeEl2PublishQhe2) are
      in Qhe2.c; QHEE_GPU_REC_WORDS, QHEE_APPS_REC_WORDS and QHEE_QHE2_LENGTH
      in Op8El2Internal.h (as OP8_QHE2_* of Op8Records.h, same values).
    - The GPU window address uses OP8_REC_GPUWIN_BASE (same value).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

//
// el2d, same day.  el2c got past both SMMU problems and into Windows, then
// qcdxkm8250 could not start the GPU: after the first ring submission the
// command processor never went idle (RBBM_STATUS 0x00800005, ring event 0x1E72
// from qcdx+0x1D19C, CP_RB_RPTR already equal to the write pointer), and the
// driver's own cleanup then bugchecked 0xA (KeSetEvent on an event it never
// set up).  The zap shader (PAS 13) authenticated with status 0, as at EL1, and
// the TrEE failures are the same at EL1.  Next suspect: the Adreno SMMU at
// 0x03DA0000.  At EL1 QHEE owns it as it owns the APPS one, and the daily image
// keeps GPU CX powered through ExitBootServices (--gpu-power-hold), so whatever
// QHEE left in it reaches Windows unchanged.
//
// This step only reads the Adreno SMMU; it writes nothing there.  At
// ExitBootServices, if the pages are mapped (the EL2 memory map adds
// 0x03DA0000, 64 KB) and GPU CX is on (GPUCC CX_GDSCR or CX status bit 31),
// record its global registers, stream-match table, context bank attributes and
// the first registers of each context bank.  A Windows bugcheck resets into the
// daily boot, which loses the 900E window, and reserved memory is not in a
// kernel dump; but Windows copies every ACPI table into its own memory (seen in
// the el2c MEMORY.DMP), so the record goes into ACPI table 'QHE2': installed
// empty at EL2 when the ACPI table protocol appears, filled and re-summed here,
// with a copy of the APPS records (0xC0001600..0xC0001BBF) behind it.
//   QHE2 body (u32 words after the 36-byte header):
//   [0] 'GPU1' [1] flags: 1 GPUCC mapped, 2 GR0 mapped, 4 CX on, 8 ID registers
//       sane, 0x10 GR1 mapped, 0x20 a context bank page read, 0x80 done
//   [2] CX_GDSCR [3] CX status [4] sCR0 [5] sGFSR [6] sGFSYNR0 [7] sGFSYNR1
//   [8] sIDR0 [9] sIDR1 [10] sIDR2 [11] sIDR7 [12] SMRs read [13] banks read
//   [14] page size [15] stage [16..47] SMR [48..79] S2CR [80..95] CBAR
//   [96..111] CBA2R [112..239] per bank: SCTLR, TCR2, TTBR0 lo, TTBR0 hi, TCR,
//   FSR, FAR lo, FSYNR0 [256..623] bytes 0xC0001600..0xC0001BBF
// Words 0..111 are also written to 0xC0001C00 (inside the 900E window, below
// Sec.c's 0xC0001DC0), the stage word first, in case a read stalls.
//
// el2e, same day.  el2d never reached ExitBootServices: the watchdog bit about
// 27 s in, with the APPS early record written and the GPU window empty.  The
// only other change in el2d was the EL2 memory-map entry for 0x03DA0000, so
// that entry is gone again and nothing maps the GPU SMMU during BDS.  (The
// SmmuHandoff observer cannot have been the reader: the memory map names GPU_CC
// at 0x02C90000, the SM8150 address, so its GPUCC check stays unmapped.)
// Instead, at ExitBootServices only, QheeTmpMap puts device/XN entries for the
// pages it needs into empty slots of the live EL2 tables (a 2 MB block in an
// empty level-2 slot, or a 4 KB page in an existing level-3 table; it never
// allocates), and QheeTmpUnmapAll restores every slot and invalidates the EL2
// TLB before the record is published.  Reads are ordered so that no block is
// touched before the clock that feeds it is seen running:
//   GCC_GPU_CFG_AHB_CBCR 0x00171004 bit 31 (CLK_OFF) clear, then GPUCC CX GDSC
//   on, GPU_CC_AHB_CBCR 0x03D91078 and GPU_CC_HLOS1_VOTE_GPU_SMMU 0x03D95000
//   both running, and only then the GPU SMMU.
// el2c's MEMORY.DMP showed what this is after: qcsmmu8250 at EL2 files one
// stream it did not program, SMR 0x01800003 (SID 3, mask 0x180) on context
// bank 5, as an "XBL assigned" entry; at EL1 its table has no such entry.  The
// ring the CP stopped on was ME_INIT, SET_PROTECTED_MODE 0, WAIT_FOR_IDLE, three
// REG_TO_MEM, SET_PROTECTED_MODE 1, SET_SECURE_MODE 0 (run the zap shader and
// leave secure mode), WAIT_FOR_IDLE: the CP never idles after the zap step.
//   el2e layout changes (words as above otherwise):
//   [1] flags add 0x40: GCC/GPUCC clocks seen running
//   [80..87] CBAR, [88] GCC_GPU_CFG_AHB_CBCR [89] GCC_GPU_MEMNOC_GFX_CBCR
//   [90] GCC_GPU_SNOC_DVM_GFX_CBCR [91] GPU_CC_AHB_CBCR [92] GPU_CC_HLOS1_VOTE_
//   GPU_SMMU_CBCR [93] GPU_CC_GX_GDSCR [94] temporary entries made [95] MAIR_EL2
//   [96..103] CBA2R [104] sCR1 [105] sACR [106..107] sGFAR [108] TCR_EL2
//   [109] MAIR index used [110] GCC page map result [111] GPUCC map result
//   [112..239] 8 banks x 16: SCTLR ACTLR TCR2 TTBR0(2) TTBR1(2) TCR CONTEXTIDR
//   MAIR0 MAIR1 FSR FAR(2) FSYNR0 FSYNR1
//   [240..255] for the first two banks with SCTLR.M set: bank, 0, and the first
//   three descriptors (lo, hi) of the table TTBR0 points at, if it is mapped
//
#define QHEE_GPU_SMMU           0x03DA0000ULL
#define QHEE_GCC_GPU_PAGE       0x00171000ULL
#define QHEE_GCC_GPU_CFG_AHB    0x00171004ULL
#define QHEE_GCC_GPU_MEMNOC     0x0017100CULL
#define QHEE_GCC_GPU_SNOC_DVM   0x00171018ULL
#define QHEE_GPUCC_GX_GDSCR     0x03D9100CULL
#define QHEE_GPUCC_AHB_CBCR     0x03D91078ULL
#define QHEE_GPUCC_SMMU_VOTE    0x03D95000ULL
#define QHEE_TMP_MAX            24U
#define QHEE_GPUCC_CX_GDSCR     0x03D9106CULL
#define QHEE_GPUCC_CX_STATUS    0x03D91540ULL
// QHEE_GPU_REC_WORDS 256U, QHEE_APPS_REC_WORDS 368U, QHEE_QHE2_LENGTH: Op8El2Internal.h (Qhe2.c uses them too)
#define QHEE_GPU_WINDOW_WORDS   112U

UINT32          mQheeGpuRec[QHEE_GPU_REC_WORDS];   // : Qhe2.c reads it
STATIC UINT64   *mQheeTmpSlot[QHEE_TMP_MAX];
STATIC UINT64   mQheeTmpOld[QHEE_TMP_MAX];
STATIC UINT32   mQheeTmpCount;

STATIC
BOOLEAN
QheeMapped (
  IN UINT64  Address
  )
{
  UINT64  Par;

  __asm__ volatile ("at s1e2r, %1\n isb\n mrs %0, par_el1" : "=r" (Par) : "r" (Address) : "memory");
  return (BOOLEAN)(((Par & 1) == 0) && ((Par & 0x0000FFFFFFFFF000ULL) == (Address & ~0xFFFULL)));
}

STATIC
BOOLEAN
QheeWritable (
  IN UINT64  Address
  )
{
  UINT64  Par;

  __asm__ volatile ("at s1e2w, %1\n isb\n mrs %0, par_el1" : "=r" (Par) : "r" (Address) : "memory");
  return (BOOLEAN)(((Par & 1) == 0) && ((Par & 0x0000FFFFFFFFF000ULL) == (Address & ~0xFFFULL)));
}

//
// MAIR_EL2 index of Device-nGnRnE (else Device-nGnRE); 8 if there is none.
//
UINT32
QheeDeviceAttrIndex (
  VOID
  )
{
  UINT64  Mair;
  UINT32  Index;

  __asm__ volatile ("mrs %0, mair_el2" : "=r" (Mair));
  for (Index = 0; Index < 8; Index++) {
    if (((Mair >> (8 * Index)) & 0xFF) == 0x00) {
      return Index;
    }
  }

  for (Index = 0; Index < 8; Index++) {
    if (((Mair >> (8 * Index)) & 0xFF) == 0x04) {
      return Index;
    }
  }

  return 8;
}

STATIC
VOID
QheeTmpSet (
  IN UINT64  *Slot,
  IN UINT64  Desc
  )
{
  mQheeTmpSlot[mQheeTmpCount] = Slot;
  mQheeTmpOld[mQheeTmpCount]  = *Slot;
  mQheeTmpCount++;
  *(volatile UINT64 *)Slot = Desc;
  __asm__ volatile ("dc civac, %0\n dsb ish\n isb" :: "r" (Slot) : "memory");
}

//
// Map the 4 KB page at Pa (identity, device, XN) in the live EL2 tables without
// allocating: an empty level-2 slot gets a 2 MB block, an empty entry of an
// existing level-3 table gets a page.  Returns 1 if it was mapped already, 2 if
// mapped here (undone by QheeTmpUnmapAll), 0 if it could not be mapped.
//
UINT32
QheeTmpMap (
  IN UINT64  Pa,
  IN UINT32  AttrIndex
  )
{
  UINT64  Tcr;
  UINT64  Desc;
  UINT64  *Table;
  UINT64  *Slot;
  UINT32  VaBits;
  UINT32  Level;

  if (QheeMapped (Pa)) {
    return 1;
  }

  if ((mQheeTmpCount >= QHEE_TMP_MAX) || (AttrIndex > 7)) {
    return 0;
  }

  __asm__ volatile ("mrs %0, tcr_el2" : "=r" (Tcr));
  if (((Tcr >> 14) & 3) != 0) {
    return 0;                                   // TG0: 4 KB granule only
  }

  VaBits = 64 - (UINT32)(Tcr & 0x3F);
  Level  = (VaBits > 39) ? 0 : ((VaBits > 30) ? 1 : 2);
  __asm__ volatile ("mrs %0, ttbr0_el2" : "=r" (Desc));
  Table = (UINT64 *)(UINTN)(Desc & 0x0000FFFFFFFFF000ULL);
  for ( ; Level < 2; Level++) {
    Desc = Table[(Pa >> (39 - 9 * Level)) & 0x1FF];
    if ((Desc & 3) != 3) {
      return 0;                                 // no table below: would need an allocation
    }

    Table = (UINT64 *)(UINTN)(Desc & 0x0000FFFFFFFFF000ULL);
  }

  Slot = &Table[(Pa >> 21) & 0x1FF];
  Desc = *Slot;
  if ((Desc & 1) == 0) {
    if (!QheeWritable ((UINT64)(UINTN)Slot)) {
      return 0;
    }

    QheeTmpSet (Slot, (Pa & ~0x1FFFFFULL) | BIT54 | BIT10 | ((UINT64)AttrIndex << 2) | 1);
    return QheeMapped (Pa) ? 2 : 0;
  }

  if ((Desc & 3) != 3) {
    return 0;
  }

  Table = (UINT64 *)(UINTN)(Desc & 0x0000FFFFFFFFF000ULL);
  Slot  = &Table[(Pa >> 12) & 0x1FF];
  if (((*Slot & 1) != 0) || !QheeWritable ((UINT64)(UINTN)Slot)) {
    return 0;
  }

  QheeTmpSet (Slot, (Pa & ~0xFFFULL) | BIT54 | BIT10 | ((UINT64)AttrIndex << 2) | 3);
  return QheeMapped (Pa) ? 2 : 0;
}

VOID
QheeTmpUnmapAll (
  VOID
  )
{
  while (mQheeTmpCount > 0) {
    mQheeTmpCount--;
    *(volatile UINT64 *)mQheeTmpSlot[mQheeTmpCount] = mQheeTmpOld[mQheeTmpCount];
    __asm__ volatile ("dc civac, %0" :: "r" (mQheeTmpSlot[mQheeTmpCount]) : "memory");
  }

  __asm__ volatile ("dsb ishst\n tlbi alle2is\n dsb ish\n isb" ::: "memory");
}

UINT32
QheeRead32 (
  IN UINT64  Address
  )
{
  UINT32  Value;

  __asm__ volatile ("dmb osh" ::: "memory");
  Value = *(volatile UINT32 *)(UINTN)Address;
  __asm__ volatile ("dmb oshld" ::: "memory");
  return Value;
}

STATIC
VOID
QheeGpuStage (
  IN UINT32  Stage,
  IN UINT32  Flags
  )
{
  volatile UINT32  *Window;

  Window          = (volatile UINT32 *)(UINTN)OP8_REC_GPUWIN_BASE;
  mQheeGpuRec[15] = Stage;
  mQheeGpuRec[1]  = Flags;
  Window[0]       = SIGNATURE_32 ('G', 'P', 'U', '1');
  Window[1]       = Flags;
  Window[15]      = Stage;
  __asm__ volatile ("dsb sy" ::: "memory");
}

VOID
QheeEl2GpuSmmuRecord (
  VOID
  )
{
  volatile UINT32  *Window;
  UINT32           Flags;
  UINT32           Idr0;
  UINT32           Idr1;
  UINT32           PageSize;
  UINT32           NumPage;
  UINT32           Smrs;
  UINT32           Cbs;
  UINT32           Index;
  UINT32           Attr;
  UINT32           Got;
  UINT32           Peek;
  UINT32           Word;
  UINT64           Gr1;
  UINT64           Cb;
  UINT64           Pa;
  UINT64           Mair;
  UINT64           Tcr;
  UINT64           Table;
  UINT64           Desc;

  ZeroMem (mQheeGpuRec, sizeof (mQheeGpuRec));
  mQheeGpuRec[0] = SIGNATURE_32 ('G', 'P', 'U', '1');
  Flags          = 0;
  mQheeTmpCount  = 0;
  QheeGpuStage (1, Flags);

  Attr = QheeDeviceAttrIndex ();
  __asm__ volatile ("mrs %0, mair_el2" : "=r" (Mair));
  __asm__ volatile ("mrs %0, tcr_el2" : "=r" (Tcr));
  mQheeGpuRec[95]  = (UINT32)Mair;
  mQheeGpuRec[108] = (UINT32)Tcr;
  mQheeGpuRec[109] = Attr;

  // GCC first: it is always clocked, and says whether the GPU config bus is.
  Got              = QheeTmpMap (QHEE_GCC_GPU_PAGE, Attr);
  mQheeGpuRec[110] = Got;
  if (Got == 0) {
    goto Done;
  }

  QheeGpuStage (2, Flags);
  mQheeGpuRec[88] = QheeRead32 (QHEE_GCC_GPU_CFG_AHB);
  mQheeGpuRec[89] = QheeRead32 (QHEE_GCC_GPU_MEMNOC);
  mQheeGpuRec[90] = QheeRead32 (QHEE_GCC_GPU_SNOC_DVM);
  if ((mQheeGpuRec[88] & BIT31) != 0) {
    goto Done;                                  // CLK_OFF: GPUCC would stall the bus
  }

  Got = QheeTmpMap (QHEE_GPUCC_CX_GDSCR, Attr);
  if (Got != 0) {
    Got |= QheeTmpMap (QHEE_GPUCC_SMMU_VOTE, Attr) << 4;
  }

  mQheeGpuRec[111] = Got;
  if (((Got & 0x3) == 0) || ((Got & 0x30) == 0)) {
    goto Done;
  }

  Flags         |= 0x1;
  QheeGpuStage (0x0B, Flags);                 // GPUCC reads
  mQheeGpuRec[2]  = QheeRead32 (QHEE_GPUCC_CX_GDSCR);
  mQheeGpuRec[3]  = QheeRead32 (QHEE_GPUCC_CX_STATUS);
  mQheeGpuRec[93] = QheeRead32 (QHEE_GPUCC_GX_GDSCR);
  mQheeGpuRec[91] = QheeRead32 (QHEE_GPUCC_AHB_CBCR);
  mQheeGpuRec[92] = QheeRead32 (QHEE_GPUCC_SMMU_VOTE);
  if (((mQheeGpuRec[2] | mQheeGpuRec[3]) & BIT31) == 0) {
    goto Done;
  }

  Flags |= 0x4;
  if (((mQheeGpuRec[91] | mQheeGpuRec[92]) & BIT31) != 0) {
    goto Done;
  }

  Flags |= 0x40;
  for (Pa = QHEE_GPU_SMMU; Pa < QHEE_GPU_SMMU + 0x10000; Pa += 0x1000) {
    if (QheeTmpMap (Pa, Attr) == 0) {
      goto Done;
    }
  }

  Flags          |= 0x2;
  QheeGpuStage (3, Flags);
  mQheeGpuRec[8]  = QheeRead32 (QHEE_GPU_SMMU + 0x20);     // sIDR0
  QheeGpuStage (4, Flags);
  mQheeGpuRec[9]   = QheeRead32 (QHEE_GPU_SMMU + 0x24);    // sIDR1
  mQheeGpuRec[10]  = QheeRead32 (QHEE_GPU_SMMU + 0x28);    // sIDR2
  mQheeGpuRec[11]  = QheeRead32 (QHEE_GPU_SMMU + 0x3C);    // sIDR7
  mQheeGpuRec[4]   = QheeRead32 (QHEE_GPU_SMMU + 0x00);    // sCR0
  mQheeGpuRec[104] = QheeRead32 (QHEE_GPU_SMMU + 0x04);    // sCR1
  mQheeGpuRec[105] = QheeRead32 (QHEE_GPU_SMMU + 0x10);    // sACR
  mQheeGpuRec[106] = QheeRead32 (QHEE_GPU_SMMU + 0x40);    // sGFAR lo
  mQheeGpuRec[107] = QheeRead32 (QHEE_GPU_SMMU + 0x44);    // sGFAR hi
  mQheeGpuRec[5]   = QheeRead32 (QHEE_GPU_SMMU + 0x48);    // sGFSR
  mQheeGpuRec[6]   = QheeRead32 (QHEE_GPU_SMMU + 0x50);    // sGFSYNR0
  mQheeGpuRec[7]   = QheeRead32 (QHEE_GPU_SMMU + 0x54);    // sGFSYNR1
  Idr0             = mQheeGpuRec[8];
  Idr1             = mQheeGpuRec[9];
  if ((Idr0 == 0) || (Idr0 == MAX_UINT32) || (Idr1 == 0) || (Idr1 == MAX_UINT32)) {
    goto Done;
  }

  Flags   |= 0x8;
  Smrs     = Idr0 & 0xFF;
  Cbs      = Idr1 & 0xFF;
  PageSize = ((Idr1 & BIT31) != 0) ? 0x10000U : 0x1000U;
  NumPage  = 1U << (((Idr1 >> 28) & 7) + 1);
  if (Smrs > 32) {
    Smrs = 32;
  }

  if (Cbs > 8) {
    Cbs = 8;
  }

  mQheeGpuRec[12] = Smrs;
  mQheeGpuRec[13] = Cbs;
  mQheeGpuRec[14] = PageSize;
  QheeGpuStage (5, Flags);
  for (Index = 0; Index < Smrs; Index++) {
    if ((Idr0 & BIT27) != 0) {
      // SMS: stream matching; otherwise the SID indexes S2CR directly
      mQheeGpuRec[16 + Index] = QheeRead32 (QHEE_GPU_SMMU + 0x800 + 4 * Index);
    }

    mQheeGpuRec[48 + Index] = QheeRead32 (QHEE_GPU_SMMU + 0xC00 + 4 * Index);
  }

  Gr1 = QHEE_GPU_SMMU + PageSize;
  if (QheeMapped (Gr1)) {
    Flags |= 0x10;
    QheeGpuStage (6, Flags);
    for (Index = 0; Index < Cbs; Index++) {
      mQheeGpuRec[80 + Index] = QheeRead32 (Gr1 + 4 * Index);           // CBAR
      mQheeGpuRec[96 + Index] = QheeRead32 (Gr1 + 0x800 + 4 * Index);   // CBA2R
    }
  }

  Peek = 0;
  for (Index = 0; Index < Cbs; Index++) {
    Cb = QHEE_GPU_SMMU + (UINT64)NumPage * PageSize + (UINT64)Index * PageSize;
    if (!QheeMapped (Cb)) {
      continue;
    }

    Flags |= 0x20;
    QheeGpuStage (0x10 + Index, Flags);
    Word                     = 112 + 16 * Index;
    mQheeGpuRec[Word + 0]  = QheeRead32 (Cb + 0x00);   // SCTLR
    mQheeGpuRec[Word + 1]  = QheeRead32 (Cb + 0x04);   // ACTLR
    mQheeGpuRec[Word + 2]  = QheeRead32 (Cb + 0x10);   // TCR2
    mQheeGpuRec[Word + 3]  = QheeRead32 (Cb + 0x20);   // TTBR0 lo
    mQheeGpuRec[Word + 4]  = QheeRead32 (Cb + 0x24);   // TTBR0 hi
    mQheeGpuRec[Word + 5]  = QheeRead32 (Cb + 0x28);   // TTBR1 lo
    mQheeGpuRec[Word + 6]  = QheeRead32 (Cb + 0x2C);   // TTBR1 hi
    mQheeGpuRec[Word + 7]  = QheeRead32 (Cb + 0x30);   // TCR
    mQheeGpuRec[Word + 8]  = QheeRead32 (Cb + 0x34);   // CONTEXTIDR
    mQheeGpuRec[Word + 9]  = QheeRead32 (Cb + 0x38);   // MAIR0
    mQheeGpuRec[Word + 10] = QheeRead32 (Cb + 0x3C);   // MAIR1
    mQheeGpuRec[Word + 11] = QheeRead32 (Cb + 0x58);   // FSR
    mQheeGpuRec[Word + 12] = QheeRead32 (Cb + 0x60);   // FAR lo
    mQheeGpuRec[Word + 13] = QheeRead32 (Cb + 0x64);   // FAR hi
    mQheeGpuRec[Word + 14] = QheeRead32 (Cb + 0x68);   // FSYNR0
    mQheeGpuRec[Word + 15] = QheeRead32 (Cb + 0x6C);   // FSYNR1

    // First descriptors of the table an enabled bank walks (DRAM, if mapped).
    Table = (((UINT64)mQheeGpuRec[Word + 4] << 32) | mQheeGpuRec[Word + 3]) & 0x0000FFFFFFFFF000ULL;
    if (((mQheeGpuRec[Word] & BIT0) != 0) && (Peek < 2) && (Table != 0) && QheeMapped (Table)) {
      mQheeGpuRec[240 + 8 * Peek] = Index;
      for (Got = 0; Got < 3; Got++) {
        Desc                                    = *(volatile UINT64 *)(UINTN)(Table + 8 * Got);
        mQheeGpuRec[242 + 8 * Peek + 2 * Got] = (UINT32)Desc;
        mQheeGpuRec[243 + 8 * Peek + 2 * Got] = (UINT32)(Desc >> 32);
      }

      Peek++;
    }
  }

Done:
  mQheeGpuRec[94] = mQheeTmpCount;
  QheeTmpUnmapAll ();
  Flags |= 0x80;
  mQheeGpuRec[1] = Flags;
  Window         = (volatile UINT32 *)(UINTN)OP8_REC_GPUWIN_BASE;
  for (Index = 2; Index < QHEE_GPU_WINDOW_WORDS; Index++) {
    if (Index != 15) {
      Window[Index] = mQheeGpuRec[Index];
    }
  }

  QheeGpuStage (0xFF, Flags);
  QheeSmmuClean (OP8_REC_GPUWIN_BASE, OP8_REC_GPUWIN_BASE + 4 * QHEE_GPU_WINDOW_WORDS);
}
