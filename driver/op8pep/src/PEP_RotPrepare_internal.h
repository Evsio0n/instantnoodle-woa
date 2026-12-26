/* SPDX-License-Identifier: MIT */
/* PEP_RotPrepare_internal.h -- constants and types of PEP_RotPrepare.c */
#pragma once

#define ROT_CBCR_EN    0x00000001u
#define ROT_CBCR_OFF   0x80000000u
#define ROT_GDSC_ON    0x80000000u
#define ROT_RCG_UPDATE 0x00000001u
#define ROT_RCG_MASK   0x0000371fu /* MODE 13:12, SRC_SEL 10:8, SRC_DIV 4:0 */

enum { RotGdsc, RotMdpCbcr, RotMdpCmd, RotMdpCfg, RotCmd, RotCfg, RotCbcr, RotAxi, RotRegs };

/* Record states (Status_RotPrepareV1 word 1). */
enum {
    RotNotRun,
    RotWasOn,
    RotTurnedOn,
    RotNoMap,
    RotNoGdsc,
    RotNoMdpPll,
    RotRcgStuck,
    RotAxiStuck,
    RotBranchStuck,
    RotReadOnly
};

typedef struct {
    volatile ULONG *reg[RotRegs];
} OP8_ROT_IO;

#ifndef OP8_HOST_TEST
#define RotRd(io, r)    READ_REGISTER_ULONG((volatile ULONG *)(io)->reg[r])
#define RotWr(io, r, v) WRITE_REGISTER_ULONG((volatile ULONG *)(io)->reg[r], (v))
#define RotStall(us)    KeStallExecutionProcessor(us)
#endif
