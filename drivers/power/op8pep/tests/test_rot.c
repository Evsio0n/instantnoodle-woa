/* SPDX-License-Identifier: MIT */
/*
 * Runs RotPrepareCore (src/display/rot_prepare.c) against a model of its eight registers. From op8pep/:
 *
 *   cc -std=c11 -Wall -Itests/host -Isrc tests/test_rot.c -o rot_test && ./rot_test
 */
#include <stdio.h>

#define OP8_HOST_TEST 1
#include "op8pep.h"

static struct {
    ULONG v[8], active;
    int rateStuck, axiStuck, branchStuck;
    int displayReads, writes, mask;
} M;

static ULONG ModelRead(int r);
static void ModelWrite(int r, ULONG v);
#define RotRd(io, r)    ((void)(io), ModelRead(r))
#define RotWr(io, r, v) ((void)(io), ModelWrite((r), (v)))
#define RotStall(us)    ((void)(us))
#include "display/rot_prepare.c"

static ULONG Branch(ULONG v, int stuck)
{
    return (v & 1) && !stuck ? v & ~ROT_CBCR_OFF : v | ROT_CBCR_OFF;
}

static ULONG ModelRead(int r)
{
    if (r != RotGdsc && r != RotAxi)
        M.displayReads++;
    if (r == RotCbcr)
        M.v[r] = Branch(M.v[r], M.branchStuck);
    if (r == RotAxi)
        M.v[r] = Branch(M.v[r], M.axiStuck);
    return M.v[r];
}

static void ModelWrite(int r, ULONG v)
{
    M.writes++;
    M.mask |= 1 << r;
    M.v[r] = v;
    if (r == RotCmd && (v & ROT_RCG_UPDATE) && !M.rateStuck) {
        M.active = M.v[RotCfg];
        M.v[r] &= ~ROT_RCG_UPDATE;
    }
}

/* Values read from a OnePlus 8 before the fix. */
static void Phone(void)
{
    memset(&M, 0, sizeof(M));
    M.v[RotGdsc] = 0xf822f000;
    M.v[RotMdpCbcr] = 0x221;
    M.v[RotMdpCfg] = 0x100403;
    M.v[RotCfg] = 1;
    M.v[RotCbcr] = 0x221;
    M.v[RotAxi] = 0x80004220;
    M.active = 1;
}

static int g_Failed;

static void Check(const char *name, ULONG allow, ULONG want, int writes, ULONG cfg, int axiOn)
{
    const int readOnly = 1 << RotGdsc | 1 << RotMdpCbcr | 1 << RotMdpCmd | 1 << RotMdpCfg;
    OP8_ROT_IO io = { { 0 } };
    ULONG rec[16] = { 0 }, state = RotPrepareCore(&io, allow, rec);
    ULONG axi = ModelRead(RotAxi) & (ROT_CBCR_OFF | ROT_CBCR_EN);
    int ok = state == want && M.writes == writes && M.v[RotCfg] == cfg && axi == (axiOn ? ROT_CBCR_EN : ROT_CBCR_OFF) &&
             !(M.mask & readOnly);
    if (!ok)
        printf("FAILED %s: state %u, %d writes, cfg %x, axi %08x\n", name, state, M.writes, M.v[RotCfg], axi);
    g_Failed += !ok;
}

int main(void)
{
    Phone();
    Check("as found on the phone", 1, RotTurnedOn, 3, 0x403, 1);
    g_Failed += M.active != 0x403;
    M.writes = 0;
    Check("second start", 1, RotWasOn, 0, 0x403, 1);
    Phone();
    Check("not allowed to write", 0, RotReadOnly, 0, 1, 0);
    Phone();
    M.v[RotGdsc] &= ~ROT_GDSC_ON;
    Check("display off", 1, RotNoGdsc, 0, 1, 0);
    g_Failed += M.displayReads != 0;
    Phone();
    M.v[RotMdpCfg] = 1;
    Check("MDP runs from the crystal", 1, RotNoMdpPll, 0, 1, 0);
    Phone();
    M.v[RotMdpCbcr] = 0x80000220;
    Check("MDP branch off", 1, RotNoMdpPll, 0, 1, 0);
    Phone();
    M.v[RotMdpCfg] = 0x2403;
    Check("MDP rate uses a counter", 1, RotNoMdpPll, 0, 1, 0);
    Phone();
    M.v[RotMdpCfg] = 0x100107;
    Check("MDP runs from PLL0", 1, RotTurnedOn, 3, 0x107, 1);
    Phone();
    M.v[RotCfg] = 0x100001;
    Check("other bits of the rate register are kept", 1, RotTurnedOn, 3, 0x100403, 1);
    Phone();
    M.rateStuck = 1;
    Check("rate change never ends", 1, RotRcgStuck, 2, 0x403, 0);
    Phone();
    M.axiStuck = 1;
    Check("memory clock does not start", 1, RotAxiStuck, 4, 0x403, 0);
    Phone();
    M.v[RotCbcr] = 0x80000220;
    Check("core branch was off", 1, RotTurnedOn, 4, 0x403, 1);
    Phone();
    M.v[RotCbcr] = 0x80000220;
    M.branchStuck = 1;
    Check("core branch does not start", 1, RotBranchStuck, 5, 0x403, 1);
    printf("13 cases, %d failed\n", g_Failed);
    return g_Failed != 0;
}
