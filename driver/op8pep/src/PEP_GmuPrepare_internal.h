/* SPDX-License-Identifier: MIT */
/* PEP_GmuPrepare_internal.h -- constants and types of PEP_GmuPrepare.c */
#pragma once

#define GMU_CBCR_EN    0x00000001u
#define GMU_CBCR_OFF   0x80000000u
#define GMU_GDSC_ON    0x80000000u
#define GMU_VOTE_DIV   0x00010000u /* GCC 0x52000 bit 16: gcc_gpu_gpll0_div_clk_src */
#define GMU_RCG_UPDATE 0x00000001u
#define GMU_RCG_MASK   0x0000371fu /* MODE 13:12, SRC_SEL 10:8, SRC_DIV 4:0 */
#define GMU_RCG_200    0x00000602u /* SRC_SEL 6 (GPLL0_OUT_MAIN_DIV), SRC_DIV 2 (/1.5) */

enum { GmuAhb, GmuVote, GmuCx, GmuCxHw, GmuGx, GmuCmd, GmuCfg, GmuCbcr, GmuRegs };

/* Record states (Status_GmuPrepareV1 word 1). */
enum { GmuNotRun, GmuWasOn, GmuTurnedOn, GmuNoMap, GmuNoAhb, GmuNoCx, GmuRcgStuck, GmuBranchStuck, GmuReadOnly };

typedef struct {
    volatile ULONG *reg[GmuRegs];
} OP8_GMU_IO;

#define GmuRd(io, r)    READ_REGISTER_ULONG((volatile ULONG *)(io)->reg[r])
#define GmuWr(io, r, v) WRITE_REGISTER_ULONG((volatile ULONG *)(io)->reg[r], (v))
#define GmuStall(us)    KeStallExecutionProcessor(us)
