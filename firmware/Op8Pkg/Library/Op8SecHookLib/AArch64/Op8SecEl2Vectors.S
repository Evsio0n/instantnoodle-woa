//
// Op8SecHookLib: the OnePlus 8 SEC EL2 vector table and its recorders.
//
// Moved unchanged from SiliciumPkg Sec/AArch64/Exception.S on 2026-12-11
// (開發記錄, 重構計畫); only the address and
// magic immediates are now spelled with their Include/Op8Records.h names
// (same values, same instructions).  SecPlatformHookExceptionVectors
// (Op8SecHook.c, formerly Sec.c SecEntry) points VBAR_EL2 here on the EL2
// pass.  Everything below the next comment block is the moved text.
//
// Moved together with it, from above SecEntry in Sec.c, where it stood with no
// code under it any more (the sampler start it describes is gone; the sampler
// is SecEl2IrqException below):
//
// Starts the EL2 physical timer as a PC sampler.  The CNTHP interrupt is PPI
// 26 on the primary redistributor.  Only the minimum GIC state is touched;
// QHEE has already powered and routed the GIC for its own timer use.
//
// SPDX-License-Identifier: BSD-2-Clause-Patent
//

#include <AsmMacroLib.h>

#include <Op8Records.h>

.text

//
// EL2 exception recorder and its own vector table.
//
// SecEntry points VBAR_EL2 at SecEl2VectorTable (in the firmware image, so it
// stays reachable whether the EL2 MMU is off or on).  Every one of the 16
// entries records its index, then the common recorder writes ESR_EL2, ELR_EL2,
// FAR_EL2, SPSR_EL2 and CurrentEL to DRAM.  Finally QHEE's own vector table is
// restored and the faulting instruction is re-executed, so QHEE's handler
// takes over and produces the usual 900E dump.
//
// Recording every vector (not just Current-EL SPx sync) matters: an exception
// taken with SPSel=0 uses the SP0 entries, and an instruction abort uses a
// different syndrome class than a data abort.
//
ASM_FUNC (SecEl2SyncException)
  movz  x3, #(OP8_REC_EL2VEC_BASE >> 16), lsl #16
  movk  x3, #(OP8_REC_EL2VEC_BASE & 0xFFFF)
  str   x9, [x3]                  // vector index (entry number)
  mrs   x0, esr_el2
  str   x0, [x3, #8]
  mrs   x1, elr_el2
  str   x1, [x3, #16]
  mrs   x2, far_el2
  str   x2, [x3, #24]
  mrs   x4, spsr_el2
  str   x4, [x3, #32]
  mrs   x5, currentel
  str   x5, [x3, #40]
  movz  x6, #(OP8_REC_EL2VEC_MAGIC64 & 0xFFFF)
  movk  x6, #(OP8_REC_EL2VEC_MAGIC64 >> 16), lsl #16
  str   x6, [x3, #48]             // magic, proves the recorder ran
  dc    civac, x3
  dsb   sy

  //
  // Paint a red bar at y=760 so an EL2 fault is visible on the screen even when
  // the machine never resets and no 900E dump is possible.  The vector index is
  // encoded by how many 60 px cells are filled (index + 1 cells).
  //
  movz  x7, #(OP8_FB_EL2_FAULT_BAR >> 16), lsl #16
  movk  x7, #(OP8_FB_EL2_FAULT_BAR & 0xFFFF)   // framebuffer at (x=20, y=520): big red bar
  movz  x9, #0xFF00, lsl #16         // 0x00FF0000 red
  mov   x10, #60
4:
  mov   x11, #800                    // full-width bar per row
5:
  str   w9, [x7], #4
  subs  x11, x11, #1
  b.ne  5b
  add   x7, x7, #(4320-3200)
  subs  x10, x10, #1
  b.ne  4b

  movz  x4, #(OP8_QHEE_VECTORS >> 16), lsl #16
  movk  x4, #(OP8_QHEE_VECTORS & 0xFFFF)
  msr   vbar_el2, x4
  isb

  eret

//
// Timer-IRQ PC sampler.  Runs from the same EL2 vector table but records to a
// separate area, acknowledges the interrupt and returns without restoring
// QHEE's VBAR, so sampling continues.  After 100 samples it disables the EL2
// MMU, restores QHEE's vector table and executes BRK to obtain a 900E dump.
//
ASM_FUNC (SecEl2IrqException)
  sub   sp, sp, #80
  stp   x0, x1, [sp, #0]
  stp   x2, x3, [sp, #16]
  str   x9, [sp, #32]
  str   x30, [sp, #40]

  movz  x3, #(OP8_REC_PCSAMPLE_BASE >> 16), lsl #16
  movk  x3, #(OP8_REC_PCSAMPLE_BASE & 0xFFFF)
  str   x9, [x3, #0]              // vector index
  mrs   x0, elr_el2
  str   x0, [x3, #8]              // interrupted PC
  mrs   x0, spsr_el2
  str   x0, [x3, #16]
  mrs   x0, currentel
  str   x0, [x3, #24]
  ldr   x0, [x3, #32]
  add   x0, x0, #1
  str   x0, [x3, #32]             // sample count
  movz  x1, #(OP8_REC_PCSAMPLE_MAGIC64 & 0xFFFF)
  movk  x1, #(OP8_REC_PCSAMPLE_MAGIC64 >> 16), lsl #16
  str   x1, [x3, #40]             // magic
  dc    civac, x3
  dsb   sy

  // Acknowledge whichever group the interrupt belonged to.
  mrs   x0, icc_iar0_el1
  movz  x1, #0x3FF
  cmp   x0, x1
  b.eq  1f
  msr   icc_eoir0_el1, x0
  msr   icc_dir_el1, x0
  b     2f
1:
  mrs   x0, icc_iar1_el1
  msr   icc_eoir1_el1, x0
  msr   icc_dir_el1, x0
2:

  // Rearm the EL2 physical timer for the next sample (~50 ms).
  mrs   x1, cntfrq_el0
  mov   x2, #20
  udiv  x1, x1, x2
  cbnz  x1, 3f
  movz  x1, #0x4240
  movk  x1, #0x000F, lsl #16
3:
  msr   cnthp_tval_el2, x1
  mov   x1, #1
  msr   cnthp_ctl_el2, x1

  ldr   x0, [x3, #32]
  cmp   x0, #100
  b.lo  qhee_irq_return

  // Enough samples.  Stop the timer, make QHEE's vectors usable again (its
  // pages are XN in UEFI's later map), and force a dump through QHEE.
  msr   cnthp_ctl_el2, xzr
  movz  x1, #0x0830
  movk  x1, #0xC508, lsl #16
  movk  x1, #0x0030, lsl #32
  msr   sctlr_el2, x1             // RES1, M=0, C=0, I=0
  isb
  movz  x1, #(OP8_QHEE_VECTORS >> 16), lsl #16
  movk  x1, #(OP8_QHEE_VECTORS & 0xFFFF)
  msr   vbar_el2, x1
  isb
  brk   #0
4:
  b     4b

qhee_irq_return:
  ldp   x0, x1, [sp, #0]
  ldp   x2, x3, [sp, #16]
  ldr   x9, [sp, #32]
  ldr   x30, [sp, #40]
  add   sp, sp, #80
  eret

.section .text.SecEl2VectorTable, "ax"
.balign 2048
.globl SecEl2VectorTable
SecEl2VectorTable:
.org 0x0
  mov   x9, #0
  b     SecEl2SyncException
.org 0x80
  mov   x9, #1
  b     SecEl2IrqException
.org 0x100
  mov   x9, #2
  b     SecEl2SyncException
.org 0x180
  mov   x9, #3
  b     SecEl2SyncException
.org 0x200
  mov   x9, #4
  b     SecEl2SyncException
.org 0x280
  mov   x9, #5
  b     SecEl2IrqException
.org 0x300
  mov   x9, #6
  b     SecEl2SyncException
.org 0x380
  mov   x9, #7
  b     SecEl2SyncException
.org 0x400
  mov   x9, #8
  b     SecEl2SyncException
.org 0x480
  mov   x9, #9
  b     SecEl2IrqException
.org 0x500
  mov   x9, #10
  b     SecEl2SyncException
.org 0x580
  mov   x9, #11
  b     SecEl2SyncException
.org 0x600
  mov   x9, #12
  b     SecEl2SyncException
.org 0x680
  mov   x9, #13
  b     SecEl2IrqException
.org 0x700
  mov   x9, #14
  b     SecEl2SyncException
.org 0x780
  mov   x9, #15
  b     SecEl2SyncException
.org 0x800
.section .text
