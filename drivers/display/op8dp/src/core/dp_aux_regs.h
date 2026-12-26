/* SPDX-License-Identifier: MIT */
/* dp_aux_regs.h -- registers and constants of dp_aux.c */
#pragma once

/* dp_ahb */
#define AHB_INTR      0x20u /* per cause: status, ack (<< 1), enable (<< 2) */
#define DONE          (1u << 3)
#define WRONG_ADDRESS (1u << 6)
#define TIMED_OUT     (1u << 9)
#define NACK_DEFER    (1u << 12)
#define WRONG_COUNT   (1u << 15)
#define I2C_NACK      (1u << 18)
#define I2C_DEFER     (1u << 21)
#define AUX_ERROR     (1u << 27)
#define CAUSES        (DONE | WRONG_ADDRESS | TIMED_OUT | NACK_DEFER | WRONG_COUNT | I2C_NACK | I2C_DEFER | AUX_ERROR)

/* dp_aux */
#define AUX_CTRL      0x30u
#define AUX_DATA      0x34u
#define AUX_TRANS     0x38u
#define AUX_TIMEOUT   0x3cu
#define AUX_LIMITS    0x40u
#define TRANS_GO      (1u << 9)
#define TRANS_I2C     (1u << 8)
#define TRANS_NO_ADDR (1u << 10)
#define TRANS_NO_STOP (1u << 11)
#define DATA_FIRST    (1u << 31)

/* dp_phy, version 4.2 */
#define PHY_PD         0x18u
#define PHY_AUX_CFG0   0x20u
#define PHY_IRQ_MASK   0x54u
#define PHY_IRQ_CLEAR  0x58u
#define PHY_IRQ_STATUS 0xd8u
#define PLL_BIAS       0x44u
