/* SPDX-License-Identifier: MIT */
/* Runs volbus.c against a simulated SPMI arbiter and PM8150 GPIO that drops and corrupts transfers. From ponwake/:
 *   cc -std=c11 -Wall -Wextra -Wno-unused-parameter -Itests -Isrc src/volbus.c tests/test_volbus.c -o t_volbus && ./t_volbus */
#include "volbus.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x)                                   \
    do {                                           \
        checks++;                                  \
        if (!(x)) {                                \
            printf("line %d: %s\n", __LINE__, #x); \
            exit(1);                               \
        }                                          \
    } while (0)
static unsigned long checks;
static ULONG core[0x800], cnfg[0x400], chan[2][0x400];
static UCHAR pin[2][256]; /* the power chip's registers of GPIO 6 and 7 */
static int latched[2], mapped, dropPct, badPct, dead[2], version = 5, owner[2];
static const int number[2] = {25, 26};

static void Edge(int k) /* the pin changed */
{
    int high = pin[k][0x10] & 1;
    if ((pin[k][0x11] & 1) && (high ? pin[k][0x12] : pin[k][0x13]) && (pin[k][0x15] & 1) && !latched[k]) {
        latched[k] = 1;
        chan[k][0x104 / 4] |= 1;
    }
}

static void Key(int k, int down)
{
    pin[k][0x10] = !down;
    Edge(k);
}

static int Line(void)
{
    return (chan[0][0x104 / 4] & chan[0][0x100 / 4] & 1) | (chan[1][0x104 / 4] & chan[1][0x100 / 4] & 1);
}

static void Reset(void)
{
    int k;
    memset(core, 0, sizeof core);
    memset(cnfg, 0, sizeof cnfg);
    memset(chan, 0, sizeof chan);
    memset(pin, 0, sizeof pin);
    core[0] = (ULONG)version << 28;
    core[0x900 / 4 + 13] = 0x01000800;
    core[0x900 / 4 + 117] = 0x0000c500;
    cnfg[0x700 / 4 + 117] = 4; /* another processor's */
    for (k = 0; k < 2; k++) {
        core[0x900 / 4 + number[k]] = 0x0100c500u + 0x100u * (ULONG)k;
        cnfg[0x700 / 4 + number[k]] = (ULONG)owner[k];
        pin[k][4] = 0x10;
        pin[k][5] = 0x10;
        pin[k][0x10] = 1;
        pin[k][0x46] = 0x80;
        latched[k] = dead[k] = 0;
    }
}

PVOID MmMapIoSpaceEx(PHYSICAL_ADDRESS a, SIZE_T n, ULONG f)
{
    (void)n;
    (void)f;
    mapped++;
    if (a.QuadPart == 0x0c440000)
        return core;
    if (a.QuadPart == 0x0c40a000)
        return cnfg;
    for (int k = 0; k < 2; k++)
        if (a.QuadPart == 0x0c600000 + 0x10000LL * number[k])
            return chan[k];
    CHECK(!"mapped something else");
    return NULL;
}

VOID MmUnmapIoSpace(PVOID p, SIZE_T n)
{
    (void)p;
    (void)n;
    mapped--;
}

static int Which(volatile ULONG *r)
{
    for (int k = 0; k < 2; k++)
        if (r >= chan[k] && r < chan[k] + 0x400)
            return k;
    return -1;
}

ULONG READ_REGISTER_ULONG(volatile ULONG *r) { return *r; }

VOID WRITE_REGISTER_ULONG(volatile ULONG *r, ULONG v)
{
    int k = Which(r);
    CHECK(k >= 0); /* never writes to the arbiter's tables */
    ULONG o = (ULONG)(r - chan[k]) * 4;
    if (o == 0x108) {
        chan[k][0x104 / 4] &= ~v;
        return;
    }
    CHECK(o == 0 || o == 0x10 || o == 0x100);
    if (o) {
        *r = v;
        return;
    }
    UCHAR reg = v >> 4 & 0xff;
    int drop = dead[k] || rand() % 100 < dropPct;
    if (v >> 27 == 1)
        chan[k][0x18 / 4] = drop ? 0 : (pin[k][reg] ^ (rand() % 100 < badPct ? 1u << rand() % 8 : 0));
    else {
        CHECK(v >> 27 == 0 && chan[k][0x10 / 4] == 1 && reg >= 0x11 && reg <= 0x16);
        if (!drop) {
            if (reg == 0x14)
                latched[k] = 0;
            else if (reg == 0x16)
                pin[k][0x15] = 0;
            else
                pin[k][reg] = 1;
        }
    }
    chan[k][8 / 4] = drop ? (rand() & 1 ? 9 : 3) : 1;
}

VOID KeStallExecutionProcessor(ULONG us) { (void)us; }

VOID ExAcquireFastMutex(FAST_MUTEX *m)
{
    CHECK(!m->held);
    m->held = 1;
}

VOID ExReleaseFastMutex(FAST_MUTEX *m)
{
    CHECK(m->held);
    m->held = 0;
}

int main(void)
{
    VOLUME_BUS b;
    int i, k, n;
    /* what it refuses */
    for (i = 0; i < 6; i++) {
        version = i == 1 ? 7 : 5;
        owner[0] = i == 2;
        owner[1] = 0;
        Reset();
        memset(&b, 0, sizeof b);
        if (i == 3)
            pin[1][0x40] = 1; /* an output */
        if (i == 4)
            pin[0][0x46] = 0; /* switched off */
        if (i == 5)
            pin[0][4] = 1; /* not a GPIO */
        CHECK(VolumeBusOpen(&b) == (i == 0  ? STATUS_SUCCESS
                                    : i < 3 ? STATUS_NOT_FOUND
                                            : STATUS_DEVICE_CONFIGURATION_ERROR));
        CHECK(!!b.page[0] == !i && !!b.page[1] == !i);
        CHECK(!VolumeBusInterrupt(&b) && !VolumeBusPressed(&b));
        VolumeBusClose(&b);
        CHECK(!mapped);
    }
    version = 5;
    owner[0] = 0;
    /* 40,000 presses, with up to 20 % of the transfers dropped and 2 % wrong */
    for (n = 0; n < 40; n++) {
        dropPct = n % 21;
        badPct = n % 3;
        Reset();
        memset(&b, 0, sizeof b);
        if (VolumeBusOpen(&b) != STATUS_SUCCESS) {
            CHECK(dropPct > 5 || badPct);
            CHECK(!mapped);
            continue;
        }
        latched[0] = 1;
        chan[0][0x104 / 4] = 1; /* left over from before */
        if (!VolumeBusArm(&b)) {
            CHECK(dropPct > 5 || badPct);
            VolumeBusClose(&b);
            CHECK(!mapped);
            continue;
        }
        CHECK(VolumeBusArm(&b) && !Line());
        for (i = 0; i < 1000; i++) {
            k = rand() % 2;
            int before = pin[k][0x10];
            Key(k, before);
            CHECK(Line());
            CHECK(VolumeBusInterrupt(&b));
            CHECK(!Line());
            if (b.faults)
                break;
            UCHAR want = (UCHAR)((pin[0][0x10] ? 0 : 1) | (pin[1][0x10] ? 0 : 2)), got = VolumeBusPressed(&b);
            if (!badPct && dropPct < 6)
                CHECK(got == want);
        }
        VolumeBusDisarm(&b);
        Key(0, pin[0][0x10]);
        CHECK(!Line());
        VolumeBusClose(&b);
        CHECK(!mapped);
    }
    /* the power chip stops answering: the shared line must go quiet and the key count as released */
    dropPct = badPct = 0;
    Reset();
    memset(&b, 0, sizeof b);
    CHECK(VolumeBusOpen(&b) == 0 && VolumeBusArm(&b));
    Key(1, 1);
    dead[1] = 1;
    CHECK(VolumeBusInterrupt(&b) && !Line() && b.faults == 1 && !VolumeBusPressed(&b));
    Key(0, 1);
    CHECK(VolumeBusInterrupt(&b) && VolumeBusPressed(&b) == VOLUME_UP && b.faults == 1);
    dead[1] = 0;
    Key(1, 0);
    Key(1, 1);
    CHECK(VolumeBusArm(&b));
    CHECK(VolumeBusPressed(&b) == (VOLUME_UP | VOLUME_DOWN));
    VolumeBusClose(&b);
    CHECK(!mapped);
    printf("t_volbus: all good, %lu checks\n", checks);
    return 0;
}
