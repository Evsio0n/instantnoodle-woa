/* SPDX-License-Identifier: MIT */
/*
 * The idle state of all 14 components in one 64-bit word.
 *
 *   bits 0-23   GPU0 components 0-11, two bits each: 0 = not known, else F-state + 1
 *   bits 24-27  MMU0, MMU1
 *   bits 28-30  device registered: GPU0, MMU0, MMU1
 *   bits 32-63  update counter
 */
#pragma once
#include "Op8Resources.h"

typedef struct {
    uint32_t version, sequence, components, live, observed, clients;
    uint32_t complete;
    Op8RequestsV1 requested;
} Op8Demand;

static inline unsigned Op8SlotCount(unsigned index)
{
    return index == 0 ? 12u : (index < 3 ? 1u : 0u);
}

static inline unsigned Op8IdleLimit(unsigned index, unsigned component)
{
    if (component >= Op8SlotCount(index))
        return 0;
    return !index && component >= 2 && component <= 4 ? 3u : 2u;
}

static inline unsigned Op8Shift(unsigned index, unsigned component)
{
    return index ? (22u + index * 2u) : 2u * component;
}

static inline unsigned Op8DemandCode(uint32_t bits, unsigned index, unsigned component)
{
    if (component >= Op8SlotCount(index) || !(bits & (1u << (28u + index))))
        return 0;
    return (bits >> Op8Shift(index, component)) & 3u;
}

/* All three devices registered, and GRAPHICS and both SMMUs have reported a state. */
static inline int Op8DemandCovered(uint64_t word, uint32_t observed)
{
    if (((uint32_t)word >> 28) != 7u || observed != 7u)
        return 0;
    for (unsigned owner = 0; owner < 3; owner++) {
        for (unsigned c = 0; c < Op8SlotCount(owner); c++) {
            unsigned code = Op8DemandCode((uint32_t)word, owner, c);
            if (code > Op8IdleLimit(owner, c))
                return 0;
        }
    }
    return 1;
}

static inline Op8Demand Op8DescribeDemand(uint64_t word)
{
    Op8Demand d = { 0 };
    d.version = 1;
    d.sequence = (uint32_t)(word >> 32);
    d.components = (uint32_t)word & 0x0fffffffu;
    d.live = ((uint32_t)word >> 28) & 7u;
    for (unsigned i = 0; i < 3; i++) {
        unsigned code = Op8DemandCode((uint32_t)word, i, i ? 0 : 1);
        if (code)
            d.observed |= 1u << i;
        if (code == 1)
            d.clients |= 1u << i;
    }
    d.complete = (uint32_t)Op8DemandCovered(word, d.observed);
    d.requested = Op8DirectRequests(d.clients);
    return d;
}

/* Resource plan. 0 when a device is not registered, or GRAPHICS or an SMMU has not reported a state yet. */
static inline int Op8ResolveDemand(uint64_t word, Op8Plan *out)
{
    if (!out || ((uint32_t)word >> 28) != 7u)
        return 0;
    Op8Demand d = Op8DescribeDemand(word);
    if (!d.complete)
        return 0;

    Op8Plan plan = Op8MakePlan(d.clients);
    if (!Op8DependenciesValid(&plan))
        return 0;
    *out = plan;
    return 1;
}
