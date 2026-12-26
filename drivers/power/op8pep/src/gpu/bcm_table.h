/* SPDX-License-Identifier: MIT */
/*
 * RPMh bandwidth commands for the GPU: two paths, with this board's levels only.
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

typedef struct {
    uint64_t ib, ab;
} Op8Bw;

typedef struct {
    uint32_t addr, data, wait;
} Op8Command;

typedef struct {
    const char *master, *slave;
    uint32_t levels;
    const Op8Bw *bw;
} Op8Request;

typedef struct {
    uint32_t bytes;
    Op8Command *buffer;
    uint32_t written;
} Op8Response;

enum { BcmCfg = 1, BcmDdr = 3, DdrLevels = 11, MaxCommands = BcmDdr * DdrLevels };

enum { Op8BcmCn0, Op8BcmMc0, Op8BcmSh0, Op8BcmAcv, Op8BcmCount };
/* Command addresses of the bandwidth nodes, from the SM8250 command database. They are RPMh addresses, not memory. */
static const struct {
    char name[4];
    uint32_t address;
} Op8KonaBcm[Op8BcmCount] = { { "CN0", 0x50074 }, { "MC0", 0x50000 }, { "SH0", 0x50004 }, { "ACV", 0x5007c } };
#define OP8_MASTER "ICBID_MASTER_GFX3D"
#define OP8_CFG    "ICBID_SLAVE_GFX3D_CFG"
#define OP8_DDR    "ICBID_SLAVE_EBI1"
static inline uint32_t Op8Route(const char *master, const char *slave)
{
    if (!master || !slave || strcmp(master, OP8_MASTER))
        return 0;
    if (!strcmp(slave, OP8_CFG))
        return BcmCfg;
    if (!strcmp(slave, OP8_DDR))
        return BcmDdr;
    return 0;
}

static inline uint32_t Op8BuildTable(uint32_t path, const Op8Bw *bw, uint32_t n, Op8Command *out, uint32_t bytes)
{
    if (!bw || !out || !((path == BcmCfg && n == 2) || (path == BcmDdr && n == DdrLevels)))
        return 0;
    uint32_t total = n * path;
    if (bytes < total * sizeof(*out))
        return 0;
    for (uint32_t i = 0; i < n; i++)
        if (bw[i].ab)
            return 0;
    if (path == BcmCfg && (bw[0].ib != 0 || bw[1].ib != 1))
        return 0;
    /* The board DDR profile has identical zero payloads at all 11 levels.
     * It must not be used as a general bandwidth-to-vote conversion. */

    /* DDR levels in the order of the GPU0.PMCL table. */
    static const uint64_t p007[DdrLevels] = { 8369000000ULL, 7217000000ULL, 6218000000ULL, 5412000000ULL,
                                              4068000000ULL, 3070000000ULL, 2724000000ULL, 2186000000ULL,
                                              1802000000ULL, 1198000000ULL, 0ULL };
    if (path == BcmDdr)
        for (uint32_t i = 0; i < n; i++)
            if (bw[i].ib != p007[i])
                return 0;
    static const unsigned ddr[BcmDdr] = { Op8BcmMc0, Op8BcmSh0, Op8BcmAcv };
    for (uint32_t i = 0; i < n; i++) {
        for (uint32_t j = 0; j < path; j++) {
            Op8Command *item = out + i * path + j;
            item->addr = Op8KonaBcm[path == BcmCfg ? Op8BcmCn0 : ddr[j]].address;
            item->data = 0x60000000u + (path == BcmCfg && i == 1);
            item->wait = (j == 0);
        }
    }
    return total;
}
