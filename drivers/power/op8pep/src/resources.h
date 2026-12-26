/* SPDX-License-Identifier: MIT */
/*
 * The shared resources GRAPHICS and the two SMMUs depend on, and how many of them need each one. Used for the reports
 * only. The one resource op8pep may switch on itself is the GMU clock (gpu/gmu_prepare.c).
 */
#pragma once
#include <stdint.h>

#define OP8_GMU_F0_HZ 200000000u
enum Op8Resource {
    MmuTcu,
    GpuSmmuDomain,
    GpuSmmuClock,
    CxDomain,
    GpuCxo,
    DdrAxi,
    GmuClock,
    GfxMemnoc,
    GmuRate,
    GpuCfgAhb,
    GpuSnocDvm,
    GpuCcAhb,
    Op8ResourceCount
};

enum { Op8Graphics = 1, Op8AppsMmu = 2, Op8GpuMmu = 4 };

/* Clients per resource, dependencies included. */
typedef struct {
    uint32_t refs[Op8ResourceCount];
} Op8Plan;

/* Clients per resource as the registry record counts them: the first nine resources only, GRAPHICS also counted for the
 * SMMUs. */
typedef struct {
    uint32_t refs[9];
} Op8RequestsV1;

static inline Op8RequestsV1 Op8DirectRequests(uint32_t clients)
{
    Op8RequestsV1 plan = { { 0 } };
    unsigned gpu = clients & Op8Graphics;
    plan.refs[MmuTcu] = gpu + !!(clients & Op8AppsMmu);
    plan.refs[GpuSmmuDomain] = plan.refs[GpuSmmuClock] = gpu + !!(clients & Op8GpuMmu);
    for (unsigned i = CxDomain; i <= GmuRate; i++)
        plan.refs[i] = gpu;
    return plan;
}

/* Which clients need a resource (bit mask). direct = the client's own ACPI table names it. protect = it must also be on
 * because another resource depends on it: the GPU SMMU sits behind the GPU CX domain and three bus clocks (Linux
 * kgsl_smmu). */
typedef struct {
    uint32_t direct[Op8ResourceCount], protect[Op8ResourceCount];
} Op8VoteSources;

static inline Op8VoteSources Op8SourcesFor(uint32_t clients)
{
    Op8VoteSources x = { { 0 }, { 0 } };
    uint32_t gpu = clients & Op8Graphics, mmu = clients & Op8GpuMmu;
    x.direct[MmuTcu] = clients & Op8AppsMmu;
    x.direct[GpuSmmuDomain] = x.direct[GpuSmmuClock] = mmu;
    for (unsigned i = CxDomain; i <= GmuRate; i++)
        x.direct[i] = gpu;
    x.protect[MmuTcu] = x.protect[GpuSmmuDomain] = x.protect[GpuSmmuClock] = gpu;
    x.protect[CxDomain] = x.protect[GfxMemnoc] = mmu;
    x.protect[GpuCfgAhb] = x.protect[GpuSnocDvm] = x.protect[GpuCcAhb] = gpu | mmu;
    return x;
}

static inline Op8Plan Op8MakePlan(uint32_t clients)
{
    Op8VoteSources x = Op8SourcesFor(clients);
    Op8Plan p = { { 0 } };
    for (unsigned i = 0; i < Op8ResourceCount; i++) {
        uint32_t bits = x.direct[i] | x.protect[i];
        p.refs[i] = (bits & 1u) + ((bits >> 1) & 1u) + ((bits >> 2) & 1u);
    }
    return p;
}

/* True when every resource in the plan also has the ones it depends on. */
static inline int Op8DependenciesValid(const Op8Plan *p)
{
    const uint32_t *v = p->refs;
    if (v[CxDomain] && !v[GpuCfgAhb])
        return 0;
    if ((v[GfxMemnoc] || v[GpuSnocDvm] || v[GpuCcAhb] || v[GpuCxo] || v[DdrAxi] || v[GmuClock] || v[GpuSmmuDomain]) &&
        !v[CxDomain])
        return 0;
    if (v[GpuSmmuClock] && (!v[GpuSmmuDomain] || !v[GfxMemnoc] || !v[GpuSnocDvm] || !v[GpuCcAhb]))
        return 0;
    if (v[GmuRate] && (!v[GmuClock] || !v[GpuCxo] || !v[DdrAxi] || !v[GpuSmmuClock] || !v[MmuTcu]))
        return 0;
    return 1;
}
