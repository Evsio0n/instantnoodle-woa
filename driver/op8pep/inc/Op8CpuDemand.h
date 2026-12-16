/* 2026-12-15: PEP stage 4b: the CPU performance demand of Windows PPM,
 * op8pep -> op8gov. IN2010 only.
 *
 * Why this way: Windows hands CPU performance to op8pep (stage 4a, #52/#53: event 55 "Power Engine Plugin", PERF_SET_STATE
 * rows follow the load per cluster). op8gov v3 already owns the three EPSS PERF_STATE registers and every thermal
 * protection the daily system relies on (TSENS cap, 75 C guard, firmware rows on a trip). Two writers on one register
 * would race, and op8gov stops on a foreign write. So op8pep does not write EPSS: it publishes the row Windows asked for,
 * and op8gov uses it instead of its own load estimate, always below its thermal cap and never while tripped.
 *
 * Wire: ExNotifyCallback(\Callback\Op8In2010CpuDemandV1, Argument1 = KeQueryInterruptTime() of the publish,
 * Argument2 = packet). No pointers. Packet: tag 0x52 in bits 63:56, version 1 in 55:48, valid-domain mask in 26:24
 * (bit d = Windows has asked domain d at least once), hardware row of silver / gold / prime in 7:0 / 15:8 / 23:16.
 * op8pep publishes on every PERF_SET_STATE and again on every PERF_CHECK_COMPLETE (a heartbeat, ~30/s on #52), so the
 * receiver can tell a live PEP from a stale value: a packet older than OP8_DEMAND_FRESH_MS is ignored. */
#pragma once
#define OP8_DEMAND_NAME L"\\Callback\\Op8In2010CpuDemandV1"
#define OP8_DEMAND_TAG 0x52u
#define OP8_DEMAND_VERSION 1u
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
            return 0;                                       /* a row without its valid bit */
    return 1;
}
/* Row Windows wants for domain d, or 32 when there is none: malformed, not yet asked, stale, from the future by more
 * than one period, or outside the hardware table. now/stamp: KeQueryInterruptTime() units (100 ns). */
static inline unsigned Op8DemandRow(unsigned long long p, unsigned long long stamp, unsigned long long now,
                                    unsigned d, unsigned rows)
{
    if (d >= 3 || !stamp || !Op8DemandWellFormed(p) || !((p >> (24 + d)) & 1u))
        return 32u;
    if (stamp > now ? stamp - now > 1000000ull : now - stamp > (unsigned long long)OP8_DEMAND_FRESH_MS * 10000ull)
        return 32u;
    unsigned row = (unsigned)(p >> (8 * d)) & 0xffu;
    return row < rows && row < 32u ? row : 32u;
}
