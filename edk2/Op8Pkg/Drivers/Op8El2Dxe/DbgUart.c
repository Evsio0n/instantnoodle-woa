/** @file
  DbgUart.c: debug UART clocks for the hypervisor's serial debugger at
  ExitBootServices (QHEE_EL2_DBG_UART, 'UAR1').

  Moved verbatim from Mu_Basecore MdeModulePkg/Core/Dxe/Dispatcher/Dispatcher.c
  (開發記錄, 重構計畫, 2026-12-11) with its
  comments, which follow unchanged (they still say "Dispatcher.c",
  "CoreDispatcher", "DxeMain.c" and "stays 0 here; build-desktop.py ... sets
  it in its staged copy" where they did).  What the move changed:
    - The QHEE_EL2_* default that stood here ("#ifndef ... #define ... 0")
      is in Op8El2Config.h; build-desktop.py gives the switch to the
      staged Op8El2Dxe compile (build-op8el2.sh -D), no longer to
      Dispatcher.c.  The #error checks kept their place and text.
    - QheeEl2DbgUart is called from Op8El2Dxe.c's EbsLast callback in its old
      place (after the watchdog arming); no longer STATIC.  The record
      address uses OP8_REC_UAR1_BASE (same value).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

//
// el2k9 (2026-12-10, 開發記錄): hvaa64's own debugger on the phone's debug
// UART, so that it stops on its start-up error instead of resetting.
//
// Why a UART: with the hypervisor debugger on the network transport (啟動工具
// #2118) hvaa64 never left the transport start, so it never reached the error.
// Its serial transport (loader-block type 1) needs no host: sub_2FC5D8 picks a
// driver by DBG2 subtype and the SDM845 GENI one (hvaa64 RVA 0x3256E0) only
// waits for GENI_STATUS bit 0 to clear and writes the SE's registers.  With the
// transport up, KeRaiseSystemError goes to "breakpoint loop follows" instead
// of PSCI SYSTEM_RESET, and the watchdog bite above then keeps DRAM for the
// read.  hvloader (sub_18000F858) takes the first DBG2 serial entry whose
// subtype is 3, 9, 0xC, 0xD, 0xE or 0x11; the firmware's entry 0 (\_SB.UARD,
// 0xA90000) is 0x13, so build-desktop.py --hv-serial also stages that entry
// as 0x11 (dbg2-uart-subtype.py) and uses the BCD copy local-hvser.bcd.
//
// What this does at ExitBootServices: the GENI driver touches the SE with no
// clock handling of its own, so the three GCC votes of uart12 (QUPv3 wrap1 SE4:
// APCS vote register 0x00152008, bit 20 wrap1 M AHB, bit 21 wrap1 S AHB, bit 26
// wrap1 S4) are set if they are not, and the state is recorded.  The SE is
// read only when all three branches report running (CBCR bit 31 clear), since
// a read of an unclocked SE stalls the bus.  Runs after the watchdog is armed,
// so a stall here still ends in 900E with the stage byte saying where.
//
// Record at 0xC0001BE0 (6 x u32, between 'WDG2' and 'PONB'): 'UAR1'; vote
// register before; S4 CBCR (0x001184D4) before; S4 CBCR after; [7:0] stage
// (1 start, 2 GCC mapped, 3 GCC read, 4 votes written, 5 all three running,
// 6 SE read, 7 done), bit 8 M AHB CBCR (0x00118004) still off, bit 9 S AHB CBCR
// (0x00118008) still off, bit 10 votes were written here, bit 11 the SE was
// read, [23:16] map results;
// [31:16] GENI_STATUS (SE + 0x40) low half, [15:0] GENI_FW_REVISION_RO
// (SE + 0x68) low half ([15:8] protocol, 2 = UART).
//
// Results.  啟動工具 #2122 (watchdog 10 s): the debugger came up (hvaa64 byte
// 0x746E0 = 1, state 0x97A24 = 3, transport stage 0x75A24 = 7).  Record 'UAR1'
// 0x063D83FF 0x00102601 0x00102601 0x00110204 0: the three votes were set
// already and S4 was running; the S AHB branch reports off (it is gated by
// hardware when idle), so the SE was not read here and nothing was written.
// hvaa64 was then waiting for a debugger's answer to its load-symbols report:
// three tries of 5 s (sub_220E28, count 0x75A38, time 0x75A30), after which it
// marks the debugger absent (0x746E1 = 0) and goes on.  啟動工具 #2123 (watchdog
// 31 s) got past that wait: hvaa64 stopped in its breakpoint loop with the
// record KeRaiseSystemError 0x22 (0, 0x8003, 0x84000013, -1); see el2k10.
//
// QHEE_EL2_DBG_UART stays 0 here; build-desktop.py --hv-serial (RAM variants
// only, with --el2-wdog) sets it in its staged copy.
//
// (: the QHEE_EL2_DBG_UART default is in Op8El2Config.h)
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
