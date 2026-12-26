/* SPDX-License-Identifier: MIT */
/* core/cycle.c against a made-up port and modem that lose their settings when they are reset, refuse a
   training without a PHY and complain when a block is touched while it is off. */
#include <stdio.h>
#include <string.h>
#include "core/cycle.h"

static uint32_t space[MDM_CY_PAGES][0x400], golden[MDM_CY_PAGES][0x400], failed, checks, writes, bad_access, trainings;
static uint64_t now_us;

static struct {
    bool phy, link, core_reset, phy_reset, l23_answers, no_phy, d3, off_told;
    uint32_t train_fails, id_late_us;
    uint64_t up_at;
} hw;

#define CHECK(c)                                          \
    do {                                                  \
        checks++;                                         \
        if (!(c)) {                                       \
            failed++;                                     \
            printf("FAILED line %d: %s\n", __LINE__, #c); \
        }                                                 \
    } while (0)

static bool perst(void) { return (space[MDM_CY_PERST][1] & 2) != 0; }

static void reset_modem(void)
{
    uint32_t *e = space[MDM_CY_END];
    e[1] = 0x00100000;
    e[4] = 0;
    e[0x44 / 4] = 0;
    e[0x78 / 4] = 0x2810;
    e[0x80 / 4] = 0x10220000;
    e[0x98 / 4] = 0;
    e[0x108 / 4] = 0;
    e[0x1fc / 4] = 0;
    hw.d3 = false;
}

static void link_look(void)
{
    if (!perst()) {
        if (hw.link)
            hw.link = false;
        reset_modem();
        return;
    }
    if (hw.link || hw.core_reset || !hw.phy || !(space[MDM_CY_PARF][0x1b0 / 4] & 0x100))
        return;
    trainings++;
    if (hw.train_fails) {
        hw.train_fails--;
        space[MDM_CY_PARF][0x1b0 / 4] &= ~0x100u;
        return;
    }
    hw.link = true;
    hw.up_at = now_us;
    space[MDM_CY_ROOT][0x80 / 4] = (space[MDM_CY_ROOT][0x80 / 4] & 0xffff) | 0xe0220000u;
    space[MDM_CY_ROOT][0xf28 / 4] = 0x11400;
}

static uint32_t r(void *c, unsigned p, uint32_t at)
{
    (void)c;
    CHECK(p < MDM_CY_PAGES && at < 0x1000 && !(at & 3));
    if ((p == MDM_CY_ROOT || p == MDM_CY_IATU || p == MDM_CY_END) && (hw.core_reset || !hw.phy))
        bad_access++;
    if (p == MDM_CY_END && (!hw.link || !(space[MDM_CY_IATU][1] & 0x80000000u))) {
        bad_access += !hw.link;
        return 0xffffffffu;
    }
    if (p == MDM_CY_END && at == 0 && now_us < hw.up_at + hw.id_late_us)
        return 0xffffffffu;
    if (p == MDM_CY_PARF && at == 0x24)
        return hw.off_told && hw.l23_answers ? 0x20 : 0;
    if (p == MDM_CY_PHY && at == 0xa14)
        return hw.phy ? 0 : 0x40;
    return space[p][at / 4];
}

static void w(void *c, unsigned p, uint32_t at, uint32_t v)
{
    (void)c;
    writes++;
    CHECK(p < MDM_CY_PAGES && at < 0x1000 && !(at & 3));
    if ((p == MDM_CY_ROOT || p == MDM_CY_IATU || p == MDM_CY_END) && (hw.core_reset || !hw.phy))
        bad_access++;
    if (p == MDM_CY_END && !hw.link)
        bad_access++;
    if (p <= MDM_CY_END && at == 0x04)
        v = (v & 0xffff) | 0x00100000u; /* (status) */
    if (p <= MDM_CY_END && at == 0x50)
        v = (v & 0xffff0000u) | 0x7005; /* (a capability's head) */
    if (p == MDM_CY_ROOT && at == 0x80)
        v = (v & 0xffff) | (space[p][at / 4] & 0xffff0000u);
    if (p == MDM_CY_ROOT && (at == 0x08 || at == 0x154) && !(space[p][0x8bc / 4] & 1))
        CHECK(!"read-only register written");
    if (p == MDM_CY_ROOT && at == 0xf24) {
        hw.off_told = v == 0x10;
        CHECK(hw.d3);
        return;
    }
    if (p == MDM_CY_END && at == 0x44)
        hw.d3 = (v & 3) == 3;
    space[p][at / 4] = v;
    if (p == MDM_CY_RESET) {
        hw.core_reset = v & 1;
        if (v & 1) {
            uint32_t id = space[MDM_CY_ROOT][0];
            for (unsigned i = 1; i < 0x400; i++)
                if (i != 0x34 / 4 && i != 0x40 / 4 && i != 0x50 / 4 && i != 0x70 / 4 && i != 0x100 / 4 && i != 3 &&
                    i != 0x148 / 4)
                    space[MDM_CY_ROOT][i] = 0;
            space[MDM_CY_ROOT][0] = id;
            memset(space[MDM_CY_IATU], 0, 0x1000);
            space[MDM_CY_PARF][0x1b0 / 4] = 0;
            hw.link = false;
            hw.off_told = false;
        }
    }
    if (p == MDM_CY_PHY_RESET && at == 0x1c && (v & 1)) {
        hw.phy = false;
        memset(space[MDM_CY_PHY], 0, 0x1000);
    }
    if (p == MDM_CY_PHY && at == 0xa40 && !v)
        hw.phy = false;
    if (p == MDM_CY_PHY && at == 0x800)
        CHECK(v == 0);
    if (p == MDM_CY_PHY && !hw.no_phy && at != 0xa40)
        hw.phy = space[p][0xa40 / 4] == 3 && !(space[MDM_CY_PARF][0x40 / 4] & 1);
    link_look();
}

static void nap(void *c, uint32_t us)
{
    (void)c;
    now_us += us;
}

static void fresh(void)
{
    memset(space, 0, sizeof(space));
    memset(&hw, 0, sizeof(hw));
    writes = bad_access = trainings = 0;
    now_us = 1000000;
    for (unsigned p = 0; p < 2; p++) {
        uint32_t *s = space[p];
        s[0] = p ? 0x030617cbu : 0x010b17cbu;
        s[1] = p ? 0x00100406u : 0x00100507u;
        s[2] = p ? 0xff000000u : 0x06040000u;
        s[3] = p ? 0 : 0x00010000u;
        s[0x34 / 4] = 0x40;
        s[0x40 / 4] = 0x5001;
        s[0x50 / 4] = 0x7005;
        s[0x70 / 4] = 0x00010;
        s[0x78 / 4] = 0x5937;
        s[0x80 / 4] = 0xe0220040u;
        s[0x98 / 4] = p ? 0x400 : 0;
        s[0x100 / 4] = 0x14810001u;
        s[0x108 / 4] = 0x400000;
        s[0x148 / 4] = 0x0001001eu;
    }
    space[0][0x18 / 4] = 0x00010100;
    space[0][0x20 / 4] = 0x64306430;
    space[0][0xa0 / 4] = 2;
    space[0][0x70c / 4] = 0x8000;
    space[0][0xb40 / 4] = 0x14;
    space[0][0x154 / 4] = 0x55555555;
    space[1][4] = 0x64300004;
    space[0][0xf28 / 4] = 0x11400;
    for (unsigned k = 0; k < 9; k++) {
        space[MDM_CY_IATU][k] = 0x100 + k;
        space[MDM_CY_IATU][0x80 + k] = 0x200 + k;
    }
    space[MDM_CY_IATU][1] = 0x90000000u;
    space[MDM_CY_IATU][0x81] = 0x80000000u;
    space[MDM_CY_PARF][0] = 0x3656;
    space[MDM_CY_PARF][0x1b0 / 4] = 0x111;
    space[MDM_CY_PARF][0x358 / 4] = 0x4000000;
    space[MDM_CY_PARF_TYPE][0] = 4;
    space[MDM_CY_PARF_SID][0x15] = 0x01000100;
    space[MDM_CY_PERST][1] = 3;
    space[MDM_CY_PHY][0xa40 / 4] = 3;
    hw.phy = hw.link = hw.l23_answers = true;
    memcpy(golden, space, sizeof(space));
}

static bool same(unsigned p, uint32_t at)
{
    if (space[p][at / 4] != golden[p][at / 4])
        printf("  page %u +%03x: %08x, was %08x\n", p, at, space[p][at / 4], golden[p][at / 4]);
    return space[p][at / 4] == golden[p][at / 4];
}

static void as_before(void)
{
    static const uint16_t root[] = {0x04, 0x08, 0x18, 0x20, 0x78, 0x80, 0xa0, 0x108, 0x154, 0x70c, 0xb40},
                          end[] = {0x04, 0x10, 0x78, 0x98, 0x108};
    for (unsigned i = 0; i < 11; i++)
        CHECK(same(MDM_CY_ROOT, root[i]));
    for (unsigned i = 0; i < 5; i++)
        CHECK(same(MDM_CY_END, end[i]));
    for (unsigned i = 0; i < 9; i++)
        CHECK(same(MDM_CY_IATU, 4 * i) && same(MDM_CY_IATU, 0x200 + 4 * i));
    CHECK(same(MDM_CY_PARF, 0) && same(MDM_CY_PARF, 0x358) && same(MDM_CY_PARF_SID, 0x54) && same(MDM_CY_PARF_TYPE, 0));
    CHECK(perst() && hw.link && !hw.d3 && !hw.core_reset && !(space[MDM_CY_PARF][0x40 / 4] & 1) &&
          !(space[MDM_CY_ROOT][0x8bc / 4] & 1));
}

int main(void)
{
    struct mdm_cycle c;
    struct mdm_cycle_ops o = {NULL, r, w, nap};
    fresh();
    CHECK(mdm_link_cycle(&c, &o) && c.state == MDM_CY_DONE && c.attempts == 1 && (c.l23 & 0x20) && !bad_access &&
          trainings == 1);
    as_before();
    CHECK(c.link_before == 0xe0220040u && c.link_after >> 16 == 0xe022 && c.train_ms <= 5 && c.answer_ms == 0 &&
          c.put_back);
    CHECK(now_us - 1000000 < 200000);
    CHECK(mdm_link_cycle(&c, &o));
    CHECK(c.state == MDM_CY_DONE);
    CHECK(!bad_access);
    as_before(); /* once more */
    fresh();
    hw.l23_answers = false;
    hw.id_late_us = 300000;
    CHECK(mdm_link_cycle(&c, &o) && !(c.l23 & 0x20) && c.answer_ms > 200 && c.answer_ms < 350);
    as_before();
    fresh();
    hw.train_fails = 1;
    CHECK(mdm_link_cycle(&c, &o) && c.attempts == 2 && !bad_access);
    as_before();
    fresh();
    hw.train_fails = 99;
    CHECK(!mdm_link_cycle(&c, &o) && c.state == MDM_CY_NO_LINK && c.attempts == 3 && !perst() && !bad_access);
    fresh();
    hw.no_phy = true;
    CHECK(!mdm_link_cycle(&c, &o) && c.state == MDM_CY_NO_PHY && c.attempts == 3 && !perst() && !bad_access);
    fresh();
    hw.id_late_us = 0xffffffffu;
    CHECK(!mdm_link_cycle(&c, &o) && (c.state == MDM_CY_NO_MODEM || c.state == MDM_CY_NOT_OURS));
    fresh();
    space[MDM_CY_END][0] = 0xffffffffu;
    CHECK(!mdm_link_cycle(&c, &o) && c.state == MDM_CY_NOT_OURS && !writes);
    fresh();
    space[MDM_CY_ROOT][0] = 0x010717cbu;
    CHECK(!mdm_link_cycle(&c, &o) && c.state == MDM_CY_NOT_OURS && !writes);
    fresh();
    space[MDM_CY_PERST][1] = 1;
    CHECK(!mdm_link_cycle(&c, &o) && c.state == MDM_CY_NOT_OURS && !writes);
    printf("%s test_cycle (%u checks)\n", failed ? "FAIL" : "PASS", checks);
    return failed != 0;
}
