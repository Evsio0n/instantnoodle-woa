/** @file
  Pon.c: PM8150 PON SOFT_RB_SPARE = bootloader at ExitBootServices
  (QHEE_EL2_PON_BOOTLOADER, 'PONB'), and the SPMI/PON helpers it and
  QheeEl2ArmDload (Dload.c) use.

  Moved verbatim from Mu_Basecore MdeModulePkg/Core/Dxe/Dispatcher/Dispatcher.c
  (開發記錄, 重構計畫, 2026-12-11) with its
  comments, which follow unchanged (they still say "Dispatcher.c",
  "CoreDispatcher", "DxeMain.c" and "stays 0 here; build-desktop.py ... sets
  it in its staged copy" where they did).  What the move changed:
    - The QHEE_EL2_* default that stood here ("#ifndef ... #define ... 0")
      is in Op8El2Config.h; build-desktop.py gives the switch to the
      staged Op8El2Dxe compile (build-op8el2.sh -D), no longer to
      Dispatcher.c.  The #error checks kept their place and text.
    - QheeEl2PonBootloader is called from Op8El2Dxe.c's EbsLast callback in
      its old place in the chain.  It and QheeSpinUs, QheePonReg,
      QheePonChannel (Dload.c uses them) are no longer STATIC.  The record
      address uses OP8_REC_PONB_BASE (same value).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

//
// el2k6 (2026-12-10, RAM test only): read the Hyper-V state after its reset.
// el2k..el2k5 showed download mode cannot catch that reset: hvaa64 calls PSCI
// SYSTEM_RESET itself from EL2 (its reset routine, RVA 0x229AD8), and TZ
// treats that as a clean reboot.  But PS_HOLD is a warm reset, so DRAM keeps
// its contents, and hvaa64's KeRaiseSystemError (RVA 0x206AF0) leaves the
// code and four parameters in its .data (image + 0xBB060..0xBB088).  So:
// at ExitBootServices write PM8150 PON SOFT_RB_SPARE (SID 0, 0x88F) [7:1] = 2
// "bootloader" (value 4, mask 0xfe, as the firmware's ReturnFastboot and
// op8pon Mode 9), so the reset stops in stock fastboot instead of booting the
// daily system over that memory; el2-run.py then RAM-boots the v205 residue
// reader (forces a 900E from SEC at once) and reads DRAM over Sahara.
// QHEE_EL2_PON_BOOTLOADER stays 0 here; build-desktop.py --el2-pon-bootloader
// (RAM variants only) sets it in its staged copy.  Record at 0xC0001BF8: u32
// 'PONB', u8 register before, u8 value written, u8 result (1 written and
// read back, 0x80 no apps channel, 0x81 read failed, 0x82 write failed).
//
// Result (啟動工具 #2115 and #2116, el2k6-pm, 開發記錄): the write works
// (before 0x00, written 0x04, result 1) and the Hyper-V reset does stop in
// stock fastboot, 43 s after the RAM boot.  But the first line above is wrong:
// DRAM does not keep its contents.  PMIC_PON reads PON_REASON1 = hard reset,
// POFF_REASON1 = PS_HOLD: TZ's PSCI SYSTEM_RESET power-cycles the rails, the
// PS_HOLD type this code saw as warm is not what TZ uses.  In 8 GiB read back
// nothing written before the reset was intact (this record's own tag lost
// bits).  That is also why el2k..el2k5 lost the download-mode cookie.  So this
// flag only serves to stop a failed EL2 boot in fastboot; it reads no state.
//
// (: the QHEE_EL2_PON_BOOTLOADER default is in Op8El2Config.h)

 #if QHEE_EL2_ARM_DLOAD || QHEE_EL2_PON_BOOTLOADER
VOID
QheeSpinUs (
  IN UINT32  Us
  )
{
  UINT64  Freq;
  UINT64  Start;
  UINT64  Now;

  __asm__ volatile ("mrs %0, cntfrq_el0" : "=r" (Freq));
  __asm__ volatile ("isb\n mrs %0, cntpct_el0" : "=r" (Start) : : "memory");
  do {
    __asm__ volatile ("isb\n mrs %0, cntpct_el0" : "=r" (Now) : : "memory");
  } while (Now - Start < Freq / 1000000 * Us);
}

#define QHEE_SPMI_CORE      0x0C440000ULL  // channel n's peripheral: 0x900 + 4n, [19:8]
#define QHEE_SPMI_CNFG      0x0C40A000ULL  // channel n's writer: 0x700 + 4n, [2:0] (0 = apps)
#define QHEE_SPMI_OBSERVER  0x0E600000ULL  // reads, 0x80 per channel
#define QHEE_SPMI_CHNLS     0x0C600000ULL  // writes, 0x10000 per channel

STATIC
BOOLEAN
QheeSpmiDone (
  IN UINT64  Ch
  )
{
  UINT32  St;
  UINTN   Index;

  for (Index = 0; Index < 2000; Index++) {
    St = *(volatile UINT32 *)(UINTN)(Ch + 8);
    if (St & 1) {
      return (St & 0xE) == 0;               // done, and not failed, denied or dropped
    }

    QheeSpinUs (1);
  }

  return FALSE;
}

// PM8150 SID 0 PON register: read, or write and read back (ReturnFastboot.c pon_reg)
BOOLEAN
QheePonReg (
  IN     INT32    Ch,
  IN     UINT8    Reg,
  IN     BOOLEAN  Write,
  IN OUT UINT8    *Value
  )
{
  UINT64  R;
  UINT64  W;

  R = QHEE_SPMI_OBSERVER + 0x80ULL * (UINT64)Ch;
  W = QHEE_SPMI_CHNLS + 0x10000ULL * (UINT64)Ch;
  if (Write) {
    *(volatile UINT32 *)(UINTN)(W + 0x10) = *Value;
    *(volatile UINT32 *)(UINTN)W          = (UINT32)Reg << 4;
    if (!QheeSpmiDone (W)) {
      return FALSE;
    }
  }

  *(volatile UINT32 *)(UINTN)R = 1u << 27 | (UINT32)Reg << 4;
  if (!QheeSpmiDone (R)) {
    return FALSE;
  }

  if (Write) {
    return (UINT8)*(volatile UINT32 *)(UINTN)(R + 0x18) == *Value;
  }

  *Value = (UINT8)*(volatile UINT32 *)(UINTN)(R + 0x18);
  return TRUE;
}

// the apps-owned arbiter channel of PM8150 PON (SID 0 peripheral 8), -1 if none
INT32
QheePonChannel (
  VOID
  )
{
  UINT32  Map;
  INT32   N;

  if ((*(volatile UINT32 *)(UINTN)QHEE_SPMI_CORE >> 28) != 5) {
    return -1;
  }

  for (N = 0; N < 512; N++) {
    Map = *(volatile UINT32 *)(UINTN)(QHEE_SPMI_CORE + 0x900 + 4 * (UINT64)N);
    if ((Map != 0) && (((Map >> 8) & 0xFFF) == 0x008) &&
        ((*(volatile UINT32 *)(UINTN)(QHEE_SPMI_CNFG + 0x700 + 4 * (UINT64)N) & 7) == 0))
    {
      return N;
    }
  }

  return -1;
}

 #endif

VOID
QheeEl2PonBootloader (
  VOID
  )
{
 #if QHEE_EL2_PON_BOOTLOADER
  volatile UINT32  *Rec;
  volatile UINT8   *Bytes;
  INT32            Ch;
  UINT8            Before;
  UINT8            Val;

  Rec      = (volatile UINT32 *)(UINTN)OP8_REC_PONB_BASE;
  Bytes    = (volatile UINT8 *)(UINTN)0xC0001BFCULL;
  Rec[0]   = SIGNATURE_32 ('P', 'O', 'N', 'B');
  Before   = 0xEE;
  Val      = 0xEE;
  Ch       = QheePonChannel ();
  if (Ch < 0) {
    Bytes[2] = 0x80;
  } else if (!QheePonReg (Ch, 0x8F, FALSE, &Before)) {
    Bytes[2] = 0x81;
  } else {
    Val      = (Before & 0x01) | 0x04;
    Bytes[2] = QheePonReg (Ch, 0x8F, TRUE, &Val) ? 1 : 0x82;
  }

  Bytes[0] = Before;
  Bytes[1] = Val;
  Bytes[3] = 0;
  QheeSmmuClean (0xC0001BC0ULL, 0xC0001C00ULL);
 #endif
}
