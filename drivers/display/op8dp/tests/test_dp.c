/* SPDX-License-Identifier: MIT */
/* test_dp.c -- dp_phy.c, dp_aux.c and dp_panel.c against a small model of the hardware: a display behind the AUX
   channel that answers only when the PHY is in DP mode, defers now and then, and counts register use while a clock
   is off. From op8dp/:
     cc -std=c11 -Wall -Wextra -Isrc src/core/dp_*.c tests/test_dp.c -o t_dp && ./t_dp */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "core/dp_hw.h"

static uint32_t reg[DP_BLOCKS][0x4000];
static uint8_t dpcd[0x700], edid[256], fifo[24], reply[24];
static uint32_t fill, given, defers, edid_at, wrong_clock, silent, transfers;
static uint64_t t_us;

static bool clocks(void)
{
    return (reg[DP_GCC][0xf054 / 4] & 0x80000001u) == 1 && (reg[DP_DISPCC][0x2054 / 4] & 0x80000001u) == 1 &&
           reg[DP_GCC][0xf004 / 4] >> 31;
}

static uint32_t rd(void *c, enum dp_block b, uint32_t o)
{
    (void)c;
    if (b >= DP_AHB && !clocks())
        wrong_clock++;
    if (b == DP_AUX && o == 0x34) {
        uint32_t v = given ? (uint32_t)reply[given - 1] << 8 | (given - 1) << 16 : 0;
        given++;
        return v;
    }
    return reg[b][o / 4];
}

static void answer(uint32_t bits) { reg[DP_AHB][0x20 / 4] |= bits; }

static void go(uint32_t v)
{
    uint32_t address = (fifo[0] & 0xfu) << 16 | (uint32_t)fifo[1] << 8 | fifo[2], n = fifo[3] + 1u, k;
    bool reading = fifo[0] & 0x10, i2c = v & 0x100;
    transfers++;
    if ((reg[DP_COM][0] & 0xff) != 2 || reg[DP_COM][4 / 4] || reg[DP_PHY][0x18 / 4] != 0x67 ||
        !(reg[DP_AUX][0x30 / 4] & 1) || silent)
        return; /* no answer */
    if (defers) {
        defers--;
        answer(1u << 3 | 1u << 21);
        return;
    }
    assert(fill == (reading ? 4 : 4 + n));
    if (i2c) {
        assert(address == 0x50 && (v & 0x400));
        if (!reading) {
            assert(v & 0x800);
            edid_at = fifo[4];
        } else
            for (k = 0; k < n; k++)
                reply[k] = edid[(edid_at + k) & 0xff];
    } else
        for (k = 0; k < n; k++) {
            assert(address + k < sizeof(dpcd));
            if (reading)
                reply[k] = dpcd[address + k];
            else
                dpcd[address + k] = fifo[4 + k];
        }
    answer(1u << 3);
}

static void wr(void *c, enum dp_block b, uint32_t o, uint32_t v)
{
    (void)c;
    if (b >= DP_AHB && !clocks())
        wrong_clock++;
    if (b == DP_AHB && o == 0x20) {
        uint32_t s = reg[b][o / 4];
        reg[b][o / 4] = (s & ~(v >> 1) & 0x09249249u) | (v & 0x24924924u);
        return;
    }
    if (b == DP_AUX && o == 0x34) {
        if (v >> 31) {
            fill = 0;
            given = 0;
        }
        if (!(v & 1) && fill < sizeof(fifo))
            fifo[fill++] = (uint8_t)(v >> 8);
        return;
    }
    reg[b][o / 4] = v;
    if (b == DP_AUX && o == 0x38 && (v & 0x200))
        go(v);
}

static void us(void *c, uint32_t n)
{
    (void)c;
    t_us += n;
}

int main(void)
{
    struct dp_io io = {rd, wr, us, NULL};
    struct dp_phy_kept kept = {0};
    uint8_t b[128];
    uint32_t raw = 0, w = 0, h = 0, f = 0, k;
    static const uint8_t mode[18] = {0x02, 0x3a, 0x80, 0x18, 0x71, 0x38, 0x2d, 0x40, 0x58,
                                     0x2c, 0x45, 0,    0,    0,    0,    0,    0,    0x1e}; /* 1920x1080 60 */

    /* the state measured on the phone before the first switch to DP */
    reg[DP_GCC][0xf07c / 4] = reg[DP_GCC][0xf010 / 4] = reg[DP_GCC][0xf054 / 4] = reg[DP_GCC][0xf058 / 4] = 1;
    reg[DP_DISPCC][0x3000 / 4] = 0xf822f000;
    reg[DP_DISPCC][0x2080 / 4] = reg[DP_DISPCC][0x2054 / 4] = reg[DP_DISPCC][0x2040 / 4] = reg[DP_DISPCC][0x2044 / 4] =
        1;
    reg[DP_COM][0] = 0x01010101;
    reg[DP_COM][0x10 / 4] = 0x02020202;
    reg[DP_COM][0x1c / 4] = 0x06060606;
    reg[DP_USB][2] = 4;
    assert(dp_clocks_missing(&io) == 1); /* the domain is off */
    reg[DP_GCC][0xf004 / 4] = 0xf822f000;
    assert(!dp_clocks_missing(&io));
    reg[DP_DISPCC][0x2054 / 4] = 0x80000001;
    assert(dp_clocks_missing(&io) == 1u << 7);
    reg[DP_DISPCC][0x2054 / 4] = 0;
    assert(dp_clocks_missing(&io) == 1u << 7);
    reg[DP_DISPCC][0x2054 / 4] = 1;
    reg[DP_GCC][0xf07c / 4] = 0x80000001;
    assert(!dp_clocks_missing(&io)); /* a voted clock at rest */
    reg[DP_GCC][0xf07c / 4] = 0;
    assert(dp_clocks_missing(&io) == 1u << 2);
    reg[DP_GCC][0xf07c / 4] = 1;
    assert(!wrong_clock);

    dpcd[0] = 0x12;
    dpcd[1] = 0x14;
    dpcd[2] = 0x84;
    for (k = 1; k < 7; k++)
        edid[k] = 0xff;
    memcpy(edid + 54, mode, 18);
    edid[126] = 1;
    for (k = 0, raw = 0; k < 127; k++)
        raw += edid[k];
    edid[127] = (uint8_t)-raw;
    edid[128] = 2;
    edid[255] = 0xfe;

    dp_aux_start(&io);
    assert(dp_dpcd_read(&io, 0, b, 15, &raw) == DP_AUX_SILENT && !raw &&
           transfers == 2); /* USB3 only: silence, as on the phone */
    assert(dp_phy_to_dp(&io, &kept, true));
    assert(reg[DP_COM][0] == 2 && reg[DP_COM][0x10 / 4] == 3 && !reg[DP_COM][0x1c / 4] && reg[DP_COM][8 / 4] == 1);
    assert((reg[DP_REFGEN][0x80 / 4] & 1) && !kept.refgen);
    reg[DP_LINK][0] = 0x02000001;
    reg[DP_LINK][1] = 0x80;
    reg[DP_LINK][2] = 0x4177;
    assert(dp_link_now(&io) == (1u | 4u << 4 | 0x80u << 16));
    assert(reg[DP_USB][2] == (4u | 1 | 8) && kept.mode == 1 && kept.reset == 6 && kept.typec == 2 && kept.usb == 4);
    dp_aux_start(&io);
    assert(dp_dpcd_read(&io, 0, b, 15, &raw) == DP_AUX_OK && b[0] == 0x12 && b[1] == 0x14 && b[2] == 0x84);
    b[0] = 1;
    assert(dp_dpcd_write(&io, 0x600, b, 1, &raw) == DP_AUX_OK && dpcd[0x600] == 1);
    defers = 3;
    assert(dp_edid_read(&io, 0, b, &raw) == DP_AUX_OK && !memcmp(b, edid, 128) && dp_edid_good(b, 0));
    assert(dp_edid_mode(b, &w, &h, &f) && w == 1920 && h == 1080 && f == 6000);
    assert(dp_edid_read(&io, 1, b, &raw) == DP_AUX_OK && b[0] == 2 && dp_edid_good(b, 1) && !dp_edid_good(b, 0));
    defers = 100;
    assert(dp_dpcd_read(&io, 0, b, 1, &raw) == DP_AUX_DEFER);
    defers = 0;
    assert(dp_dpcd_read(&io, 0, b, 17, &raw) == DP_AUX_BAD && dp_dpcd_read(&io, 0, b, 0, &raw) == DP_AUX_BAD &&
           dp_edid_read(&io, 2, b, &raw) == DP_AUX_BAD);
    assert(reg[DP_TX0][0x20 / 4] == 0x30 && reg[DP_TX1][0x20 / 4] == 0x30);
    reg[DP_AHB][0x20 / 4] |= 0x24;
    k = dp_aux_hold(&io);
    assert(k == 0x24 && (reg[DP_AHB][0x20 / 4] & 0x24924924u) == 4);
    dp_aux_release(&io, k);
    assert(reg[DP_AHB][0x20 / 4] == 0x24);
    reg[DP_AHB][0x20 / 4] |= 0x20; /* the display driver's own enable (done, << 2) stays */
    assert(dp_dpcd_read(&io, 0, b, 1, &raw) == DP_AUX_OK && (reg[DP_AHB][0x20 / 4] & 0x20));
    {
        {
            struct dp_panel_kept p;
            static const uint16_t at[6] = {0x28c, 0x294, 0x2a8, 0x2a0, 0x29c, 0x288};
            static const uint32_t own[6] = {0xbfc, 2400, 2399, 2400, 0x50258, 0x180058},
                                  foreign[6] = {0x8bf, 0, 2159, 0xe210, 0x5021c, 0x80094};
            uint32_t k;
            reg[DP_DISPCC][0x3000 / 4] |= 1u << 31;
            reg[DP_DISPCC][0x2080 / 4] = 1;
            reg[DP_DISPCC][0x200c / 4] = 1;
            reg[DP_PANEL][0x284 / 4] = 1;
            for (k = 0; k < 6; k++)
                reg[DP_PANEL][at[k] / 4] = foreign[k];
            assert(!dp_panel_keep(&io, &p) && !dp_panel_restore(&io, &p));
            for (k = 0; k < 6; k++)
                reg[DP_PANEL][at[k] / 4] = own[k];
            assert(dp_panel_keep(&io, &p) && !dp_panel_restore(&io, &p));
            for (k = 0; k < 6; k++)
                reg[DP_PANEL][at[k] / 4] = foreign[k];
            reg[DP_DISPCC][0x200c / 4] = 0x80000000;
            assert(!dp_panel_restore(&io, &p));
            reg[DP_DISPCC][0x200c / 4] = 1;
            assert(dp_panel_restore(&io, &p) == 6);
            for (k = 0; k < 6; k++)
                assert(reg[DP_PANEL][at[k] / 4] == own[k]);
        }
        reg[DP_DISPCC][0x204c / 4] = 1; /* the pixel clock runs */
        reg[DP_INTF][0x60 / 4] = 0x101;
        reg[DP_CTL][0x4f4 / 4] = 1;
        reg[DP_CTL][0xf4 / 4] = 6;
        reg[DP_INTF][0x60 / 4] = 0x101;
        assert(dp_match_output(&io) && reg[DP_P0][0x14 / 4] == 0x10 && !dp_match_output(&io));
        reg[DP_INTF][0x60 / 4] = 0x100;
        reg[DP_DISPCC][0x204c / 4] = 0x80000001;
        assert(!dp_match_output(&io));
        reg[DP_DISPCC][0x204c / 4] = 1;
        assert(dp_match_output(&io) && !reg[DP_P0][0x14 / 4]);
        reg[DP_P0][0x7c / 4] = 0x10003;
        assert(dp_match_output(&io) && reg[DP_P0][0x7c / 4] == 0x10001 && !dp_match_output(&io));
        reg[DP_P0][0x7c / 4] = 2;
        reg[DP_DISPCC][0x204c / 4] = 0;
        assert(!dp_match_output(&io) && reg[DP_P0][0x7c / 4] == 2);
        reg[DP_P0][0x7c / 4] = 0;
        reg[DP_DISPCC][0x204c / 4] = 1;
    }
    silent = 1;
    t_us = 0;
    assert(dp_dpcd_read(&io, 0, b, 1, &raw) == DP_AUX_SILENT && t_us < 600000);
    dp_phy_to_usb(&io, &kept);
    assert(reg[DP_COM][0] == 1 && reg[DP_COM][0x10 / 4] == 2 && reg[DP_COM][0x1c / 4] == 6 && !reg[DP_COM][1] &&
           !reg[DP_REFGEN][0x80 / 4]);
    assert(!wrong_clock);
    puts("t_dp: all good");
    return 0;
}
