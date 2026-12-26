/* SPDX-License-Identifier: MIT */
/*
 * Runs Op8DpClockSet (src/display/dp_clock.c) against a model of the display clock controller's RCG page. From op8pep/:
 *
 *   cc -std=c11 -Wall -Wextra -Itests/host -Isrc tests/test_dp_clock.c -o dp_test && ./dp_test
 */
#include <stdio.h>

#define OP8_HOST_TEST 1
#include "op8pep.h"
#include "display/dp_clock.h"

static struct {
    ULONG v[0x400];
    ULONG running;
    int writes;
    ULONG active[0x400];
} M; /* running: a bit for each source that runs */
static ULONG ModelRead(ULONG o);
static void ModelWrite(ULONG o, ULONG v);
#define ReadDispReg(p, o)     ((void)(p), ModelRead(o))
#define WriteDispReg(p, o, v) ((void)(p), ModelWrite((o), (v)))
#define DpStall(us)           ((void)(us))
#include "display/dp_clock.c"

static int bad, checks;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(c)) {                                                                                                    \
            bad++;                                                                                                     \
            printf("FAIL line %d: %s\n", __LINE__, #c);                                                                \
        }                                                                                                              \
    } while (0)

static ULONG ModelRead(ULONG o)
{
    if (o == 0x4c || o == 0x50) { /* a branch runs when it is on and its RCG's source runs */
        ULONG rcg = o == 0x4c ? 0x1ac : 0x1c4, on = (M.v[o] & 1) && (M.running >> (M.active[rcg] >> 8 & 7) & 1);
        return (M.v[o] & 1) | (on ? 0 : DP_CBCR_OFF);
    }
    return M.v[o];
}
static void ModelWrite(ULONG o, ULONG v)
{
    M.writes++;
    M.v[o] = v;
    if ((o == 0x178 || o == 0x1ac || o == 0x1c4) && (v & 1) && (M.running >> (M.v[o + 4] >> 8 & 7) & 1)) {
        M.active[o] = M.v[o + 4];
        M.v[o] &= ~1u;
    }
}
static void Phone(ULONG running)
{
    memset(&M, 0, sizeof(M));
    M.running = running;
}

int main(void)
{
    OP8_DP_CLOCK link = { 1, 1, 0, 0 }, pixel = { 2, 0, 1, 2 }, whole = { 2, 3, 0, 0 }, crystal = { 0, 0, 0, 0 };
    Phone(7);
    CHECK(Op8DpClockSet(0, 0x178, 0, &link) && M.active[0x178] == 0x100 && M.v[0x4c] == 0 && M.writes == 2);
    CHECK(Op8DpClockSet(0, 0x1ac, 0x4c, &pixel) && M.active[0x1ac] == 0x2200 && M.v[0x1b4] == 1 &&
          M.v[0x1b8] == 0xfffe && M.v[0x1bc] == 0xfffd && (M.v[0x4c] & 1));
    CHECK(Op8DpClockSet(0, 0x1ac, 0x4c, &whole) && M.active[0x1ac] == 0x202);
    CHECK(Op8DpClockSet(0, 0x1ac, 0x4c, &crystal) && M.active[0x1ac] == 0 && !M.v[0x50]);
    CHECK(Op8DpClockSet(0, 0x1c4, 0x50, &pixel) && M.active[0x1c4] == 0x2200 && (M.v[0x50] & 1));
    /* the PLL does not run: the request fails, the old source stays */
    Phone(1);
    CHECK(!Op8DpClockSet(0, 0x178, 0, &link) && M.active[0x178] == 0 && M.v[0x17c] == 0);
    CHECK(!Op8DpClockSet(0, 0x1ac, 0x4c, &pixel) && M.v[0x1b0] == 0 && !(M.v[0x4c] & 1));
    /* a counter on the link clock, which has none, is not written */
    Phone(7);
    link.M = 1;
    link.N = 2;
    CHECK(Op8DpClockSet(0, 0x178, 0, &link) && M.active[0x178] == 0x100 && M.writes == 2);
    printf("%d checks, %d failed\n", checks, bad);
    return bad != 0;
}
