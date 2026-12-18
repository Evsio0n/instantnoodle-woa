/* SPDX-License-Identifier: MIT */
/*
 * Processor speeds the thermal cap allows, op8gov -> op8pep. IN2010 only.
 *
 * Sent with ExNotifyCallback on \Callback\Op8In2010CpuLimitV1, same form as Op8CpuDemand.h: 0x4C in bits 56-63,
 * version 1 in 48-55, bit 40 = op8gov's temperature guard has tripped, a valid bit per cluster in 24-26, the highest
 * row allowed per cluster below. No valid bit = no limit. op8gov sends a change at most every 250 ms (a cap in between
 * can be skipped) and repeats it every 2 s; the last packet counts.
 */
#pragma once
#define OP8_LIMIT_NAME    L"\\Callback\\Op8In2010CpuLimitV1"
#define OP8_LIMIT_TAG     0x4Cu
#define OP8_LIMIT_VERSION 1u
#define OP8_LIMIT_TRIPPED (1ull << 40)

static inline unsigned long long Op8PackLimit(unsigned valid, const unsigned cap[3], unsigned tripped)
{
    unsigned long long p = (unsigned long long)OP8_LIMIT_TAG << 56 | (unsigned long long)OP8_LIMIT_VERSION << 48;
    for (unsigned d = 0; d < 3; d++)
        if ((valid >> d) & 1u && cap[d] < 32u) {
            p |= 1ull << (24 + d);
            p |= (unsigned long long)cap[d] << (8 * d);
        }
    if (tripped && (p >> 24 & 7u))
        p |= OP8_LIMIT_TRIPPED;
    return p;
}

static inline int Op8LimitWellFormed(unsigned long long p)
{
    if ((p >> 56) != OP8_LIMIT_TAG || ((p >> 48) & 0xff) != OP8_LIMIT_VERSION || (p & 0x0000fefff8000000ull))
        return 0;
    for (unsigned d = 0; d < 3; d++)
        if (!((p >> (24 + d)) & 1u) && ((p >> (8 * d)) & 0xff))
            return 0; /* a row without its valid bit */
    if ((p & OP8_LIMIT_TRIPPED) && !(p >> 24 & 7u))
        return 0; /* tripped, yet nothing limited */
    return 1;
}

/* Highest row domain d may run at: the cap when the packet names the domain, but never above top, the last row of
 * its table. */
static inline unsigned Op8LimitRow(unsigned long long p, unsigned d, unsigned top)
{
    if (d >= 3 || !Op8LimitWellFormed(p) || !((p >> (24 + d)) & 1u))
        return top;
    unsigned row = (unsigned)(p >> (8 * d)) & 0xffu;
    return row < top ? row : top;
}

/* Whether domain d is limited: below its top row, or op8gov tripped while it limits the domain. */
static inline int Op8LimitThermal(unsigned long long p, unsigned d, unsigned top)
{
    if (d >= 3 || !Op8LimitWellFormed(p) || !((p >> (24 + d)) & 1u))
        return 0;
    return Op8LimitRow(p, d, top) < top || (p & OP8_LIMIT_TRIPPED) != 0;
}
