/* SPDX-License-Identifier: MIT */
/* Reasons why a resource vote would be refused. op8pep only reports them (Status_PowerGateV1). */
#pragma once
#include "demand.h"
#include "report/thermal_packet.h"

/* Bits 0-11 are in report/thermal_packet.h. */
enum { Op8SchemaMissing = 1u << 12, Op8DemandMoved = 1u << 13, Op8NoBackend = 1u << 16, Op8StateFault = 1u << 17 };

static inline uint32_t Op8PowerVeto(const Op8ThermalRecord *r, uint64_t registration, int exclusive)
{
    const Op8Thermal *t = &r->sensor;
    Op8Plan plan;
    uint32_t veto = r->veto | Op8ThermalVeto(t, r->now) | Op8NoBudget | Op8NoBackend;
    if (!Op8ResolveDemand(r->demand, &plan))
        veto |= Op8Incomplete;
    if (r->version != 1 || !r->now)
        veto |= Op8BadFormat;
    if (t->mask != OP8_TSENS_REQUIRED || t->deciC <= -300 || t->deciC >= 1500)
        veto |= Op8SensorLost;
    if (t->deciC >= 750)
        veto |= Op8Hot;
    if (!exclusive)
        veto |= Op8NotExclusive;
    if ((uint32_t)registration != 2 || !(registration >> 32))
        veto |= Op8SchemaMissing;
    return veto;
}
