/** @file
  Op8Lib: SMC, EL check, fixed DRAM record writes, range zeroing for the
  OnePlus 8 EL2 code (重構計畫, 2026-12-11).  See Include/Library/Op8Lib.h.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Base.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>

//
// The tags in Op8Records.h are plain hex so that Tools/op8records.py can read
// them; check them against the characters here.
//
STATIC_ASSERT (OP8_REC_MPSC_TAG == SIGNATURE_32 ('M', 'P', 'S', 'C'), "MPSC");
STATIC_ASSERT (OP8_REC_USBE_TAG == SIGNATURE_32 ('U', 'S', 'B', 'E'), "USBE");
STATIC_ASSERT (OP8_REC_USB1_TAG == SIGNATURE_32 ('U', 'S', 'B', '1'), "USB1");
STATIC_ASSERT (OP8_REC_USB2_TAG == SIGNATURE_32 ('U', 'S', 'B', '2'), "USB2");
STATIC_ASSERT (OP8_REC_USBR_TAG == SIGNATURE_32 ('U', 'S', 'B', 'R'), "USBR");
STATIC_ASSERT (OP8_REC_USBS_TAG == SIGNATURE_32 ('U', 'S', 'B', 'S'), "USBS");
STATIC_ASSERT (OP8_REC_DLD3_TAG == SIGNATURE_32 ('D', 'L', 'D', '3'), "DLD3");
STATIC_ASSERT (OP8_REC_WDG_TAG == SIGNATURE_32 ('W', 'D', 'G', '2'), "WDG2");
STATIC_ASSERT (OP8_REC_WDG_TAG_V1 == SIGNATURE_32 ('W', 'D', 'G', '1'), "WDG1");
STATIC_ASSERT (OP8_REC_UAR1_TAG == SIGNATURE_32 ('U', 'A', 'R', '1'), "UAR1");
STATIC_ASSERT (OP8_REC_PSC1_TAG == SIGNATURE_32 ('P', 'S', 'C', '1'), "PSC1");
STATIC_ASSERT (OP8_REC_PONB_TAG == SIGNATURE_32 ('P', 'O', 'N', 'B'), "PONB");
STATIC_ASSERT (OP8_REC_GPUWIN_TAG == SIGNATURE_32 ('G', 'P', 'U', '1'), "GPU1");
STATIC_ASSERT (OP8_REC_WIPE_TAG == SIGNATURE_32 ('W', 'I', 'P', 'E'), "WIPE");
STATIC_ASSERT (OP8_QHE2_SIGNATURE == SIGNATURE_32 ('Q', 'H', 'E', '2'), "QHE2");
STATIC_ASSERT (OP8_REC_DIR_MAGIC64 == SIGNATURE_64 ('O', 'P', '8', 'R', 'D', 'I', 'R', '1'), "OP8RDIR1");
STATIC_ASSERT (OP8_QHE2_LENGTH == 36U + 4U * (OP8_QHE2_GPU_WORDS + OP8_QHE2_APPS_WORDS), "QHE2 length");

VOID
EFIAPI
Op8Smc64 (
  IN OUT OP8_SMC_REGS  *Regs
  )
{
  register UINT64 X0 __asm__ ("x0") = Regs->X[0];
  register UINT64 X1 __asm__ ("x1") = Regs->X[1];
  register UINT64 X2 __asm__ ("x2") = Regs->X[2];
  register UINT64 X3 __asm__ ("x3") = Regs->X[3];
  register UINT64 X4 __asm__ ("x4") = Regs->X[4];
  register UINT64 X5 __asm__ ("x5") = Regs->X[5];
  register UINT64 X6 __asm__ ("x6") = Regs->X[6];
  register UINT64 X7 __asm__ ("x7") = Regs->X[7];

  __asm__ volatile (
    "smc #0"
    : "+r" (X0), "+r" (X1), "+r" (X2), "+r" (X3), "+r" (X4), "+r" (X5), "+r" (X6), "+r" (X7)
    :
    : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory"
    );

  Regs->X[0] = X0;
  Regs->X[1] = X1;
  Regs->X[2] = X2;
  Regs->X[3] = X3;
  Regs->X[4] = X4;
  Regs->X[5] = X5;
  Regs->X[6] = X6;
  Regs->X[7] = X7;
}

UINT64
EFIAPI
Op8CurrentEl (
  VOID
  )
{
  UINT64  El;

  __asm__ volatile ("mrs %0, currentel" : "=r" (El));
  return (El >> 2) & 3;
}

BOOLEAN
EFIAPI
Op8IsEl2 (
  VOID
  )
{
  return (BOOLEAN)(Op8CurrentEl () == 2);
}

VOID
EFIAPI
Op8RecordClean (
  IN UINT64  Base,
  IN UINT64  Length
  )
{
  UINT64  Line;
  UINT64  End;

  End = Base + Length;
  for (Line = Base & ~((UINT64)OP8_REC_CACHE_LINE - 1); Line < End; Line += OP8_REC_CACHE_LINE) {
    __asm__ volatile ("dc civac, %0" :: "r" (Line) : "memory");
  }

  __asm__ volatile ("dsb sy" ::: "memory");
}

volatile UINT32 *
EFIAPI
Op8RecordStart (
  IN UINT64  Base,
  IN UINT32  Words,
  IN UINT32  Tag
  )
{
  volatile UINT32  *Rec;
  UINT32           Index;

  Rec = (volatile UINT32 *)(UINTN)Base;
  for (Index = 0; Index < Words; Index++) {
    Rec[Index] = OP8_REC_UNWRITTEN;
  }

  Rec[0] = Tag;
  Op8RecordClean (Base, 4ULL * Words);
  return Rec;
}

VOID
EFIAPI
Op8RecordPut (
  IN UINT64  Base,
  IN UINT32  Index,
  IN UINT32  Value
  )
{
  ((volatile UINT32 *)(UINTN)Base)[Index] = Value;
  Op8RecordClean (Base + 4ULL * Index, 4);
}

VOID
EFIAPI
Op8RecordDone (
  IN UINT64  Base,
  IN UINT32  Words,
  IN UINT32  Index
  )
{
  ((volatile UINT32 *)(UINTN)Base)[Index] = OP8_REC_DONE;
  Op8RecordClean (Base, 4ULL * Words);
}

UINT64
EFIAPI
Op8ZeroRange (
  IN UINT64  Base,
  IN UINT64  Length
  )
{
  UINT64  P;
  UINT64  End;
  UINT64  Dczid;
  UINT64  Sctlr;
  UINT64  Block;

  if (Length == 0) {
    return 0;
  }

  P     = Base;
  End   = Base + Length;
  Block = 0;

  //
  // DC ZVA only with the MMU and the data cache on (SCTLR_ELx.M and .C): with
  // them off every access is Device-nGnRnE and DC ZVA takes an alignment
  // fault.  DCZID_EL0.DZP set (e.g. HCR_EL2.TDZ under a hypervisor) means
  // prohibited; BS is log2 of the block size in words.
  //
  if (Op8CurrentEl () == 2) {
    __asm__ volatile ("mrs %0, sctlr_el2" : "=r" (Sctlr));
  } else {
    __asm__ volatile ("mrs %0, sctlr_el1" : "=r" (Sctlr));
  }

  __asm__ volatile ("mrs %0, dczid_el0" : "=r" (Dczid));
  if (((Sctlr & (BIT0 | BIT2)) == (BIT0 | BIT2)) && ((Dczid & BIT4) == 0)) {
    Block = 4ULL << (Dczid & 0xF);
    if (Block > SIZE_2KB) {
      Block = 0;
    }
  }

  while ((P < End) && ((P & 15) != 0)) {
    *(volatile UINT8 *)(UINTN)P = 0;
    P++;
  }

  if (Block != 0) {
    while ((P + 16 <= End) && ((P & (Block - 1)) != 0)) {
      __asm__ volatile ("stp xzr, xzr, [%0]" :: "r" (P) : "memory");
      P += 16;
    }

    while (P + Block <= End) {
      __asm__ volatile ("dc zva, %0" :: "r" (P) : "memory");
      P += Block;
    }
  }

  while (P + 16 <= End) {
    __asm__ volatile ("stp xzr, xzr, [%0]" :: "r" (P) : "memory");
    P += 16;
  }

  while (P < End) {
    *(volatile UINT8 *)(UINTN)P = 0;
    P++;
  }

  __asm__ volatile ("dsb sy" ::: "memory");
  return Block;
}
