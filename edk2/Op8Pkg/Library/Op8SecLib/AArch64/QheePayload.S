/** @file
  EL2 takeover payload: make the firmware's blocks executable in QHEE's page
  tables, retire QHEE from EL2, and re-enter the firmware with the MMU off.

  NOTE: an earlier attempt built its own EL2 identity map here and enabled the
  MMU before jumping.  That reliably hung at the TLBI step, so the takeover never
  completed; this is the known-good variant that does reach the firmware at EL2.
  See 開發記錄 for that history.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <AsmMacroLib.h>

//
// Patches the L2 block descriptor for the 2 MiB block containing \va so the
// firmware can execute from QHEE's page tables.  Clobbers x2..x8.
//
.macro QHEE_PATCH_BLOCK va
  movz  x3, #((\va) >> 16), lsl #16
  movk  x3, #((\va) & 0xFFFF)
  mrs   x2, ttbr0_el2
  ubfx  x2, x2, #12, #36
  lsl   x2, x2, #12
  ubfx  x4, x3, #30, #9
  add   x7, x2, x4, lsl #3
  ldr   x5, [x7]                     // L1 descriptor
  and   x6, x5, #3
  cmp   x6, #3
  b.ne  qhee_fail
  ubfx  x2, x5, #12, #36
  lsl   x2, x2, #12
  ubfx  x4, x3, #21, #9
  add   x7, x2, x4, lsl #3
  ldr   x5, [x7]                     // L2 block descriptor
  and   x6, x5, #1
  cmp   x6, #1
  b.ne  qhee_fail
  mov   x8, #1
  lsl   x8, x8, #53
  bic   x5, x5, x8                   // PXN = 0
  lsl   x8, x8, #1
  bic   x5, x5, x8                   // XN  = 0
  bic   x5, x5, #0xC0                // AP  = 00 (RW at EL2)
  orr   x5, x5, #0x400               // AF  = 1
  str   x5, [x7]
  dsb   sy
  tlbi  vale2is, x3
  dsb   sy
.endm

ASM_FUNC (QheePayloadBegin)
  ldr   x10, qhee_lit_entry
  ldr   x11, qhee_lit_mark
  ldr   x13, qhee_lit_stack

  mov   x12, #0x1111
  str   x12, [x11]
  dsb   sy

  QHEE_PATCH_BLOCK 0x9FC00000
  QHEE_PATCH_BLOCK 0x9FE00000

  // Clear WXN so the writable firmware blocks become executable.
  mrs   x12, sctlr_el2
  mov   x8, #1
  lsl   x8, x8, #19
  bic   x12, x12, x8
  msr   sctlr_el2, x12
  isb
  tlbi  alle2is
  dsb   sy
  isb

  mov   x12, #0x2222
  str   x12, [x11]
  dc    civac, x11
  dsb   sy

  // Retire QHEE from EL2: no stage 2, no SMC trapping, no leftover timers.
  movz  x12, #0x8000, lsl #16
  msr   hcr_el2, x12
  isb
  msr   cptr_el2, xzr
  msr   mdcr_el2, xzr
  msr   vttbr_el2, xzr
  msr   cntvoff_el2, xzr
  msr   cnthp_ctl_el2, xzr
  msr   ich_hcr_el2, xzr
  isb
  dsb   sy
  tlbi  alle1
  tlbi  alle2
  dsb   sy
  isb

  mov   x12, #0x3333
  str   x12, [x11]
  dc    civac, x11
  dsb   sy

  // EL2 MMU and caches off, then into the firmware at PA == VA.
  movz  x12, #0x0830
  movk  x12, #0xC508, lsl #16
  movk  x12, #0x0030, lsl #32
  msr   sctlr_el2, x12
  isb

  mov   sp, x13
  br    x10

qhee_fail:
  mov   x12, #0xDEAD
  str   x12, [x11]
  dsb   sy
  movz  x0, #0x3254
  movk  x0, #0x454C, lsl #16
  ret

  .balign 8
qhee_lit_entry:
  .quad 0
qhee_lit_mark:
  .quad 0
qhee_lit_stack:
  .quad 0
ASM_FUNC (QheePayloadEnd)
