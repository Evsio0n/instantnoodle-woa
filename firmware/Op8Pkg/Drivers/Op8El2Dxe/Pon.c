/** @file
  Pon.c: PM8150 PON SOFT_RB_SPARE = bootloader at ExitBootServices
  (QHEE_EL2_PON_BOOTLOADER, 'PONB'), and the SPMI/PON helpers that Dload.c uses
  too.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

// Make the next reset stop in fastboot instead of booting the installed system:
// write PM8150 PON SOFT_RB_SPARE (SID 0, 0x88F) [7:1] = 2 "bootloader" (value 4,
// mask 0xfe).  Useful when testing: a failed EL2 boot then waits in fastboot.
//
// It does not keep memory for later reading.  TZ's PSCI SYSTEM_RESET cycles the
// power rails whatever PS_HOLD reset type is set (PON_REASON1 reads hard reset),
// and nothing written before the reset is intact afterwards.
//
// Record at 0xC0001BF8: u32 'PONB', u8 register before, u8 value written, u8
// result (1 written and read back, 0x80 no apps channel, 0x81 read failed, 0x82
// write failed).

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

// PM8150 SID 0 PON register: read, or write and read back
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

// The arbiter channel of PM8150 PON (SID 0 peripheral 8) that the apps processor owns, -1 if none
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
