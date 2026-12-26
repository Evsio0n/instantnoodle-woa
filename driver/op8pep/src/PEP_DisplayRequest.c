/* SPDX-License-Identifier: MIT */
/*
 * What qcdx asks for on GPU0's display components (all except GRAPHICS): checked against the schema in
 * PEP_DisplaySchema.c and recorded. Nothing is applied; Status_DisplayDemandV1 shows the requests. Registration and
 * requests of a component are serialized by the lock in PEP_Perf.c.
 */
#include "op8pep.h"
#include "PEP_Owner.h"
#include "PEP_DisplayRequest.h"

DisplayBridge g_DisplaySlot[12];

/* One word per component so the status can be read without that lock: bits 0-5 valid sets, bit 6 registered, bit 7
 * rejected, then one byte per set with the state index. */
volatile LONG64 g_DisplayRequest[12];
VOID DisplayPublish(ULONG c)
{
    DisplayPerf *p = &g_DisplaySlot[c].perf;
    ULONG64 word = 0x40u | p->valid;
    for (unsigned i = 0; i < 6; i++) {
        if (!(p->valid & (1u << i)))
            continue;
        if (p->index[i] > 255) {
            word = 0x80u;
            break;
        }
        word |= ((ULONG64)p->index[i]) << (8u + 8u * i);
    }
    InterlockedExchange64(&g_DisplayRequest[c], (LONG64)word);
}

static int OwnsGpu(DisplayBridge *b, OP8_OWNED *o, PEPHANDLE h)
{
    return o && h && h == b->handle && ((ULONG_PTR)h & 255) == 1 && ((ULONG_PTR)h >> 8) && o->Index == 0 &&
           o->Magic == OP8_OWN_MAGIC && o->Components == 12 && InterlockedCompareExchange(&o->Registered, 0, 0) == 1;
}

/* Names and units must match the schema, and so must the values of every set that has a unit. */
BOOLEAN Op8DisplayRegister(DisplayBridge *b, OP8_OWNED *o, const PEP_REGISTER_COMPONENT_PERF_STATES *r)
{
    if (!b || !r || !OwnsGpu(b, o, r->DeviceHandle))
        return FALSE;
    unsigned c = r->Component;
    const DisplayComponent *d = Op8DisplaySchema(c);
    if (!d)
        return FALSE;
    b->registered = FALSE;
    b->perf.valid = 0;
    const PEP_COMPONENT_PERF_INFO *info = r->PerfStateInfo;
    if (!info || info->SetCount != d->sets)
        return FALSE;
    for (unsigned j = 0; j < d->sets; j++) {
        const PEP_COMPONENT_PERF_SET *x = &info->PerfStateSets[j];
        const DisplaySet *s = &d->set[j];
        size_t n = strlen(s->name);
        if (!x->Name.Buffer || x->Name.Length != n * sizeof(WCHAR) || x->Name.MaximumLength < x->Name.Length ||
            x->Type != PepPerfStateTypeDiscrete || x->Unit != s->unit || !x->Discrete.States ||
            x->Discrete.Count != s->count)
            return FALSE;
        for (size_t k = 0; k < n; k++)
            if (x->Name.Buffer[k] != (WCHAR)s->name[k])
                return FALSE;
        if (s->unit)
            for (unsigned k = 0; k < s->count; k++)
                if (x->Discrete.States[k].Value != s->value[k])
                    return FALSE;
    }
    b->registered = TRUE;
    return TRUE;
}

BOOLEAN Op8DisplayRequest(DisplayBridge *b, OP8_OWNED *o, const PEP_REQUEST_COMPONENT_PERF_STATE *r)
{
    DisplayChange batch[6];
    if (!b || !r || !OwnsGpu(b, o, r->DeviceHandle) || r->Component >= 12 || !b->registered || !r->PerfRequests ||
        !r->PerfRequestsCount || r->PerfRequestsCount > 6)
        return FALSE;
    for (unsigned k = 0; k < r->PerfRequestsCount; k++) {
        batch[k].set = r->PerfRequests[k].Set;
        batch[k].index = r->PerfRequests[k].StateIndex;
    }
    return (BOOLEAN)Op8DisplayCapture(&b->perf, r->Component, batch, r->PerfRequestsCount);
}

/* out: version, registration generation, components recorded, components rejected, then per component the valid mask
 * and six values. All zero when GPU0 is not registered or changed meanwhile. */
VOID Op8ReadDisplayDemand(ULONG64 *out)
{
    const ULONG length = (4 + 12 * 7) * sizeof(ULONG64);
    RtlZeroMemory(out, length);
    ULONG64 lifetime = (ULONG64)InterlockedCompareExchange64(&g_Lifetime[0], 0, 0);
    PEPHANDLE handle = (PEPHANDLE)(ULONG_PTR)(((lifetime >> 32) << 8) | 1);
    OP8_OWNED *owner = Op8Own(handle);
    if (!owner)
        return;
    for (ULONG i = 0; i < 12; i++) {
        if (i == 1)
            continue;
        ULONG64 record = (ULONG64)InterlockedCompareExchange64(&g_DisplayRequest[i], 0, 0);
        if (record & 0x80u) {
            out[3] |= 1u << i;
            continue;
        }
        if (!(record & 0x40u))
            continue;
        out[2] |= 1u << i;
        DisplayPerf row = { 0 };
        row.valid = (unsigned)(record & 63);
        ULONG64 *dest = out + 4 + 7 * i;
        for (unsigned j = 0; j < 6; j++) {
            if (!(row.valid & (1u << j)))
                continue;
            row.index[j] = (unsigned)((record >> (8u + 8u * j)) & 255u);
            uint64_t value = 0;
            if (!Op8DisplayValue(&row, i, j, &value))
                goto finish;
            dest[j + 1] = value;
        }
        dest[0] = row.valid;
    }
    if (InterlockedCompareExchange(&owner->Registered, 0, 0) == 1) {
        out[1] = lifetime >> 32;
        out[0] = 1;
    }
finish:
    if (!out[0])
        RtlZeroMemory(out, length);
    ReleaseOwner(owner);
}
