/** @file
  UsbProbe.c: USB30 controller and PHY state before and after the
  ExitBootServices handlers, bounded DWC3 soft reset test
  (QHEE_EL2_USB_PROBE, 'USB1', 'USB2', 'USBR').

  Moved verbatim from Mu_Basecore MdeModulePkg/Core/Dxe/Dispatcher/Dispatcher.c
  (開發記錄, 重構計畫, 2026-12-11) with its
  comments, which follow unchanged (they still say "Dispatcher.c",
  "CoreDispatcher", "DxeMain.c" and "stays 0 here; build-desktop.py ... sets
  it in its staged copy" where they did).  What the move changed:
    - The QHEE_EL2_* default that stood here ("#ifndef ... #define ... 0")
      is in Op8El2Config.h; build-desktop.py gives the switch to the
      staged Op8El2Dxe compile (build-op8el2.sh -D), no longer to
      Dispatcher.c.  The #error checks kept their place and text.
    - Stage 0 is called from Op8El2Dxe.c's EbsBegin callback (DxeCore hook
      H3, right where DxeMain.c called it, before the EBS handlers); stage 1
      from its EbsLast callback in its old place in the chain.
    - QheeAtEl2 -> Op8Lib Op8IsEl2 (same test).  The record addresses use
      OP8_REC_USB1_BASE, OP8_REC_USB2_BASE, OP8_REC_USBR_BASE (same values).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

//
// el2k11 (2026-12-10, RAM test only, 開發記錄): what the ExitBootServices
// handlers leave of the USB controller for Windows' kernel debugger.
//
// KDNET over USB EEM (kd_8003_5143.dll) drives the DWC3 at 0x0A600000 in
// device mode and touches only DWC3 registers (DCTL 0xC704, DSTS 0xC70C, GCTL
// 0xC110, ...): no clock, power domain or PHY handling of its own, and its
// wait on DCTL.CSFTRST has no bound.  It works in bootmgr and winload and
// never after ExitBootServices.  So this records the USB30 GDSC and branch
// clocks in GCC, and the DWC3 and QSCRATCH registers, twice: stage 0 just
// before the EBS handlers run (CoreExitBootServices in DxeMain.c), stage 1
// after them (QheeEl2SmmuHandoff, right after the watchdog is armed).  The
// DWC3 and QSCRATCH are read only when the GDSC is on (bit 31) and the
// master, cfg_noc and aggre branches run (CBCR bit 31 clear), since a read of
// an unclocked block stalls the bus.  Stage 0 runs before the handoff arms the
// watchdog, so it arms it first (QheeEl2WdogBite; the handoff call arms it
// again and the count restarts there): a stalled read still ends in 900E.
//
// Records, 24 x u32 each, inside the TRACE window 事後讀取工具 reads; 0xC0001440..
// 0xC00015FF is used by nothing else (ArchSec.c's exception record ends at
// 0xC0001437, the APPS SMMU record starts at 0xC0001600, and 0xC0001C00..
// 0xC0001DBF is the GPU window written at the handoff):
//   0xC0001480 stage 0 'USB1', 0xC0001500 stage 1 'USB2'
//   [0] tag; [1] progress: 0xEEEE0000 | n just before word n is read,
//   0xBBBB0000 DWC3/QSCRATCH skipped (GDSC or a branch off), 0xFA110000 | n
//   the page of word n could not be mapped, 0x600D0000 all read;
//   [2] GCC USB30_PRIM_GDSCR 0x0010F004 [3] master CBCR 0x0010F010 [4] sleep
//   0x0010F018 [5] mock_utmi 0x0010F01C [6] phy_aux 0x0010F054 [7] phy_com_aux
//   0x0010F058 [8] pipe 0x0010F05C [9] cfg_noc_usb3_prim_axi 0x0010F07C
//   [10] aggre_usb3_prim_axi 0x0010F080;
//   [11] GSNPSID 0x0A60C120 [12] GCTL 0x0A60C110 [13] GUSB2PHYCFG(0)
//   0x0A60C200 [14] GUSB3PIPECTL(0) 0x0A60C2C0 [15] DCFG 0x0A60C700
//   [16] DCTL 0x0A60C704 [17] DSTS 0x0A60C70C;
//   [18] QSCRATCH GENERAL_CFG 0x0A6F8808 [19] HS_PHY_CTRL 0x0A6F8810
//   [20] SS_PHY_CTRL 0x0A6F8830;
//   [21] map results, [3:0] GCC page, [7:4] DWC3 page, [11:8] QSCRATCH page
//   (1 mapped already, 2 mapped here, 0 failed); [22..23] unused.
//   Words not read stay 0xDEADDEAD.  Stage 0 also fills the 'USB2' slot with
//   0xDEADDEAD, so a stage 1 that never ran cannot leave a stale record.
//
// QHEE_EL2_USB_PROBE stays 0 here; build-desktop.py --el2-usb-probe (RAM
// variants only, with --el2-wdog, not with --hv-serial) sets it in its staged
// copy.
//
// (: the QHEE_EL2_USB_PROBE default is in Op8El2Config.h)
 #if QHEE_EL2_USB_PROBE && !QHEE_EL2_WDOG_BITE_MS
  #error QHEE_EL2_USB_PROBE needs QHEE_EL2_WDOG_BITE_MS (stage 0 arms the watchdog, and the bite is how the record is read)
 #endif

//
// el2k12 (2026-12-10, RAM test only, 開發記錄): are the PHYs powered and out
// of reset after the EBS handlers, and does a DWC3 core soft reset complete?
// el2k11 found the GDSC and all 8 branch clocks on at both stages and the DWC3
// halted (DCTL 0x10F00000).  The KD module's first step is DCTL.CSFTRST with an
// unbounded wait for bit 30 to clear; a DWC3 soft reset needs the PHY clocks
// (UTMI from the HS PHY, PIPE from the QMP PHY).  So both stages now also read
// the PHY power/reset registers, and stage 1 then sets DCTL.CSFTRST once and
// polls bit 30 for at most 200 ms (CNTPCT_EL0 / CNTFRQ_EL0).  Nothing is written
// to the PHYs; nothing else is written to the DWC3.
//
// Addresses (Linux v6.6, github.com/torvalds/linux tag v6.6):
//   arch/arm64/boot/dts/qcom/sm8250.dtsi: usb_1_hsphy "qcom,sm8250-usb-hs-phy"
//   reg 0x088e3000 (0x400); usb_1_qmpphy "qcom,sm8250-qmp-usb3-dp-phy" reg
//   0x088e9000, 0x088e8000 (0x40, DP_COM), 0x088ea000; its child usb_1_ssphy
//   has the USB3 PCS at 0x088e9c00 (third reg).  phy-qcom-qmp-combo.c agrees:
//   sm8250_usb3dpphy_cfg uses qmp_combo_offsets_v3 (com 0x0000, usb3_pcs
//   0x1c00 from 0x088e8000) and qmp_v45_usb3phy_regs_layout.
//   HS PHY, drivers/phy/qualcomm/phy-qcom-snps-femto-v2.c:
//   USB2_PHY_USB_PHY_UTMI_CTRL5 0x50 (POR BIT(1)),
//   USB2_PHY_USB_PHY_HS_PHY_CTRL_COMMON0 0x54 (SIDDQ BIT(2)),
//   USB2_PHY_USB_PHY_HS_PHY_CTRL2 0x64 (USB2_SUSPEND_N BIT(2), _SEL BIT(3));
//   qcom_snps_hsphy_init sets POR, ..., clears SIDDQ, then clears POR.
//   USB2_PHY_USB_PHY_PWRDOWN_CTRL 0xa4 (PWRDOWN_B BIT(0)) is in neither the
//   upstream driver nor SM8250's downstream one (LineageOS
//   android_kernel_oneplus_sm8250 drivers/usb/phy/phy-msm-snps-hs.c); only the
//   later msm-5.x phy-msm-snps-hs.c defines it (e.g. arter97-mirror/
//   caf_msm-5.15).  Unconfirmed for this 7 nm PHY, so it is kept out of the
//   main record and goes to 'USBR' [2]/[3].
//   QMP, drivers/phy/qualcomm/phy-qcom-qmp.h: QPHY_V3_DP_COM_SW_RESET 0x04,
//   QPHY_V3_DP_COM_POWER_DOWN_CTRL 0x08, QPHY_V3_DP_COM_RESET_OVRD_CTRL 0x1c;
//   phy-qcom-qmp-pcs-v4.h: QPHY_V4_PCS_SW_RESET 0x000, QPHY_V4_PCS_PCS_STATUS1
//   0x014, QPHY_V4_PCS_POWER_DOWN_CONTROL 0x040, QPHY_V4_PCS_START_CONTROL
//   0x044; bits (phy-qcom-qmp-combo.c): SW_RESET BIT(0) (1 = in reset),
//   SW_PWRDN BIT(0) (active low: 0 = powered down), SERDES_START BIT(0),
//   PCS_START BIT(1), PHYSTATUS BIT(6) (power-on polls until it reads 0);
//   RESET_OVRD_CTRL SW_DPPHY_RESET BIT(0), _MUX BIT(1), SW_USB3PHY_RESET
//   BIT(2), _MUX BIT(3).
//
// Layout changes (32 x u32 per record; 'USB1' 0xC0001480..0xC00014FF and
// 'USB2' 0xC0001500..0xC000157F do not overlap, so neither moves):
//   [1] progress adds 0xEEEE0016..0xEEEE001F before PHY word n, 0xEEEE0020
//   before the HS PWRDOWN_CTRL read, 0xBBBB0016 PHYs skipped (GDSC off or
//   phy_aux/phy_com_aux not running), 0xFA110016 a PHY page could not be
//   mapped; 0x600D0000 now means DWC3, QSCRATCH and PHYs all read;
//   [21] maps adds [15:12] HS PHY page, [19:16] DP_COM page, [23:20] PCS page;
//   [22] HS_PHY_CTRL_COMMON0 0x088E3054 [23] UTMI_CTRL5 0x088E3050
//   [24] HS_PHY_CTRL2 0x088E3064 [25] DP_COM SW_RESET 0x088E8004
//   [26] DP_COM POWER_DOWN_CTRL 0x088E8008 [27] DP_COM RESET_OVRD_CTRL
//   0x088E801C [28] PCS SW_RESET 0x088E9C00 [29] PCS POWER_DOWN_CONTROL
//   0x088E9C40 [30] PCS START_CONTROL 0x088E9C44 [31] PCS_STATUS1 0x088E9C14.
//   'USBR' 0xC0001580..0xC00015BF (16 x u32, stage 0 clears it):
//   [1] progress of the CSFTRST test: 0xEEEE0040 reading CNTFRQ/DCTL,
//   0xEEEE0041 writing DCTL, 0xEEEE0042 polling, 0x600D0042 done;
//   [2] HS PWRDOWN_CTRL 0x088E30A4 at stage 0 [3] at stage 1; [4] DCTL before
//   [5] DCTL after the poll [6] bit 30 cleared 1/0 [7] elapsed CNTPCT ticks
//   [8] CNTFRQ_EL0 [9] the bound in ticks (CNTFRQ / 5; 19.2 MHz if it reads 0).
//
// el2k13 (2026-12-10, RAM test only, 開發記錄): [31] PCS_STATUS1 0x088E9C14
// is no longer read at either stage and stays 0xDEADDEAD: reading it while the
// SS PHY is in reset stalls the bus (啟動工具 #2144: progress 0xEEEE001F, no EL2
// exception, watchdog 900E).  New read at both stages: HS PHY
// USB2_PHY_USB_PHY_CFG0 0x088E3094 (phy-qcom-snps-femto-v2.c: CFG0 0x94,
// UTMI_PHY_DATAPATH_CTRL_OVERRIDE_EN BIT(0), UTMI_PHY_CMN_CTRL_OVERRIDE_EN
// BIT(1); qcom_snps_hsphy_init sets BIT(1) around the UTMI_CTRL5 POR pulse and
// clears it at the end), to tell whether the UTMI_CTRL5 POR bit seen at stage 0
// in #2144 is in effect.  The main records have no free word, so CFG0 goes to
// 'USBR' [10] at stage 0 and [11] at stage 1; [1] progress 0xEEEE0021 is
// written before that read (it comes before the HS PWRDOWN_CTRL read,
// 0xEEEE0020).
//
#define QHEE_USB_REC0       OP8_REC_USB1_BASE
#define QHEE_USB_REC1       OP8_REC_USB2_BASE
#define QHEE_USB_REC_WORDS  32U
#define QHEE_USB_RECR       OP8_REC_USBR_BASE
#define QHEE_USB_RECR_WORDS 16U
#define QHEE_USB_DCTL       0x0A60C704ULL
#define QHEE_USB_HS_PWRDOWN 0x088E30A4ULL
#define QHEE_USB_HS_CFG0    0x088E3094ULL                     // el2k13: USB2_PHY_USB_PHY_CFG0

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
// el2k12: one DCTL.CSFTRST, bounded poll of bit 30 (DWC3 page mapped by the caller).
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
    0x088E3054ULL, 0x088E3050ULL, 0x088E3064ULL,                                // el2k12 HS PHY: HS_PHY_CTRL_COMMON0, UTMI_CTRL5, HS_PHY_CTRL2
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
      QheeUsbPut (QHEE_USB_REC1, Index, 0xDEADDEADU);       // no stale 'USB2' if stage 1 never runs
    }

    for (Index = 0; Index < QHEE_USB_RECR_WORDS; Index++) {
      QheeUsbPut (QHEE_USB_RECR, Index, 0xDEADDEADU);       // el2k12: nor a stale 'USBR'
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
  // el2k12: the PHYs, only while the GDSC is on and phy_aux and phy_com_aux run
  // (CBCR bit 31 clear); then, at stage 1, the bounded CSFTRST test.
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
      // el2k13: words 22..30 only; [31] PCS_STATUS1 (Reg[29]) stays 0xDEADDEAD:
      // reading it while the SS PHY is in reset stalls the bus (啟動工具 #2144).
      //
      for (Word = 22; Word <= 30; Word++) {
        QheeUsbPut (Base, 1, 0xEEEE0000U | Word);
        QheeUsbPut (Base, Word, QheeRead32 (Reg[Word - 2]));
      }

      QheeUsbPut (Base, 1, 0xEEEE0021U);                    // el2k13: HS PHY CFG0 to 'USBR' [10]/[11]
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
