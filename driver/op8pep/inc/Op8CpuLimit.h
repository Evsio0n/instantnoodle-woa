/* 2026-12-15: PEP stage 5a: the thermal cap, op8gov -> op8pep. IN2010 only.
 *
 * Why: since stage 4b (#56, daily) Windows picks the CPU rows and op8gov applies them below its thermal cap
 * (inc/Op8CpuDemand.h). When the cap drops, Windows does not know: it keeps asking for the top rows (op8gov counts them
 * as Clamped) and its PERF_CONSTRAINTS answer from op8pep still says "top row, no limit". Windows has a documented way
 * for a PEP to report an out-of-band thermal limit (learn.microsoft.com ppm-power-control-codes,
 * GUID_PPM_PERF_CONSTRAINT_CHANGE; PEP_PPM_PERF_CONSTRAINTS with PERFORMANCE_LIMIT_THERMAL). op8gov owns the cap, so
 * it publishes the cap here and op8pep turns it into that report. Nothing in this channel writes hardware.
 *
 * Wire: ExNotifyCallback(\Callback\Op8In2010CpuLimitV1, Argument1 = KeQueryInterruptTime() of the publish,
 * Argument2 = packet). No pointers. Packet: tag 0x4C in bits 63:56, version 1 in 55:48, bit 40 = op8gov's guard has
 * tripped (it handed the domains back to the firmware rows), valid-domain mask in 26:24, cap row (hardware row index)
 * of silver / gold / prime in 7:0 / 15:8 / 23:16. Valid mask 0 = op8gov no longer limits anything (unload).
 * op8gov publishes when the packet changes and every 2 s (heartbeat), so a late subscriber catches up. The packet is a
 * state, not a stream: the receiver keeps the last one. */
#pragma once
#define OP8_LIMIT_NAME L"\\Callback\\Op8In2010CpuLimitV1"
#define OP8_LIMIT_TAG 0x4Cu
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
            return 0;                                       /* a row without its valid bit */
    if ((p & OP8_LIMIT_TRIPPED) && !(p >> 24 & 7u))
        return 0;                                           /* tripped, yet nothing limited */
    return 1;
}
/* Highest row domain d may run at, given the top row of its table: the cap when the packet names the domain, else top. */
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
