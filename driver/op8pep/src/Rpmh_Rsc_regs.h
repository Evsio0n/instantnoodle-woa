/* SPDX-License-Identifier: MIT */
/* Rpmh_Rsc_regs.h -- registers and constants of Rpmh_Rsc.c */
#pragma once

/* DRV registers */
#define RSC_ID     0x000u
#define RSC_CONFIG 0x00cu /* commands per TCS 31:27, TCSs of DRV n at bit 6 * n */

/* TCS registers shared by all sets */
#define RSC_IRQ_ENABLE 0xd00u
#define RSC_IRQ_STATUS 0xd04u
#define RSC_IRQ_CLEAR  0xd08u

/* One TCS, version 2 layout (version 3 moved these and has 24-byte commands) */
#define RSC_TCS(t)    (0xd00u + 0x2a0u * (t))
#define TCS_WAIT      0x10u
#define TCS_CONTROL   0x14u
#define TCS_STATUS    0x18u /* bit 0 = idle */
#define TCS_ENABLE    0x1cu
#define TCS_CMD(n)    (0x30u + 20u * (n))
#define CMD_MSGID     0x0u
#define CMD_ADDR      0x4u
#define CMD_DATA      0x8u
#define CMD_STATUS    0xcu
#define TCS_AMC_MODE  0x00010000u
#define TCS_AMC_START 0x01000000u
#define MSGID_WRITE   0x00010108u /* write, response required, 8 bytes */
#define CMD_COMPLETE  0x00010000u
#define RSC_STEP_US   10u
#define RSC_LIMIT_US  100000u
