/* SPDX-License-Identifier: MIT */
/*
 * The DisplayPort link and pixel clocks, set as qcdx asks (PEP_ExtSource.c): the PHY's PLL before a link training, the
 * crystal before that PLL goes off. Nothing else on this board sets them, and without them no DisplayPort link trains.
 *
 * Register layout and order follow Linux dispcc-sm8250.c, clk-rcg2.c and clk-branch.c. Offsets are within the RCG page.
 * A source that does not run leaves the RCG as it was and the request fails.
 */
#include "op8pep.h"
#include "Op8DpClock.h"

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

static BOOLEAN DpWait(PVOID Page, ULONG Offset, ULONG Bit, ULONG Limit)
{
    ULONG i;
    for (i = 0; i < Limit && (ReadDispReg(Page, Offset) & Bit); i++)
        DpStall(1);
    return !(ReadDispReg(Page, Offset) & Bit);
}

/* Branch 0: the firmware keeps the clock's branches on. */
BOOLEAN Op8DpClockSet(PVOID Page, ULONG Rcg, ULONG Branch, const OP8_DP_CLOCK *Ask)
{
    ULONG before = ReadDispReg(Page, Rcg + DP_RCG_CFG), source = Ask->Source & 7;
    BOOLEAN counter = Branch && Ask->M && Ask->M < Ask->N;
    ULONG cfg = source << 8 | (Ask->Div2x ? (Ask->Div2x - 1) & 0x1f : 0) | (counter ? DP_RCG_DUAL : 0);
    if (counter) {
        WriteDispReg(Page, Rcg + DP_RCG_M, Ask->M & 0xffff);
        WriteDispReg(Page, Rcg + DP_RCG_N, ~(Ask->N - Ask->M) & 0xffff);
        WriteDispReg(Page, Rcg + DP_RCG_D, ~Ask->N & 0xffff);
    }
    WriteDispReg(Page, Rcg + DP_RCG_CFG, cfg);
    WriteDispReg(Page, Rcg, ReadDispReg(Page, Rcg) | DP_RCG_UPDATE);
    if (!DpWait(Page, Rcg, DP_RCG_UPDATE, 500)) {
        WriteDispReg(Page, Rcg + DP_RCG_CFG, before);
        return FALSE;
    }
    if (!Branch || !source)
        return TRUE;
    WriteDispReg(Page, Branch, ReadDispReg(Page, Branch) | DP_CBCR_EN);
    return DpWait(Page, Branch, DP_CBCR_OFF, 200);
}
