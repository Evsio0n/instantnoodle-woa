/* SPDX-License-Identifier: MIT */
/* dp_panel.c -- keeps the phone's own panel in step. When an external display starts, Qualcomm's Windows driver
   writes that display's lines and refresh rate into the tear check of the panel's output (INTF_1) and leaves them
   there:
   with a 4K display, 2160 lines at 60 Hz in place of 2400 at 90. The panel then shows dark bands. */
#include "dp_hw.h"

enum {
    TE_ON = 0x284,
    TE_COUNT = 0x288,
    TE_HEIGHT = 0x28c,
    TE_FIRST = 0x294,
    TE_WINDOW = 0x29c,
    TE_START = 0x2a0,
    TE_READ = 0x2a8
};

static const uint16_t order[DP_PANEL_WORDS] = {TE_HEIGHT, TE_FIRST, TE_READ, TE_START, TE_WINDOW, TE_COUNT};

/* registers of the display processor answer only with its domain, bus clock and core clock on */
static bool display_is_clocked(const struct dp_io *io)
{
    uint32_t bus = io->rd(io->ctx, DP_DISPCC, 0x2080), core = io->rd(io->ctx, DP_DISPCC, 0x200c);
    return io->rd(io->ctx, DP_DISPCC, 0x3000) >> 31 && (bus & 1) && !(bus >> 31) && (core & 1) && !(core >> 31) &&
           (io->rd(io->ctx, DP_PANEL, TE_ON) & 1);
}

bool dp_panel_keep(const struct dp_io *io, struct dp_panel_kept *kept)
{
    uint32_t k;
    kept->valid = false;
    if (!display_is_clocked(io))
        return false;
    for (k = 0; k < DP_PANEL_WORDS; k++)
        kept->word[k] = io->rd(io->ctx, DP_PANEL, order[k]);
    /* the panel's own set-up starts at its last line and reads one before it; the foreign one does not */
    kept->valid = kept->word[1] && kept->word[1] == kept->word[3] && kept->word[2] == kept->word[1] - 1;
    return kept->valid;
}

uint32_t dp_panel_restore(const struct dp_io *io, const struct dp_panel_kept *kept)
{
    uint32_t k, changed = 0;
    if (!kept->valid || !display_is_clocked(io))
        return 0;
    for (k = 0; k < DP_PANEL_WORDS; k++)
        if (io->rd(io->ctx, DP_PANEL, order[k]) != kept->word[k]) {
            io->wr(io->ctx, DP_PANEL, order[k], kept->word[k]);
            changed++;
        }
    return changed;
}
