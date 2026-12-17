/* SPDX-License-Identifier: MIT */
/*
 * Processor speeds Windows wants, op8pep -> op8gov. IN2010 only.
 *
 * Sent with ExNotifyCallback on \Callback\Op8In2010CpuDemandV1. Argument 1 is the interrupt time, argument 2 the
 * packet; no pointers. Packet: 0x52 in bits 56-63, version 1 in 48-55, a valid bit per cluster in 24-26, then the
 * hardware row of the silver, gold and prime cluster in one byte each. Once Windows has asked for something, op8pep
 * sends on every request and every performance check, so op8gov can tell a live PEP from an old value.
 */
#pragma once
#define OP8_DEMAND_NAME     L"\\Callback\\Op8In2010CpuDemandV1"
#define OP8_DEMAND_TAG      0x52u
#define OP8_DEMAND_VERSION  1u
#define OP8_DEMAND_FRESH_MS 1000u

static inline unsigned long long Op8PackDemand(unsigned valid, const unsigned row[3])
{
    unsigned long long p = (unsigned long long)OP8_DEMAND_TAG << 56 | (unsigned long long)OP8_DEMAND_VERSION << 48;
    for (unsigned d = 0; d < 3; d++)
        if ((valid >> d) & 1u && row[d] < 32u) {
            p |= 1ull << (24 + d);
            p |= (unsigned long long)row[d] << (8 * d);
        }
    return p;
}

static inline int Op8DemandWellFormed(unsigned long long p)
{
    if ((p >> 56) != OP8_DEMAND_TAG || ((p >> 48) & 0xff) != OP8_DEMAND_VERSION || (p & 0x0000fffff8000000ull))
        return 0;
    for (unsigned d = 0; d < 3; d++)
        if (!((p >> (24 + d)) & 1u) && ((p >> (8 * d)) & 0xff))
            return 0; /* a row without its valid bit */
    return 1;
}

/* Row Windows wants for domain d, or 32 when there is none: malformed, not yet asked, stale, from the future by more
 * than one period, or outside the hardware table. now/stamp: KeQueryInterruptTime() units (100 ns). */
static inline unsigned Op8DemandRow(unsigned long long p, unsigned long long stamp, unsigned long long now, unsigned d,
                                    unsigned rows)
{
    if (d >= 3 || !stamp || !Op8DemandWellFormed(p) || !((p >> (24 + d)) & 1u))
        return 32u;
    if (stamp > now ? stamp - now > 1000000ull : now - stamp > (unsigned long long)OP8_DEMAND_FRESH_MS * 10000ull)
        return 32u;
    unsigned row = (unsigned)(p >> (8 * d)) & 0xffu;
    return row < rows && row < 32u ? row : 32u;
}
