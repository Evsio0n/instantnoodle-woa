/* SPDX-License-Identifier: MIT */
/*
 * Performance state sets of GPU0's display components, as the firmware's ACPI tables define them. Unit 1 is a clock in
 * Hz, unit 2 a bandwidth.
 */
#include "Op8Display.h"

static const uint64_t values0[] = { 1ULL, 0ULL };
static const uint64_t values1[] = { 4ULL, 3ULL, 2ULL, 1ULL, 0ULL };
static const uint64_t values2[] = { 460000000ULL, 345000000ULL, 300000000ULL, 200000000ULL, 171428571ULL,
                                    150000000ULL, 100000000ULL, 85710000ULL,  19200000ULL,  0ULL };
static const uint64_t values3[] = { 15817700000ULL, 15417700000ULL, 15017700000ULL, 14617700000ULL, 14217700000ULL,
                                    13817700000ULL, 13417700000ULL, 13017700000ULL, 12617700000ULL, 12217700000ULL,
                                    11817700000ULL, 11417700000ULL, 11017700000ULL, 10617700000ULL, 10217700000ULL,
                                    10126000000ULL, 9600000000ULL,  9200000000ULL,  8800000000ULL,  8400000000ULL,
                                    8000000000ULL,  7600000000ULL,  7200000000ULL,  6800000000ULL,  6400000000ULL,
                                    6000000000ULL,  5600000000ULL,  5200000000ULL,  4800000000ULL,  4400000000ULL,
                                    4000000000ULL,  3600000000ULL,  3200000000ULL,  2800000000ULL,  2400000000ULL,
                                    2000000000ULL,  1600000000ULL,  1500000000ULL,  1400000000ULL,  1300000000ULL,
                                    1200000000ULL,  1100000000ULL,  1000000000ULL,  900000000ULL,   800000000ULL,
                                    700000000ULL,   600000000ULL,   500000000ULL,   400000000ULL,   0ULL };
static const uint64_t values4[] = { 800000000ULL, 0ULL };
static const uint64_t values5[] = {
    15817700000ULL, 15417700000ULL, 15017700000ULL, 14617700000ULL, 14217700000ULL, 13817700000ULL, 13417700000ULL,
    13017700000ULL, 12617700000ULL, 12217700000ULL, 11817700000ULL, 11417700000ULL, 11017700000ULL, 10617700000ULL,
    10217700000ULL, 9817700000ULL,  9417700000ULL,  9017700000ULL,  8617700000ULL,  8217700000ULL,  7817700000ULL,
    7417700000ULL,  7017700000ULL,  6617700000ULL,  6217700000ULL,  5817700000ULL,  5417700000ULL,  5017700000ULL,
    4617700000ULL,  4217700000ULL,  3817700000ULL,  3417700000ULL,  3017700000ULL,  2617700000ULL,  2400000000ULL,
    2300000000ULL,  2200000000ULL,  2100000000ULL,  2000000000ULL,  1900000000ULL,  1800000000ULL,  1700000000ULL,
    1600000000ULL,  1500000000ULL,  1400000000ULL,  1300000000ULL,  1200000000ULL,  1100000000ULL,  1000000000ULL,
    900000000ULL,   800000000ULL,   700000000ULL,   600000000ULL,   500000000ULL,   400000000ULL,   0ULL
};

static const uint64_t values6[] = { 460000000ULL, 345000000ULL, 300000000ULL, 171428571ULL, 19200000ULL, 0ULL };
static const uint64_t values7[] = { 2ULL, 1ULL, 0ULL };
static const uint64_t values8[] = { 533000000ULL, 444000000ULL, 365000000ULL, 338000000ULL,
                                    240000000ULL, 200000000ULL, 0ULL };
static const uint64_t values9[] = { 22000000000ULL, 21800000000ULL, 21600000000ULL,
                                    21400000000ULL, 21200000000ULL, 21000000000ULL,
                                    20800000000ULL, 20600000000ULL, 20400000000ULL,
                                    20200000000ULL, 20000000000ULL, 19800000000ULL,
                                    19600000000ULL, 19400000000ULL, 19200000000ULL,
                                    19000000000ULL, 18800000000ULL, 18600000000ULL,
                                    18400000000ULL, 18200000000ULL, 18000000000ULL,
                                    17800000000ULL, 17600000000ULL, 17400000000ULL,
                                    17200000000ULL, 17000000000ULL, 16800000000ULL,
                                    16600000000ULL, 16400000000ULL, 16200000000ULL,
                                    16000000000ULL, 15800000000ULL, 15600000000ULL,
                                    15400000000ULL, 15200000000ULL, 15000000000ULL,
                                    14800000000ULL, 14600000000ULL, 14400000000ULL,
                                    14200000000ULL, 14000000000ULL, 13800000000ULL,
                                    13600000000ULL, 13400000000ULL, 13200000000ULL,
                                    13000000000ULL, 12800000000ULL, 12600000000ULL,
                                    12400000000ULL, 12200000000ULL, 12000000000ULL,
                                    11800000000ULL, 11600000000ULL, 11400000000ULL,
                                    11200000000ULL, 11000000000ULL, 10800000000ULL,
                                    10600000000ULL, 10400000000ULL, 10200000000ULL,
                                    10000000000ULL, 9800000000ULL,  9600000000ULL,
                                    9400000000ULL,  9200000000ULL,  9000000000ULL,
                                    8800000000ULL,  8600000000ULL,  8400000000ULL,
                                    8200000000ULL,  8000000000ULL,  7800000000ULL,
                                    7600000000ULL,  7400000000ULL,  7200000000ULL,
                                    7000000000ULL,  6800000000ULL,  6600000000ULL,
                                    6400000000ULL,  6200000000ULL,  6000000000ULL,
                                    5800000000ULL,  5600000000ULL,  5400000000ULL,
                                    5200000000ULL,  5000000000ULL,  4800000000ULL,
                                    4600000000ULL,  4400000000ULL,  4200000000ULL,
                                    4000000000ULL,  3800000000ULL,  3600000000ULL,
                                    3400000000ULL,  3200000000ULL,  3000000000ULL,
                                    2800000000ULL,  2600000000ULL,  2400000000ULL,
                                    2200000000ULL,  2000000000ULL,  1800000000ULL,
                                    1600000000ULL,  1400000000ULL,  1200000000ULL,
                                    1000000000ULL,  800000000ULL,   600000000ULL,
                                    400000000ULL,   200000000ULL,   0ULL };
static const uint64_t values10[] = { 3ULL, 2ULL, 1ULL, 0ULL };
static const uint64_t values11[] = { 0ULL };
static const DisplayComponent schema[12] = { { 6,
                                               { { "INTERNAL1_RESET", 0, 2, values0 },
                                                 { "INTERNAL1_FOOTSWITCH_OVERRIDE", 0, 2, values0 },
                                                 { "INTERNAL1_SCAN_CONTROL", 0, 5, values1 },
                                                 { "INTERNAL1_CORE_CLOCK_CONTROL", 1, 10, values2 },
                                                 { "INTERNAL1_EBI_BANDWIDTH", 2, 50, values3 },
                                                 { "INTERNAL1_EBI_INSTANT_BANDWIDTH", 2, 2, values4 } } },
                                             { 0 },
                                             { 4,
                                               { { "MDPBLT_RESET", 0, 2, values0 },
                                                 { "MDPBLT_FOOTSWITCH_OVERRIDE", 0, 2, values0 },
                                                 { "MDPBLT_CORE_CLOCK_CONTROL", 1, 10, values2 },
                                                 { "MDPBLT_AXI_BANDWIDTH_CONTROL", 2, 56, values5 } } },
                                             { 4,
                                               { { "ROTATOR_RESET", 0, 2, values0 },
                                                 { "ROTATOR_FOOTSWITCH_OVERRIDE", 0, 2, values0 },
                                                 { "ROTATOR_CORE_CLOCK_CONTROL", 1, 6, values6 },
                                                 { "ROTATOR_AXI_BANDWIDTH_CONTROL", 2, 56, values5 } } },
                                             { 6,
                                               { { "VIDEO_RESET", 0, 3, values7 },
                                                 { "VIDEO_FOOTSWITCH_OVERRIDE", 0, 3, values7 },
                                                 { "VIDEO_CORE_CLOCK_CONTROL", 1, 7, values8 },
                                                 { "VIDEO_AXI_PORT_BW", 2, 111, values9 },
                                                 { "VIDEO_LLC_AXI_PORT_BW", 2, 111, values9 },
                                                 { "VIDEO_CLOCK_DISABLE_ENABLE", 0, 4, values10 } } },
                                             { 3,
                                               { { "CRYPTO_RESET", 0, 2, values0 },
                                                 { "CRYPTO_FOOTSWITCH_OVERRIDE", 0, 2, values0 },
                                                 { "CRYPTO_CORE_CLOCK_CONTROL", 1, 1, values11 } } },
                                             { 6,
                                               { { "EXTERNAL1_RESET", 0, 2, values0 },
                                                 { "EXTERNAL1_FOOTSWITCH_OVERRIDE", 0, 2, values0 },
                                                 { "EXTERNAL1_CORE_CLOCK_CONTROL", 1, 10, values2 },
                                                 { "EXTERNAL1_EBI_BANDWIDTH", 2, 50, values3 },
                                                 { "EXTERNAL1_EBI_INSTANT_BANDWIDTH", 2, 2, values4 },
                                                 { "EXTERNAL1_SCAN_CONTROL", 0, 4, values10 } } },
                                             { 6,
                                               { { "EXTERNAL2_RESET", 0, 2, values0 },
                                                 { "EXTERNAL2_FOOTSWITCH_OVERRIDE", 0, 2, values0 },
                                                 { "EXTERNAL2_CORE_CLOCK_CONTROL", 1, 10, values2 },
                                                 { "EXTERNAL2_EBI_BANDWIDTH", 2, 50, values3 },
                                                 { "EXTERNAL2_EBI_INSTANT_BANDWIDTH", 2, 2, values4 },
                                                 { "EXTERNAL2_SCAN_CONTROL", 0, 4, values10 } } },
                                             { 6,
                                               { { "EXTERNAL3_RESET", 0, 2, values0 },
                                                 { "EXTERNAL3_FOOTSWITCH_OVERRIDE", 0, 2, values0 },
                                                 { "EXTERNAL3_CORE_CLOCK_CONTROL", 1, 10, values2 },
                                                 { "EXTERNAL3_EBI_BANDWIDTH", 2, 50, values3 },
                                                 { "EXTERNAL3_EBI_INSTANT_BANDWIDTH", 2, 2, values4 },
                                                 { "EXTERNAL3_SCAN_CONTROL", 0, 4, values10 } } },
                                             { 6,
                                               { { "EXTERNAL4_RESET", 0, 2, values0 },
                                                 { "EXTERNAL4_FOOTSWITCH_OVERRIDE", 0, 2, values0 },
                                                 { "EXTERNAL4_CORE_CLOCK_CONTROL", 1, 10, values2 },
                                                 { "EXTERNAL4_EBI_BANDWIDTH", 2, 50, values3 },
                                                 { "EXTERNAL4_EBI_INSTANT_BANDWIDTH", 2, 2, values4 },
                                                 { "EXTERNAL4_SCAN_CONTROL", 0, 4, values10 } } },
                                             { 6,
                                               { { "EXTERNAL5_RESET", 0, 2, values0 },
                                                 { "EXTERNAL5_FOOTSWITCH_OVERRIDE", 0, 2, values0 },
                                                 { "EXTERNAL5_CORE_CLOCK_CONTROL", 1, 10, values2 },
                                                 { "EXTERNAL5_EBI_BANDWIDTH", 2, 50, values3 },
                                                 { "EXTERNAL5_EBI_INSTANT_BANDWIDTH", 2, 2, values4 },
                                                 { "EXTERNAL5_SCAN_CONTROL", 0, 4, values10 } } },
                                             { 6,
                                               { { "EXTERNAL6_RESET", 0, 2, values0 },
                                                 { "EXTERNAL6_FOOTSWITCH_OVERRIDE", 0, 2, values0 },
                                                 { "EXTERNAL6_CORE_CLOCK_CONTROL", 1, 10, values2 },
                                                 { "EXTERNAL6_EBI_BANDWIDTH", 2, 50, values3 },
                                                 { "EXTERNAL6_EBI_INSTANT_BANDWIDTH", 2, 2, values4 },
                                                 { "EXTERNAL6_SCAN_CONTROL", 0, 4, values10 } } } };

const DisplayComponent *Op8DisplaySchema(unsigned c)
{
    return c < 12 && c != 1 ? &schema[c] : 0;
}

/* Applies a whole batch to the record or nothing. */
int Op8DisplayCapture(DisplayPerf *p, unsigned c, const DisplayChange *batch, unsigned count)
{
    const DisplayComponent *d = Op8DisplaySchema(c);
    if (!d || !p || !batch || !count || count > d->sets)
        return 0;
    DisplayPerf next = *p;
    unsigned seen = 0;
    for (unsigned k = 0; k < count; k++) {
        unsigned j = batch[k].set;
        if (j >= d->sets || (seen & (1u << j)) || batch[k].index >= d->set[j].count)
            return 0;
        seen |= 1u << j;
        next.index[j] = batch[k].index;
    }
    next.valid |= seen;
    *p = next;
    return 1;
}

int Op8DisplayValue(const DisplayPerf *p, unsigned c, unsigned j, uint64_t *v)
{
    const DisplayComponent *d = Op8DisplaySchema(c);
    if (!d || !v || !p || j >= d->sets || !(p->valid & (1u << j)) || p->index[j] >= d->set[j].count)
        return 0;
    *v = d->set[j].value[p->index[j]];
    return 1;
}
