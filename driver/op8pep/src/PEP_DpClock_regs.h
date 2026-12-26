/* SPDX-License-Identifier: MIT */
/* PEP_DpClock_regs.h -- registers and constants of PEP_DpClock.c */
#pragma once

#define DP_RCG_CFG    0x04u /* MODE 13:12 (2 = dual edge), SRC_SEL 10:8, SRC_DIV 4:0 (2 x divider - 1) */
#define DP_RCG_M      0x08u
#define DP_RCG_N      0x0Cu
#define DP_RCG_D      0x10u
#define DP_RCG_UPDATE 0x00000001u
#define DP_RCG_DUAL   0x00002000u
#define DP_CBCR_EN    0x00000001u
#define DP_CBCR_OFF   0x80000000u

#ifndef OP8_HOST_TEST
#define ReadDispReg(p, o)     READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)(p) + (o)))
#define WriteDispReg(p, o, v) WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)(p) + (o)), (v))
#define DpStall(us)           KeStallExecutionProcessor(us)
#endif
