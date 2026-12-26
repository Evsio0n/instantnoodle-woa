/* SPDX-License-Identifier: MIT */
/*
 * Temperature packet from op8gov to op8pep (callback object, no pointers) and the record op8pep keeps. IN2010 only.
 */
#pragma once
#include <stdint.h>

#define OP8_THERMAL_NAME   L"\\Callback\\Op8In2010ThermalV1"
#define OP8_TSENS_REQUIRED 0x01ffffffu

enum {
    Op8NoSample = 1,
    Op8SensorLost = 2,
    Op8Hot = 4,
    Op8Limited = 8,
    Op8GovFault = 16,
    Op8OwnershipLost = 32,
    Op8Late = 64,
    Op8BadFormat = 128,
    Op8Stopped = 256,
    Op8Incomplete = 512,
    Op8NotExclusive = 1024,
    Op8NoBudget = 2048
};

typedef struct {
    uint64_t stamp;
    int32_t deciC;
    uint32_t mask, period, reasons, latched, samples;
} Op8Thermal;

typedef struct {
    Op8Thermal sensor;
    uint64_t now, demand;
    uint32_t version, veto;
} Op8ThermalRecord;

/* 25 sensor bits, 11 biased temperature bits, 9 bits for the sampling period in ms, 9 flags, two reserved bits and
 * an 8-bit type/version tag. */
static inline uint64_t Op8PackThermal(uint32_t mask, int32_t t, uint32_t ms, uint32_t flags)
{
    if (mask != OP8_TSENS_REQUIRED || t <= -300 || t >= 1500)
        flags |= Op8SensorLost;
    if (ms < 10 || ms > 500 || flags > 511)
        flags |= Op8BadFormat;
    if (t >= 750)
        flags |= Op8Hot;
    unsigned temp = (t <= -300 || t >= 1500) ? 0u : (unsigned)(t + 300);
    return ((uint64_t)0x51 << 56) | ((uint64_t)(flags & 511) << 45) | ((uint64_t)(ms & 511) << 36) |
           ((uint64_t)temp << 25) | (mask & OP8_TSENS_REQUIRED);
}

static inline uint32_t Op8AgeFault(uint64_t now, uint64_t stamp, uint32_t ms)
{
    if (!stamp || now < stamp || ms < 10 || ms > 500)
        return Op8Late;
    /* Three sampling intervals, capped at one second. */
    return now - stamp > (uint64_t)(ms > 333 ? 1000 : 3 * ms) * 10000 ? Op8Late : 0;
}

static inline void Op8ReceiveThermal(Op8Thermal *s, uint64_t now, uint64_t stamp, uint64_t data)
{
    uint32_t ms = (uint32_t)(data >> 36) & 511u, flags = (uint32_t)(data >> 45) & 511u;
    uint32_t mask = (uint32_t)data & OP8_TSENS_REQUIRED;
    int32_t t = (int32_t)((data >> 25) & 2047u) - 300;
    if ((data >> 54) != (0x51u << 2) || ms < 10 || ms > 500)
        flags |= Op8BadFormat;
    if (mask != OP8_TSENS_REQUIRED || t <= -300 || t >= 1500)
        flags |= Op8SensorLost;
    if (t >= 750)
        flags |= Op8Hot;
    flags |= Op8AgeFault(now, stamp, ms);
    if (s->samples && (stamp <= s->stamp || ms != s->period || Op8AgeFault(stamp, s->stamp, s->period)))
        flags |= Op8Late;
    s->stamp = stamp;
    s->mask = mask;
    s->period = ms;
    s->deciC = t;
    s->reasons = flags;
    s->latched |= flags;
    if (s->samples != UINT32_MAX)
        s->samples++;
}

static inline uint32_t Op8ThermalVeto(const Op8Thermal *s, uint64_t now)
{
    if (!s || !s->samples)
        return Op8NoSample;
    return s->latched | s->reasons | Op8AgeFault(now, s->stamp, s->period);
}
