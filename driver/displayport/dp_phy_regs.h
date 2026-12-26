/* SPDX-License-Identifier: MIT */
/* dp_phy_regs.h -- registers and constants of dp_phy.c */
#pragma once

/* usb3_dp_com */
#define COM_PHY_MODE   0x00u /* bit 0 USB3, bit 1 DP */
#define COM_SW_RESET   0x04u
#define COM_POWER      0x08u
#define COM_SWI        0x0cu
#define COM_TYPEC      0x10u /* bit 1 set by software, bit 0 flipped */
#define COM_RESET_OVRD 0x1cu /* bits 1:0 DP half, 3:2 USB3 half: by software / held */

/* dp_ahb */
#define AHB_PHY_CTRL 0x14u

/* the PHYs' reference current (refgen-kona-regulator); without it AUX works but the main link sends nothing */
#define REFGEN_ON 0x80u

/* the two transmitters */
#define TX_PRE_STALL 0x20u

/* dp_link */
#define LINK_CTRL   0x00u
#define LINK_STATE  0x04u
#define LINK_CONFIG 0x08u

/* USB controller, QSCRATCH_GENERAL_CFG */
#define USB_GENERAL    0x08u
#define PIPE_UTMI_SEL  (1u << 0)
#define PIPE_STATUS_SW (1u << 3)
#define PIPE_UTMI_DIS  (1u << 8)
