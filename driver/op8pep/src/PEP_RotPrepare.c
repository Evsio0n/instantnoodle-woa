/* SPDX-License-Identifier: MIT */
/*
 * The display rotator's clocks for the GPU driver's start.
 *
 * qcdx sends the video layers of a portrait panel through the rotator. UEFI leaves the rotator core at 19.2 MHz and
 * gcc_disp_sf_axi_clk, its memory side, off, and nothing else on this board switches them on. The first rotation then
 * never completes and the rotator stays unusable for the rest of the boot.
 *
 * The rotator RCG gets the MDP RCG's source and divider, then both branches are enabled. The two RCGs have the same
 * parents and the same frequency plan, so the voltage that carries the MDP clock carries this one too. Addresses are
 * those of every SM8250; offsets and order follow Linux gcc-sm8250.c, dispcc-sm8250.c, clk-rcg2.c and clk-branch.c.
 *
 * DISPCC is read only while MDSS_GDSC is on; the display is lit when PoFx prepares the GPU. Nothing is written when the
 * MDP does not run from a display PLL or RotPrepare is 0. A branch that does not start is switched off again.
 */
#include "op8pep.h"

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

static BOOLEAN RotWait(OP8_ROT_IO *io, ULONG r, ULONG bit, ULONG limit)
{
    ULONG i;
    for (i = 0; i < limit && (RotRd(io, r) & bit); i++)
        RotStall(1);
    return !(RotRd(io, r) & bit);
}

/* rec[4..15]: GDSC, MDP cbcr/cmd/cfg, rotator cfg/cbcr and SF AXI cbcr before; rotator cfg/cbcr and SF AXI cbcr after;
 * writes (bit 0 RCG, 1 AXI, 2 branch, 3 a branch undone). */
static ULONG RotPrepareCore(OP8_ROT_IO *io, ULONG allowWrite, ULONG *rec)
{
    ULONG wrote = 0, want, src, st;
    rec[10] = RotRd(io, RotAxi);
    rec[4] = RotRd(io, RotGdsc);
    if (!(rec[4] & ROT_GDSC_ON)) {
        rec[13] = rec[10];
        st = RotNoGdsc;
        goto out;
    }
    rec[5] = RotRd(io, RotMdpCbcr);
    rec[6] = RotRd(io, RotMdpCmd);
    rec[7] = RotRd(io, RotMdpCfg);
    rec[8] = RotRd(io, RotCfg);
    rec[9] = RotRd(io, RotCbcr);
    want = rec[7] & ROT_RCG_MASK;
    src = want >> 8 & 7;
    if ((rec[8] & ROT_RCG_MASK) == want && (rec[9] & (ROT_CBCR_EN | ROT_CBCR_OFF)) == ROT_CBCR_EN &&
        (rec[10] & ROT_CBCR_EN)) {
        st = RotWasOn;
        goto done;
    }
    /* parents: 0 XO, 1 DISP_CC_PLL0, 4 DISP_CC_PLL1 (disp_cc_parent_map_5); no M/N counter on either RCG */
    if ((rec[5] & (ROT_CBCR_EN | ROT_CBCR_OFF)) != ROT_CBCR_EN || (rec[6] & 0x80000001u) || (want & 0x3000u) ||
        (src != 1 && src != 4)) {
        st = RotNoMdpPll;
        goto done;
    }
    if (!allowWrite) {
        st = RotReadOnly;
        goto done;
    }
    if ((rec[8] & ROT_RCG_MASK) != want) {
        RotWr(io, RotCfg, (rec[8] & ~ROT_RCG_MASK) | want);
        RotWr(io, RotCmd, RotRd(io, RotCmd) | ROT_RCG_UPDATE);
        wrote |= 1;
        if (!RotWait(io, RotCmd, ROT_RCG_UPDATE, 500)) {
            st = RotRcgStuck;
            goto done;
        }
    }
    if (!(rec[10] & ROT_CBCR_EN)) {
        RotWr(io, RotAxi, RotRd(io, RotAxi) | ROT_CBCR_EN);
        wrote |= 2;
        if (!RotWait(io, RotAxi, ROT_CBCR_OFF, 200)) {
            RotWr(io, RotAxi, RotRd(io, RotAxi) & ~ROT_CBCR_EN);
            wrote |= 8;
            st = RotAxiStuck;
            goto done;
        }
    }
    if ((rec[9] & (ROT_CBCR_EN | ROT_CBCR_OFF)) != ROT_CBCR_EN) {
        RotWr(io, RotCbcr, RotRd(io, RotCbcr) | ROT_CBCR_EN);
        wrote |= 4;
        if (!RotWait(io, RotCbcr, ROT_CBCR_OFF, 200)) {
            RotWr(io, RotCbcr, RotRd(io, RotCbcr) & ~ROT_CBCR_EN);
            wrote |= 8;
            st = RotBranchStuck;
            goto done;
        }
    }
    st = RotTurnedOn;
done:
    rec[11] = RotRd(io, RotCfg);
    rec[12] = RotRd(io, RotCbcr);
    rec[13] = RotRd(io, RotAxi);
out:
    rec[14] = wrote;
    return st;
}

#ifndef OP8_HOST_TEST
static volatile LONG g_RotBusy, g_RotSeq, g_RotRuns;
static ULONG g_RotRec[OP8_ROT_STATUS_WORDS];

/* PEP_DPM_PREPARE_DEVICE for an accepted \_SB.GPU0 only (PASSIVE_LEVEL by contract). */
VOID Op8RotPrepare(VOID)
{
    PHYSICAL_ADDRESS pd, pg;
    PUCHAR d, g;
    ULONG rec[OP8_ROT_STATUS_WORDS] = { 0 };
    ULONG st = RotNoMap, i;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || InterlockedCompareExchange(&g_RotBusy, 1, 0))
        return;
    pd.QuadPart = 0x0af02000; /* DISPCC 0x2000 clocks, 0x3000 MDSS_GDSC */
    pg.QuadPart = 0x0010b000; /* GCC 0xb038 gcc_disp_sf_axi_clk */
    d = (PUCHAR)MmMapIoSpaceEx(pd, 2 * PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    g = (PUCHAR)MmMapIoSpaceEx(pg, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (d && g) {
        OP8_ROT_IO io;
        io.reg[RotGdsc] = (volatile ULONG *)(d + 0x1000);
        io.reg[RotMdpCbcr] = (volatile ULONG *)(d + 0x00c);
        io.reg[RotMdpCmd] = (volatile ULONG *)(d + 0x0c8);
        io.reg[RotMdpCfg] = (volatile ULONG *)(d + 0x0cc);
        io.reg[RotCmd] = (volatile ULONG *)(d + 0x0e0);
        io.reg[RotCfg] = (volatile ULONG *)(d + 0x0e4);
        io.reg[RotCbcr] = (volatile ULONG *)(d + 0x014);
        io.reg[RotAxi] = (volatile ULONG *)(g + 0x038);
        st = RotPrepareCore(&io, g_Op8Features.RotPrepare != 0, rec);
    }
    if (d)
        MmUnmapIoSpace(d, 2 * PAGE_SIZE);
    if (g)
        MmUnmapIoSpace(g, PAGE_SIZE);
    rec[0] = 1;
    rec[1] = st;
    rec[2] = (ULONG)InterlockedIncrement(&g_RotRuns);
    rec[3] = (ULONG)(KeQueryInterruptTime() / 10000);
    InterlockedIncrement(&g_RotSeq); /* odd: being written */
    for (i = 0; i < OP8_ROT_STATUS_WORDS; i++)
        InterlockedExchange((volatile LONG *)&g_RotRec[i], (LONG)rec[i]);
    InterlockedIncrement(&g_RotSeq);
    Op8Log(OP8EV_ROT_PREPARE, (NTSTATUS)st, (ULONG64)rec[8] << 32 | rec[11], (ULONG64)rec[10] << 32 | rec[13]);
    InterlockedExchange(&g_RotBusy, 0);
}

VOID Op8RotPrepareStatus(ULONG *Out)
{
    ULONG i, tries;
    for (tries = 0; tries < 8; tries++) {
        LONG seq = InterlockedCompareExchange(&g_RotSeq, 0, 0);
        if (seq & 1)
            continue;
        for (i = 0; i < OP8_ROT_STATUS_WORDS; i++)
            Out[i] = (ULONG)InterlockedCompareExchange((volatile LONG *)&g_RotRec[i], 0, 0);
        if (InterlockedCompareExchange(&g_RotSeq, 0, 0) == seq)
            return;
    }
    RtlZeroMemory(Out, OP8_ROT_STATUS_WORDS * sizeof(ULONG));
}
#endif
