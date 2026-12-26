/* SPDX-License-Identifier: MIT */
/* dp_phy.c -- the shared USB3/DP PHY: which of the two it serves. See dp_hw.h. */
#include "dp_hw.h"
#include "dp_phy_regs.h"

uint32_t dp_clocks_missing(const struct dp_io *io)
{
    /* branches: bit 0 asked for, bit 31 not running; voted ones may rest between uses; domains: bit 31 powered */
    enum { RUNS, VOTED, DOMAIN };

    static const struct {
        uint8_t block, kind;
        uint16_t reg;
    } need[] = {
        {DP_GCC, DOMAIN, 0xf004},    /* USB controller's domain */
        {DP_GCC, RUNS, 0xf010},      /* its master clock */
        {DP_GCC, VOTED, 0xf07c},     /* its way on the configuration bus */
        {DP_GCC, RUNS, 0xf054},      /* PHY aux */
        {DP_GCC, RUNS, 0xf058},      /* PHY com aux */
        {DP_DISPCC, DOMAIN, 0x3000}, /* display domain */
        {DP_DISPCC, RUNS, 0x2080},   /* display ahb */
        {DP_DISPCC, RUNS, 0x2054},   /* dp aux */
        {DP_DISPCC, RUNS, 0x2040},   /* dp link */
        {DP_DISPCC, RUNS, 0x2044},   /* dp link interface */
    };

    uint32_t missing = 0, k, v;
    for (k = 0; k < sizeof(need) / sizeof(need[0]); k++) {
        v = io->rd(io->ctx, (enum dp_block)need[k].block, need[k].reg);
        if (need[k].kind == DOMAIN ? !(v >> 31) : !(v & 1) || (need[k].kind == RUNS && v >> 31))
            missing |= 1u << k;
    }
    return missing;
}

/* The controller's SuperSpeed side runs from the USB 2 clock while the PHY gives none (dwc3-msm.c, high speed only). */
static void usb_own_clock(const struct dp_io *io)
{
    uint32_t v = io->rd(io->ctx, DP_USB, USB_GENERAL);
    if (v & PIPE_UTMI_SEL)
        return;
    io->wr(io->ctx, DP_USB, USB_GENERAL, v | PIPE_UTMI_DIS);
    io->us(io->ctx, 5);
    io->wr(io->ctx, DP_USB, USB_GENERAL, v | PIPE_UTMI_DIS | PIPE_UTMI_SEL | PIPE_STATUS_SW);
    io->us(io->ctx, 5);
    io->wr(io->ctx, DP_USB, USB_GENERAL, (v | PIPE_UTMI_SEL | PIPE_STATUS_SW) & ~PIPE_UTMI_DIS);
    io->us(io->ctx, 5);
}

bool dp_phy_to_dp(const struct dp_io *io, struct dp_phy_kept *kept, bool flipped)
{
    uint32_t typec = flipped ? 3 : 2;
    if (!kept->valid) {
        kept->mode = io->rd(io->ctx, DP_COM, COM_PHY_MODE) & 0xff;
        kept->reset = io->rd(io->ctx, DP_COM, COM_RESET_OVRD) & 0xff;
        kept->typec = io->rd(io->ctx, DP_COM, COM_TYPEC) & 0xff;
        kept->usb = io->rd(io->ctx, DP_USB, USB_GENERAL);
        kept->refgen = io->rd(io->ctx, DP_REFGEN, REFGEN_ON) & 0xff;
        kept->valid = true;
    }
    usb_own_clock(io);
    io->wr(io->ctx, DP_REFGEN, REFGEN_ON, kept->refgen | 1);
    io->us(io->ctx, 5);
    /* dp_catalog_ctrl_usb_reset */
    io->wr(io->ctx, DP_COM, COM_RESET_OVRD, 0x0a);
    io->wr(io->ctx, DP_COM, COM_PHY_MODE, 2);
    io->wr(io->ctx, DP_COM, COM_SW_RESET, 1);
    io->us(io->ctx, 10);
    io->wr(io->ctx, DP_COM, COM_TYPEC, typec);
    io->wr(io->ctx, DP_COM, COM_SWI, 0);
    io->wr(io->ctx, DP_COM, COM_SW_RESET, 0);
    io->wr(io->ctx, DP_COM, COM_POWER, 1);
    io->wr(io->ctx, DP_COM, COM_RESET_OVRD, 0);
    io->us(io->ctx, 10);
    /* dp_catalog_ctrl_phy_reset */
    io->wr(io->ctx, DP_AHB, AHB_PHY_CTRL, 5);
    io->us(io->ctx, 1000);
    io->wr(io->ctx, DP_AHB, AHB_PHY_CTRL, 0);
    /* the one transmitter setting of dp_config_vco_rate_7nm that Qualcomm's Windows driver leaves at its reset value */
    io->wr(io->ctx, DP_TX0, TX_PRE_STALL, 0x30);
    io->wr(io->ctx, DP_TX1, TX_PRE_STALL, 0x30);
    return (io->rd(io->ctx, DP_REFGEN, REFGEN_ON) & 1) && (io->rd(io->ctx, DP_COM, COM_PHY_MODE) & 0xff) == 2 &&
           (io->rd(io->ctx, DP_COM, COM_TYPEC) & 0xff) == typec;
}

void dp_phy_to_usb(const struct dp_io *io, const struct dp_phy_kept *kept)
{
    if (!kept->valid)
        return;
    /* the controller stays on its own clock: this half gives none until its start-up table is written */
    io->wr(io->ctx, DP_COM, COM_RESET_OVRD, 0x0a);
    io->wr(io->ctx, DP_COM, COM_PHY_MODE, kept->mode);
    io->wr(io->ctx, DP_COM, COM_SW_RESET, 1);
    io->us(io->ctx, 10);
    io->wr(io->ctx, DP_COM, COM_TYPEC, kept->typec);
    io->wr(io->ctx, DP_COM, COM_SW_RESET, 0);
    io->wr(io->ctx, DP_COM, COM_RESET_OVRD, kept->reset);
    io->wr(io->ctx, DP_REFGEN, REFGEN_ON, kept->refgen);
}

bool dp_match_output(const struct dp_io *io)
{
    uint32_t branch = io->rd(io->ctx, DP_DISPCC, 0x204c), want, have, pace;
    bool changed = false;
    if (!(branch & 1) || branch >> 31)
        return false;
    want = io->rd(io->ctx, DP_INTF, 0x60) & 1 ? 0x10 : 0; /* INTF_CONFIG2, data bus widened */
    have = io->rd(io->ctx, DP_P0, 0x14);                  /* MMSS_DP_INTF_CONFIG */
    if ((have & 0x10) != want) {
        io->wr(io->ctx, DP_P0, 0x14, (have & ~0x10u) | want);
        changed = true;
    }
    pace = io->rd(io->ctx, DP_P0, 0x7c); /* MMSS_DP_DSC_DTO, bit 1: takes pixels without waiting for them */
    if (pace & 2) {
        io->wr(io->ctx, DP_P0, 0x7c, pace & ~2u);
        changed = true;
    }
    return changed;
}

uint32_t dp_link_now(const struct dp_io *io)
{
    return (io->rd(io->ctx, DP_LINK, LINK_CTRL) & 1) | ((io->rd(io->ctx, DP_LINK, LINK_CONFIG) >> 4 & 3) + 1) << 4 |
           (io->rd(io->ctx, DP_LINK, LINK_STATE) & 0x1ff) << 16;
}
