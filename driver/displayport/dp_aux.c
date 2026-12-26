/* SPDX-License-Identifier: MIT */
/* dp_aux.c -- the display's side channel: DPCD and EDID (dp_aux.c, dp_catalog.c and dp_catalog_v420.c of OnePlus' kernel). */
#include "dp_hw.h"

/* dp_ahb */
#define AHB_INTR      0x20u /* per cause: status, ack (<< 1), enable (<< 2) */
#define DONE          (1u << 3)
#define WRONG_ADDRESS (1u << 6)
#define TIMED_OUT     (1u << 9)
#define NACK_DEFER    (1u << 12)
#define WRONG_COUNT   (1u << 15)
#define I2C_NACK      (1u << 18)
#define I2C_DEFER     (1u << 21)
#define AUX_ERROR     (1u << 27)
#define CAUSES        (DONE | WRONG_ADDRESS | TIMED_OUT | NACK_DEFER | WRONG_COUNT | I2C_NACK | I2C_DEFER | AUX_ERROR)
/* dp_aux */
#define AUX_CTRL      0x30u
#define AUX_DATA      0x34u
#define AUX_TRANS     0x38u
#define AUX_TIMEOUT   0x3cu
#define AUX_LIMITS    0x40u
#define TRANS_GO      (1u << 9)
#define TRANS_I2C     (1u << 8)
#define TRANS_NO_ADDR (1u << 10)
#define TRANS_NO_STOP (1u << 11)
#define DATA_FIRST    (1u << 31)
/* dp_phy, version 4.2 */
#define PHY_PD         0x18u
#define PHY_AUX_CFG0   0x20u
#define PHY_IRQ_MASK   0x54u
#define PHY_IRQ_CLEAR  0x58u
#define PHY_IRQ_STATUS 0xd8u
#define PLL_BIAS       0x44u

void dp_aux_start(const struct dp_io *io)
{
    static const uint8_t board[10] = {0x00, 0x13, 0xa4, 0x00, 0x0a,
                                      0x26, 0x0a, 0x03, 0xb7, 0x03}; /* qcom,aux-cfgN-settings */
    uint32_t k, v;
    io->wr(io->ctx, DP_PHY, PHY_PD, 0x67);
    io->wr(io->ctx, DP_PLL, PLL_BIAS, 0x17);
    for (k = 0; k < 10; k++)
        io->wr(io->ctx, DP_PHY, PHY_AUX_CFG0 + 4 * k, board[k]);
    io->wr(io->ctx, DP_PHY, PHY_IRQ_MASK, 0x1f);
    v = io->rd(io->ctx, DP_AUX, AUX_CTRL);
    io->wr(io->ctx, DP_AUX, AUX_CTRL, v | 2);
    io->us(io->ctx, 1000);
    io->wr(io->ctx, DP_AUX, AUX_CTRL, v & ~2u);
    io->wr(io->ctx, DP_AUX, AUX_CTRL, (v & ~2u) | 1);
    io->wr(io->ctx, DP_AUX, AUX_TIMEOUT, 0xffff);
    io->wr(io->ctx, DP_AUX, AUX_LIMITS, 0xffff);
}

uint32_t dp_aux_hold(const struct dp_io *io)
{
    uint32_t held = io->rd(io->ctx, DP_AHB, AHB_INTR) & 0x24924924u; /* every enable of this register */
    io->wr(io->ctx, DP_AHB, AHB_INTR, held & ~(CAUSES << 2));
    return held;
}

void dp_aux_release(const struct dp_io *io, uint32_t held) { io->wr(io->ctx, DP_AHB, AHB_INTR, held | CAUSES << 1); }

static enum dp_aux_result aux_transfer(const struct dp_io *io, bool i2c, bool reading, uint32_t address, uint8_t *data,
                                       uint32_t n, uint32_t *raw)
{
    uint8_t head[4] = {(uint8_t)((address >> 16 & 0xf) | (reading ? 0x10 : 0)), (uint8_t)(address >> 8),
                       (uint8_t)address, (uint8_t)(n - 1)};
    uint32_t k, seen = 0, total = reading ? 4 : 4 + n, enabled;
    if (!n || n > 16)
        return DP_AUX_BAD;
    for (k = 0; k < total; k++)
        io->wr(io->ctx, DP_AUX, AUX_DATA, (uint32_t)(k < 4 ? head[k] : data[k - 4]) << 8 | (k ? 0 : DATA_FIRST));
    io->wr(io->ctx, DP_AUX, AUX_TRANS, 0);
    (void)io->rd(io->ctx, DP_PHY, PHY_IRQ_STATUS);
    io->wr(io->ctx, DP_PHY, PHY_IRQ_CLEAR, 0x1f);
    io->wr(io->ctx, DP_PHY, PHY_IRQ_CLEAR, 0x9f);
    io->wr(io->ctx, DP_PHY, PHY_IRQ_CLEAR, 0);
    enabled = io->rd(io->ctx, DP_AHB, AHB_INTR) & CAUSES << 2;
    io->wr(io->ctx, DP_AHB, AHB_INTR, enabled | CAUSES << 1); /* old causes acknowledged, the enables as found */
    io->wr(io->ctx, DP_AUX, AUX_TRANS,
           TRANS_GO | (i2c ? TRANS_I2C | TRANS_NO_ADDR | (reading ? 0 : TRANS_NO_STOP) : 0));
    for (k = 0; k < 2500 && !seen; k++) { /* 250 ms, as Linux waits */
        io->us(io->ctx, 100);
        seen = io->rd(io->ctx, DP_AHB, AHB_INTR) & CAUSES;
    }
    if (raw)
        *raw = seen;
    if (seen)
        io->wr(io->ctx, DP_AHB, AHB_INTR, enabled | seen << 1);
    if (!seen)
        return DP_AUX_SILENT;
    if (seen & (I2C_DEFER | NACK_DEFER))
        return DP_AUX_DEFER;
    if (seen & I2C_NACK)
        return DP_AUX_NACK;
    if (seen & TIMED_OUT)
        return DP_AUX_TIMEOUT;
    if (seen & (WRONG_ADDRESS | WRONG_COUNT | AUX_ERROR) || !(seen & DONE))
        return DP_AUX_BAD;
    io->wr(io->ctx, DP_AUX, AUX_TRANS, io->rd(io->ctx, DP_AUX, AUX_TRANS) & ~TRANS_GO);
    if (!reading)
        return DP_AUX_OK;
    io->wr(io->ctx, DP_AUX, AUX_DATA, DATA_FIRST | 1);
    (void)io->rd(io->ctx, DP_AUX, AUX_DATA); /* the reply's command byte */
    for (k = 0; k < n; k++) {
        uint32_t v = io->rd(io->ctx, DP_AUX, AUX_DATA);
        if ((v >> 16 & 0xff) != k)
            return DP_AUX_BAD;
        data[k] = (uint8_t)(v >> 8);
    }
    return DP_AUX_OK;
}

static enum dp_aux_result aux_transfer_retry(const struct dp_io *io, bool i2c, bool reading, uint32_t address,
                                             uint8_t *data, uint32_t n, uint32_t *raw)
{
    enum dp_aux_result r = DP_AUX_SILENT;
    uint32_t k;
    for (k = 0; k < 7; k++) { /* the standard asks for up to seven tries */
        r = aux_transfer(io, i2c, reading, address, data, n, raw);
        if (r == DP_AUX_OK || r == DP_AUX_NACK || (r == DP_AUX_SILENT && k >= 1))
            break;
        io->us(io->ctx, 500);
    }
    return r;
}

enum dp_aux_result dp_dpcd_read(const struct dp_io *io, uint32_t address, uint8_t *data, uint32_t n, uint32_t *raw)
{
    return aux_transfer_retry(io, false, true, address, data, n, raw);
}

enum dp_aux_result dp_dpcd_write(const struct dp_io *io, uint32_t address, const uint8_t *data, uint32_t n,
                                 uint32_t *raw)
{
    uint8_t copy[16];
    uint32_t k;
    if (!n || n > sizeof(copy))
        return DP_AUX_BAD;
    for (k = 0; k < n; k++)
        copy[k] = data[k];
    return aux_transfer_retry(io, false, false, address, copy, n, raw);
}

enum dp_aux_result dp_edid_read(const struct dp_io *io, uint32_t block, uint8_t data[128], uint32_t *raw)
{
    uint32_t at;
    enum dp_aux_result r;
    if (block > 1)
        return DP_AUX_BAD;
    for (at = 0; at < 128; at += 16) {
        uint8_t offset = (uint8_t)(block * 128 + at);
        r = aux_transfer_retry(io, true, false, 0x50, &offset, 1, raw);
        if (r == DP_AUX_OK)
            r = aux_transfer_retry(io, true, true, 0x50, data + at, 16, raw);
        if (r != DP_AUX_OK)
            return r;
    }
    return DP_AUX_OK;
}

bool dp_edid_good(const uint8_t *data, uint32_t block)
{
    uint32_t k;
    uint8_t sum = 0;
    for (k = 0; k < 128; k++)
        sum = (uint8_t)(sum + data[k]);
    for (k = 0; !block && k < 8; k++)
        if (data[k] != (k && k < 7 ? 0xff : 0))
            return false;
    return !sum;
}

bool dp_edid_mode(const uint8_t *data, uint32_t *width, uint32_t *height, uint32_t *hundredths)
{
    const uint8_t *d = data + 54;
    uint32_t clock = d[0] | (uint32_t)d[1] << 8, ha = d[2] | (d[4] & 0xf0u) << 4, hb = d[3] | (d[4] & 0xfu) << 8;
    uint32_t va = d[5] | (d[7] & 0xf0u) << 4, vb = d[6] | (d[7] & 0xfu) << 8, all = (ha + hb) * (va + vb);
    if (!clock || !all)
        return false;
    *width = ha;
    *height = va;
    *hundredths = (uint32_t)((uint64_t)clock * 1000000u / all);
    return true;
}
