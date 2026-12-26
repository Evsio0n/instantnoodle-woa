/** @file
  Op8Lib: small helpers shared by the OnePlus 8 EL2 code (重構計畫,
  2026-12-11).  BASE library, no dependencies: usable from SEC (MMU off) and
  from DXE.

    Op8Smc64         one SMC with x0..x7 in and out (x8..x17 clobbered), as
                     Dispatcher.c QheeEl2MemProtectScm issues it
    Op8CurrentEl /   CurrentEL and "running at EL2"
    Op8IsEl2
    Op8Record*       fixed DRAM records (Op8Records.h) in the pattern
                     Dispatcher.c uses: pre-fill 0xDEADDEAD, tag in word 0,
                     clean every 64-byte line to DRAM (DC CIVAC, DSB SY)
                     after each write, so a reset or 900E read sees it
    Op8ZeroRange     zero a range: DC ZVA blocks when DCZID_EL0 allows them,
                     STP of XZR pairs otherwise and for the edges.  DC ZVA
                     needs Normal memory: never use it on Device/MMIO.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef OP8_LIB_H_
#define OP8_LIB_H_

typedef struct {
  UINT64    X[8];     // in: x0..x7 for the call; out: x0..x7 as returned
} OP8_SMC_REGS;

/**
  Issues SMC #0 with Regs->X[0..7] in x0..x7 and stores x0..x7 back.

  @param[in, out]  Regs  Registers in and out.
**/
VOID
EFIAPI
Op8Smc64 (
  IN OUT OP8_SMC_REGS  *Regs
  );

/**
  @return  CurrentEL >> 2 (1 = EL1, 2 = EL2).
**/
UINT64
EFIAPI
Op8CurrentEl (
  VOID
  );

/**
  @retval TRUE   Running at EL2.
  @retval FALSE  Running at EL1 (under QHEE).
**/
BOOLEAN
EFIAPI
Op8IsEl2 (
  VOID
  );

/**
  Cleans and invalidates [Base, Base + Length) to the point of coherency,
  one 64-byte line at a time, then DSB SY.
**/
VOID
EFIAPI
Op8RecordClean (
  IN UINT64  Base,
  IN UINT64  Length
  );

/**
  Starts a record: Words u32 of OP8_REC_UNWRITTEN, Tag in word 0, cleaned.

  @return  The record as a u32 array.
**/
volatile UINT32 *
EFIAPI
Op8RecordStart (
  IN UINT64  Base,
  IN UINT32  Words,
  IN UINT32  Tag
  );

/**
  Writes one u32 of a record and cleans its line.
**/
VOID
EFIAPI
Op8RecordPut (
  IN UINT64  Base,
  IN UINT32  Index,
  IN UINT32  Value
  );

/**
  Writes OP8_REC_DONE at Index and cleans the whole record (Words u32).
**/
VOID
EFIAPI
Op8RecordDone (
  IN UINT64  Base,
  IN UINT32  Words,
  IN UINT32  Index
  );

/**
  Zeroes [Base, Base + Length) of Normal (cacheable) memory.

  @return  The DC ZVA block size used in bytes, 0 if only STP was used.
**/
UINT64
EFIAPI
Op8ZeroRange (
  IN UINT64  Base,
  IN UINT64  Length
  );

#endif // OP8_LIB_H_
