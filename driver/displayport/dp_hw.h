/* SPDX-License-Identifier: MIT */
/*
 * dp_hw.h -- DisplayPort over USB-C on the OnePlus 8: the shared USB3/DP PHY set to DP, and the AUX channel.
 * Orders and values: OnePlus' SM8250 kernel (techpack/display/msm/dp, drivers/usb/dwc3/dwc3-msm.c) and the board's
 * device tree (qcom,dp-display). The firmware leaves the PHY in USB3 only (COM PHY_MODE_CTRL = 1), and
 * no AUX transfer ends in that state.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum dp_block {
    DP_GCC,
    DP_DISPCC,
    DP_AHB,
    DP_AUX,
    DP_PHY,
    DP_PLL,
    DP_COM,
    DP_USB,
    DP_REFGEN,
    DP_LINK,
    DP_TX0,
    DP_TX1,
    DP_P0,
    DP_INTF,
    DP_MDP,
    DP_PANEL,
    DP_CTL,
    DP_BLOCKS
};

struct dp_io {
    uint32_t (*rd)(void *ctx, enum dp_block block, uint32_t offset);
    void (*wr)(void *ctx, enum dp_block block, uint32_t offset, uint32_t value);
    void (*us)(void *ctx, uint32_t microseconds);
    void *ctx;
};

/* ---- dp_phy.c ---- */
struct dp_phy_kept {
    uint32_t mode, reset, typec, usb, refgen;
    bool valid;
}; /* as found, for dp_phy_to_usb */

/* 0: every clock and power domain the PHY, the DP block and the USB controller need is on; else a bit for each that
   is not.
   Nothing of them may be touched before (a register without its clock stops the phone). */
uint32_t dp_clocks_missing(const struct dp_io *io);
/* The PHY to DP on all four lanes, plug flipped or not; the USB controller goes on from its own clock (USB 2 only).
   false: the PHY does not show the new mode. */
bool dp_phy_to_dp(const struct dp_io *io, struct dp_phy_kept *kept, bool flipped);
/* What the main link does now, for the log: bit 0 on, bits 7:4 lanes, bits 24:16 the pattern or picture sent. */
uint32_t dp_link_now(const struct dp_io *io);
/* What the display driver wants of the DP block's pixel part but writes to another chip's address (0xae90a00; here
   it is 0xae91000):
   one or two pixels a clock as the display processor sends them (kernel: widebus), and no forced DTO ack while a
   picture runs (kernel: config_dto). With the ack left on, every other frame is black.
   Pixel clock not running: nothing is touched. true: something had to be changed. */
bool dp_match_output(const struct dp_io *io);

/* The phone's panel keeps its own tear check while an external display runs (dp_panel.c). keep: false when the
   values read are not a panel's own. restore: how many had been changed. */
enum { DP_PANEL_WORDS = 6 };

struct dp_panel_kept {
    uint32_t word[DP_PANEL_WORDS];
    bool valid;
};

bool dp_panel_keep(const struct dp_io *io, struct dp_panel_kept *kept);
uint32_t dp_panel_restore(const struct dp_io *io, const struct dp_panel_kept *kept);
/* Back to USB3 mode. The USB3 half of the PHY needs its start-up table again before SuperSpeed works (not done
 * here). */
void dp_phy_to_usb(const struct dp_io *io, const struct dp_phy_kept *kept);

/* ---- dp_aux.c ---- */
enum dp_aux_result { DP_AUX_OK, DP_AUX_SILENT, DP_AUX_TIMEOUT, DP_AUX_NACK, DP_AUX_DEFER, DP_AUX_BAD };

/* The AUX part of the PHY and of the controller on. No interrupt is enabled: the display driver owns the line. */
void dp_aux_start(const struct dp_io *io);
/* For a look between the display driver's own transfers: its AUX interrupts off (gives back what was on), and on
 * again. */
uint32_t dp_aux_hold(const struct dp_io *io);
void dp_aux_release(const struct dp_io *io, uint32_t held);
/* up to 16 bytes of the display's DPCD */
enum dp_aux_result dp_dpcd_read(const struct dp_io *io, uint32_t address, uint8_t *data, uint32_t n, uint32_t *raw);
enum dp_aux_result dp_dpcd_write(const struct dp_io *io, uint32_t address, const uint8_t *data, uint32_t n,
                                 uint32_t *raw);
/* one 128-byte block of the EDID (0 or 1) */
enum dp_aux_result dp_edid_read(const struct dp_io *io, uint32_t block, uint8_t data[128], uint32_t *raw);
/* header (block 0) and checksum right */
bool dp_edid_good(const uint8_t *data, uint32_t block);
/* the preferred picture of block 0: width, height and frames per second x 100; false: none */
bool dp_edid_mode(const uint8_t *data, uint32_t *width, uint32_t *height, uint32_t *hundredths);
