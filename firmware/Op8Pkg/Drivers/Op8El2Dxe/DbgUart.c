/** @file
  DbgUart.c: clocks of the debug UART for the hypervisor's serial debugger, at
  ExitBootServices (QHEE_EL2_DBG_UART, 'UAR1').

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

// With its serial debugger on, Windows' hypervisor stops in a breakpoint loop on
// a start-up error instead of resetting, and the watchdog bite then keeps DRAM so
// the error can be read.  The serial transport needs no computer at the other
// end.  hvloader takes the first DBG2 serial entry of subtype 3, 9, 0xC, 0xD, 0xE
// or 0x11, so a test build must also change the firmware's entry (\_SB.UARD,
// 0xA90000, subtype 0x13) to 0x11 and enable the debugger in the BCD.
//
// The hypervisor's GENI driver does not handle clocks.  So the three GCC votes of
// uart12 (QUPv3 wrap1 SE4: APCS vote register 0x00152008, bit 20 wrap1 M AHB, bit
// 21 wrap1 S AHB, bit 26 wrap1 S4) are set here if they are not.  The SE is read
// only when all three branches report running (CBCR bit 31 clear), since a read of
// an unclocked SE stalls the bus.  It runs after the watchdog is armed, so a
// stall ends in 900E with the stage byte saying where.  The S AHB branch is gated
// by hardware when idle, so it can report off although its vote is set.
//
// Record at 0xC0001BE0 (6 x u32, between 'WDG2' and 'PONB'): 'UAR1'; vote
// register before; S4 CBCR (0x001184D4) before; S4 CBCR after; [7:0] stage
// (1 start, 2 GCC mapped, 3 GCC read, 4 votes written, 5 all three running,
// 6 SE read, 7 done), bit 8 M AHB CBCR (0x00118004) still off, bit 9 S AHB CBCR
// (0x00118008) still off, bit 10 votes were written here, bit 11 the SE was
// read, [23:16] map results;
// [31:16] GENI_STATUS (SE + 0x40) low half, [15:0] GENI_FW_REVISION_RO
// (SE + 0x68) low half ([15:8] protocol, 2 = UART).
 #if QHEE_EL2_DBG_UART && !QHEE_EL2_WDOG_BITE_MS
  #error QHEE_EL2_DBG_UART needs QHEE_EL2_WDOG_BITE_MS (the way out if the SE stalls)
 #endif

VOID
QheeEl2DbgUart (
  VOID
  )
{
 #if QHEE_EL2_DBG_UART
  volatile UINT32  *Rec;
  UINT32           Attr;
  UINT32           Got;
  UINT32           Vote;
  UINT32           Want;
  UINT32           Cbcr;
  UINT32           Flags;
  UINT32           Index;

  Rec    = (volatile UINT32 *)(UINTN)OP8_REC_UAR1_BASE;
  Rec[0] = SIGNATURE_32 ('U', 'A', 'R', '1');
  Rec[1] = 0;
  Rec[2] = 0;
  Rec[3] = 0;
  Rec[4] = 1;
  Rec[5] = 0;
  QheeSmmuClean (0xC0001BC0ULL, 0xC0001C00ULL);

  Flags = 0;
  Want  = BIT20 | BIT21 | BIT26;
  Attr  = QheeDeviceAttrIndex ();
  Got   = QheeTmpMap (0x00118000ULL, Attr);                 // GCC QUPv3 wrap1 branches
  if (Got != 0) {
    Got |= QheeTmpMap (0x00152000ULL, Attr) << 4;           // GCC APCS vote registers
  }

  Flags |= Got << 16;
  if (((Got & 0x3) == 0) || ((Got & 0x30) == 0)) {
    Rec[4] = Flags | 1;
    goto Done;
  }

  Rec[4] = Flags | 2;
  QheeSmmuClean (0xC0001BC0ULL, 0xC0001C00ULL);
  Vote   = QheeRead32 (0x00152008ULL);
  Rec[1] = Vote;
  Rec[2] = QheeRead32 (0x001184D4ULL);
  Rec[4] = Flags | 3;
  QheeSmmuClean (0xC0001BC0ULL, 0xC0001C00ULL);
  if ((Vote & Want) != Want) {
    *(volatile UINT32 *)(UINTN)0x00152008ULL = Vote | Want;
    __asm__ volatile ("dsb sy" ::: "memory");
    Flags |= BIT10;
  }

  Rec[4] = Flags | 4;
  QheeSmmuClean (0xC0001BC0ULL, 0xC0001C00ULL);
  Cbcr = BIT31;
  for (Index = 0; Index < 200000; Index++) {                // a branch needs a few clock cycles to report running
    Cbcr = QheeRead32 (0x001184D4ULL);
    if (((Cbcr | QheeRead32 (0x00118004ULL) | QheeRead32 (0x00118008ULL)) & BIT31) == 0) {
      break;
    }
  }

  Rec[3] = Cbcr;
  if ((QheeRead32 (0x00118004ULL) & BIT31) != 0) {
    Flags |= BIT8;
  }

  if ((QheeRead32 (0x00118008ULL) & BIT31) != 0) {
    Flags |= BIT9;
  }

  if (((Cbcr & BIT31) != 0) || ((Flags & (BIT8 | BIT9)) != 0)) {
    Rec[4] = Flags | 4;
    goto Done;
  }

  Rec[4] = Flags | 5;
  QheeSmmuClean (0xC0001BC0ULL, 0xC0001C00ULL);
  if (QheeTmpMap (0x00A90000ULL, Attr) != 0) {              // in the map already (QUPV3_1_GSI); 1 = was mapped
    Rec[5] = (QheeRead32 (0x00A90040ULL) << 16) | (QheeRead32 (0x00A90068ULL) & 0xFFFF);
    Flags |= BIT11;
    Rec[4] = Flags | 6;
    QheeSmmuClean (0xC0001BC0ULL, 0xC0001C00ULL);
  }

  Rec[4] = Flags | 7;

Done:
  QheeTmpUnmapAll ();
  QheeSmmuClean (0xC0001BC0ULL, 0xC0001C00ULL);
 #endif
}
