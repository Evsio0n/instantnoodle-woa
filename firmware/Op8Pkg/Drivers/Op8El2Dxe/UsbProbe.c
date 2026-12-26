/** @file
  UsbProbe.c: USB30 controller and PHY state before and after the ExitBootServices handlers, and
  one bounded DWC3 soft reset (QHEE_EL2_USB_PROBE, 'USB1', 'USB2', 'USBR').

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

// For tests only: what the ExitBootServices handlers leave of the USB controller for Windows'
// kernel debugger.  The debugger's USB transport drives the DWC3 at 0x0A600000 in device mode and
// touches only DWC3 registers: it does not handle clocks, power domains or PHYs, and its wait on
// DCTL.CSFTRST has no bound.  So the state is recorded twice: stage 0 just before the handlers run,
// stage 1 after them.
//
// The DWC3 and QSCRATCH are read only when the GDSC is on (bit 31) and the master, cfg_noc and
// aggre branches run (CBCR bit 31 clear), and the PHYs only when phy_aux and phy_com_aux run too,
// since a read of an unclocked block stalls the bus.  Stage 0 arms the watchdog first, so a stalled
// read still ends in 900E; the handoff arms it again and the count restarts there.
 #if QHEE_EL2_USB_PROBE && !QHEE_EL2_WDOG_BITE_MS
  #error QHEE_EL2_USB_PROBE needs QHEE_EL2_WDOG_BITE_MS (stage 0 arms the watchdog, and the bite is how the record is read)
 #endif

//
// A DWC3 soft reset completes only with the PHY clocks (UTMI from the HS PHY, PIPE from the QMP
// PHY).  So both stages read the PHYs' power and reset registers, and stage 1 then sets
// DCTL.CSFTRST once and polls bit 30 for at most 200 ms.  Nothing else is written to the DWC3, and
// nothing to the PHYs.
//
// Register sources (Linux v6.6):
//   arch/arm64/boot/dts/qcom/sm8250.dtsi: usb_1_hsphy 0x088e3000; usb_1_qmpphy 0x088e9000, DP_COM
//   0x088e8000, USB3 PCS 0x088e9c00.
//   drivers/phy/qualcomm/phy-qcom-snps-femto-v2.c (HS PHY): UTMI_CTRL5 0x50 (POR BIT(1)),
//   HS_PHY_CTRL_COMMON0 0x54 (SIDDQ BIT(2)), HS_PHY_CTRL2 0x64 (USB2_SUSPEND_N BIT(2), _SEL BIT(3)),
//   CFG0 0x94 (UTMI_PHY_DATAPATH_CTRL_OVERRIDE_EN BIT(0), UTMI_PHY_CMN_CTRL_OVERRIDE_EN BIT(1)).
//   PWRDOWN_CTRL 0xa4 (PWRDOWN_B BIT(0)) is only in later Qualcomm drivers and not confirmed for this
//   PHY, so it goes to 'USBR' and not to the main record.
//   drivers/phy/qualcomm/phy-qcom-qmp.h and phy-qcom-qmp-pcs-v4.h (QMP): DP_COM SW_RESET 0x04,
//   POWER_DOWN_CTRL 0x08, RESET_OVRD_CTRL 0x1c; PCS SW_RESET 0x000, PCS_STATUS1 0x014,
//   POWER_DOWN_CONTROL 0x040, START_CONTROL 0x044.  Bits: SW_RESET BIT(0) (1 = in reset), SW_PWRDN
//   BIT(0) (0 = powered down), SERDES_START BIT(0), PCS_START BIT(1); RESET_OVRD_CTRL SW_DPPHY_RESET
//   BIT(0), _MUX BIT(1), SW_USB3PHY_RESET BIT(2), _MUX BIT(3).
//
// Records 'USB1' 0xC0001480 (stage 0) and 'USB2' 0xC0001500 (stage 1), 32 x u32 each:
//   [0] tag; [1] progress: 0xEEEE0000 | n just before word n is read (0xEEEE0021 before HS PHY CFG0,
//   0xEEEE0020 before PWRDOWN_CTRL), 0xBBBB0000 DWC3/QSCRATCH skipped, 0xBBBB0016 PHYs skipped,
//   0xFA110000 | n the page of word n could not be mapped, 0x600D0000 all read;
//   [2] GCC USB30_PRIM_GDSCR 0x0010F004 [3] master CBCR 0x0010F010 [4] sleep 0x0010F018 [5] mock_utmi
//   0x0010F01C [6] phy_aux 0x0010F054 [7] phy_com_aux 0x0010F058 [8] pipe 0x0010F05C
//   [9] cfg_noc_usb3_prim_axi 0x0010F07C [10] aggre_usb3_prim_axi 0x0010F080;
//   [11] GSNPSID 0x0A60C120 [12] GCTL 0x0A60C110 [13] GUSB2PHYCFG(0) 0x0A60C200 [14] GUSB3PIPECTL(0)
//   0x0A60C2C0 [15] DCFG 0x0A60C700 [16] DCTL 0x0A60C704 [17] DSTS 0x0A60C70C;
//   [18] QSCRATCH GENERAL_CFG 0x0A6F8808 [19] HS_PHY_CTRL 0x0A6F8810 [20] SS_PHY_CTRL 0x0A6F8830;
//   [21] map results (1 mapped already, 2 mapped here, 0 failed): [3:0] GCC page, [7:4] DWC3,
//   [11:8] QSCRATCH, [15:12] HS PHY, [19:16] DP_COM, [23:20] PCS;
//   [22] HS_PHY_CTRL_COMMON0 0x088E3054 [23] UTMI_CTRL5 0x088E3050 [24] HS_PHY_CTRL2 0x088E3064
//   [25] DP_COM SW_RESET 0x088E8004 [26] DP_COM POWER_DOWN_CTRL 0x088E8008 [27] DP_COM
//   RESET_OVRD_CTRL 0x088E801C [28] PCS SW_RESET 0x088E9C00 [29] PCS POWER_DOWN_CONTROL 0x088E9C40
//   [30] PCS START_CONTROL 0x088E9C44; [31] PCS_STATUS1 0x088E9C14 is never read, because reading it
//   while the SS PHY is in reset stalls the bus.
//   Words not read stay 0xDEADDEAD.  Stage 0 also fills 'USB2' and 'USBR' with it, so a stage 1 that
//   never ran cannot leave an older record.
// Record 'USBR' 0xC0001580, 16 x u32:
//   [1] progress of the soft reset: 0xEEEE0040 reading CNTFRQ/DCTL, 0xEEEE0041 writing DCTL, 0xEEEE0042
//   polling, 0x600D0042 done; [2] HS PWRDOWN_CTRL 0x088E30A4 at stage 0 [3] at stage 1; [4] DCTL before
//   [5] DCTL after the poll [6] bit 30 cleared 1/0 [7] elapsed CNTPCT ticks [8] CNTFRQ_EL0 [9] the bound
//   in ticks (CNTFRQ / 5; 19.2 MHz if it reads 0) [10] HS PHY CFG0 0x088E3094 at stage 0 [11] at stage 1.
//
#define QHEE_USB_REC0       OP8_REC_USB1_BASE
#define QHEE_USB_REC1       OP8_REC_USB2_BASE
#define QHEE_USB_REC_WORDS  32U
#define QHEE_USB_RECR       OP8_REC_USBR_BASE
#define QHEE_USB_RECR_WORDS 16U
#define QHEE_USB_DCTL       0x0A60C704ULL
#define QHEE_USB_HS_PWRDOWN 0x088E30A4ULL
#define QHEE_USB_HS_CFG0    0x088E3094ULL                     // USB2_PHY_USB_PHY_CFG0

 #if QHEE_EL2_USB_PROBE
STATIC
VOID
QheeUsbPut (
  IN UINT64  Base,
  IN UINT32  Index,
  IN UINT32  Value
  )
{
  ((volatile UINT32 *)(UINTN)Base)[Index] = Value;
  QheeSmmuClean (Base, Base + 4 * QHEE_USB_REC_WORDS);
}

//
// One DCTL.CSFTRST with a bounded poll of bit 30; the caller has mapped the DWC3 page.
//
STATIC
VOID
QheeUsbCsftrst (
  VOID
  )
{
  UINT64  Freq;
  UINT64  Bound;
  UINT64  Start;
  UINT64  Now;
  UINT32  Before;
  UINT32  After;

  QheeUsbPut (QHEE_USB_RECR, 1, 0xEEEE0040U);
  __asm__ volatile ("mrs %0, cntfrq_el0" : "=r" (Freq));
  Freq &= 0xFFFFFFFFULL;
  QheeUsbPut (QHEE_USB_RECR, 8, (UINT32)Freq);
  Bound = ((Freq != 0) ? Freq : 19200000ULL) / 5;          // 200 ms
  QheeUsbPut (QHEE_USB_RECR, 9, (UINT32)Bound);
  Before = QheeRead32 (QHEE_USB_DCTL);
  QheeUsbPut (QHEE_USB_RECR, 4, Before);

  QheeUsbPut (QHEE_USB_RECR, 1, 0xEEEE0041U);
  __asm__ volatile ("dmb osh" ::: "memory");
  *(volatile UINT32 *)(UINTN)QHEE_USB_DCTL = Before | BIT30;  // CSFTRST, as kd_8003_5143.dll does
  __asm__ volatile ("dsb sy\n isb\n mrs %0, cntpct_el0" : "=r" (Start) : : "memory");

  QheeUsbPut (QHEE_USB_RECR, 1, 0xEEEE0042U);
  do {
    After = QheeRead32 (QHEE_USB_DCTL);
    __asm__ volatile ("isb\n mrs %0, cntpct_el0" : "=r" (Now) : : "memory");
  } while (((After & BIT30) != 0) && ((Now - Start) < Bound));

  QheeUsbPut (QHEE_USB_RECR, 5, After);
  QheeUsbPut (QHEE_USB_RECR, 6, ((After & BIT30) == 0) ? 1U : 0U);
  QheeUsbPut (QHEE_USB_RECR, 7, (UINT32)(Now - Start));
  QheeUsbPut (QHEE_USB_RECR, 1, 0x600D0042U);
}

 #endif

VOID
QheeEl2UsbProbe (
  IN UINT32  Stage
  )
{
 #if QHEE_EL2_USB_PROBE
  STATIC CONST UINT64  Reg[30] = {
    0x0010F004ULL, 0x0010F010ULL, 0x0010F018ULL, 0x0010F01CULL, 0x0010F054ULL,  // GCC: GDSC, master, sleep, mock_utmi, phy_aux,
    0x0010F058ULL, 0x0010F05CULL, 0x0010F07CULL, 0x0010F080ULL,                 //   phy_com_aux, pipe, cfg_noc axi, aggre axi
    0x0A60C120ULL, 0x0A60C110ULL, 0x0A60C200ULL, 0x0A60C2C0ULL, 0x0A60C700ULL,  // DWC3: GSNPSID, GCTL, GUSB2PHYCFG, GUSB3PIPECTL, DCFG,
    0x0A60C704ULL, 0x0A60C70CULL,                                               //   DCTL, DSTS
    0x0A6F8808ULL, 0x0A6F8810ULL, 0x0A6F8830ULL,                                // QSCRATCH: GENERAL_CFG, HS_PHY_CTRL, SS_PHY_CTRL
    0x088E3054ULL, 0x088E3050ULL, 0x088E3064ULL,                                // HS PHY: HS_PHY_CTRL_COMMON0, UTMI_CTRL5, HS_PHY_CTRL2
    0x088E8004ULL, 0x088E8008ULL, 0x088E801CULL,                                //   QMP DP_COM: SW_RESET, POWER_DOWN_CTRL, RESET_OVRD_CTRL
    0x088E9C00ULL, 0x088E9C40ULL, 0x088E9C44ULL, 0x088E9C14ULL                  //   QMP USB3 PCS: SW_RESET, POWER_DOWN_CONTROL, START_CONTROL, PCS_STATUS1
  };
  UINT32               Value[11];
  UINT64               Base;
  UINT32               Attr;
  UINT32               Got;
  UINT32               Maps;
  UINT32               Word;
  UINT32               Index;

  if (!Op8IsEl2 ()) {
    return;
  }

  if (Stage == 0) {
    QheeEl2WdogBite ();                                     // a stall before the handlers still ends in 900E; the handoff arms it again
    for (Index = 0; Index < QHEE_USB_REC_WORDS; Index++) {
      QheeUsbPut (QHEE_USB_REC1, Index, 0xDEADDEADU);       // no older 'USB2' if stage 1 never runs
    }

    for (Index = 0; Index < QHEE_USB_RECR_WORDS; Index++) {
      QheeUsbPut (QHEE_USB_RECR, Index, 0xDEADDEADU);       // nor an older 'USBR'
    }

    QheeUsbPut (QHEE_USB_RECR, 0, SIGNATURE_32 ('U', 'S', 'B', 'R'));
  }

  Base = (Stage == 0) ? QHEE_USB_REC0 : QHEE_USB_REC1;
  for (Index = 0; Index < QHEE_USB_REC_WORDS; Index++) {
    QheeUsbPut (Base, Index, 0xDEADDEADU);
  }

  QheeUsbPut (Base, 0, (Stage == 0) ? SIGNATURE_32 ('U', 'S', 'B', '1') : SIGNATURE_32 ('U', 'S', 'B', '2'));
  QheeUsbPut (Base, 1, 0xEEEE0001U);
  Attr = QheeDeviceAttrIndex ();
  Maps = QheeTmpMap (0x0010F000ULL, Attr);                  // GCC USB30_PRIM page
  QheeUsbPut (Base, 21, Maps);
  if (Maps == 0) {
    QheeUsbPut (Base, 1, 0xFA110002U);
    goto Done;
  }

  for (Word = 2; Word <= 10; Word++) {
    QheeUsbPut (Base, 1, 0xEEEE0000U | Word);
    Value[Word] = QheeRead32 (Reg[Word - 2]);
    QheeUsbPut (Base, Word, Value[Word]);
  }

  if (((Value[2] & BIT31) == 0) || ((Value[3] & BIT31) != 0) ||
      ((Value[9] & BIT31) != 0) || ((Value[10] & BIT31) != 0))
  {
    QheeUsbPut (Base, 1, 0xBBBB0000U);                      // GDSC off, or master/cfg_noc/aggre not running
    goto Done;
  }

  Got   = QheeTmpMap (0x0A60C000ULL, Attr);                 // DWC3 global and device registers
  Maps |= Got << 4;
  QheeUsbPut (Base, 21, Maps);
  if (Got == 0) {
    QheeUsbPut (Base, 1, 0xFA11000BU);
    goto Done;
  }

  for (Word = 11; Word <= 17; Word++) {
    QheeUsbPut (Base, 1, 0xEEEE0000U | Word);
    QheeUsbPut (Base, Word, QheeRead32 (Reg[Word - 2]));
  }

  Got   = QheeTmpMap (0x0A6F8000ULL, Attr);                 // QSCRATCH
  Maps |= Got << 8;
  QheeUsbPut (Base, 21, Maps);
  if (Got == 0) {
    QheeUsbPut (Base, 1, 0xFA110012U);
    goto Done;
  }

  for (Word = 18; Word <= 20; Word++) {
    QheeUsbPut (Base, 1, 0xEEEE0000U | Word);
    QheeUsbPut (Base, Word, QheeRead32 (Reg[Word - 2]));
  }

  //
  // The PHYs, only while the GDSC is on and phy_aux and phy_com_aux run (CBCR bit 31 clear); then,
  // at stage 1, the bounded soft reset.
  //
  if (((Value[2] & BIT31) == 0) || ((Value[6] & BIT31) != 0) || ((Value[7] & BIT31) != 0)) {
    QheeUsbPut (Base, 1, 0xBBBB0016U);
  } else {
    Got   = QheeTmpMap (0x088E3000ULL, Attr);               // HS PHY
    Maps |= Got << 12;
    if (Got != 0) {
      Got   = QheeTmpMap (0x088E8000ULL, Attr);             // QMP DP_COM
      Maps |= Got << 16;
    }

    if (Got != 0) {
      Got   = QheeTmpMap (0x088E9000ULL, Attr);             // QMP USB3 PCS
      Maps |= Got << 20;
    }

    QheeUsbPut (Base, 21, Maps);
    if (Got == 0) {
      QheeUsbPut (Base, 1, 0xFA110016U);
    } else {
      //
      // Words 22..30 only: reading [31] PCS_STATUS1 (Reg[29]) while the SS PHY is in reset stalls
      // the bus.
      //
      for (Word = 22; Word <= 30; Word++) {
        QheeUsbPut (Base, 1, 0xEEEE0000U | Word);
        QheeUsbPut (Base, Word, QheeRead32 (Reg[Word - 2]));
      }

      QheeUsbPut (Base, 1, 0xEEEE0021U);                    // HS PHY CFG0 to 'USBR' [10]/[11]
      QheeUsbPut (QHEE_USB_RECR, 10 + Stage, QheeRead32 (QHEE_USB_HS_CFG0));
      QheeUsbPut (Base, 1, 0xEEEE0020U);
      QheeUsbPut (QHEE_USB_RECR, 2 + Stage, QheeRead32 (QHEE_USB_HS_PWRDOWN));
      QheeUsbPut (Base, 1, 0x600D0000U);
    }
  }

  if (Stage == 1) {
    QheeUsbCsftrst ();
  }

Done:
  QheeTmpUnmapAll ();
  QheeSmmuClean (Base, Base + 4 * QHEE_USB_REC_WORDS);
 #endif
}
