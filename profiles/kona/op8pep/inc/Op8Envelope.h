/* SPDX-License-Identifier: MIT
 *  Only the board arbiter can certify these
 * limits. A valid sample does not by itself confer ownership or enable writes.
 */
#pragma once
typedef struct {
    ULONG64 generation, issued, expires, reservation;
    ULONG covered, pinned, active, tripped;
    ULONG railMax, maxMdpHz, maxRotHz, maxVideoHz;
    ULONG64 maxDdr, maxCache, maxDisplay, maxPeak;
} OP8_ENVELOPE;
/* Bit n refers to the n-th resource in Op8Island.h. Provider guarantees
 * overlap costs until finish, not merely a reading of instantaneous consumption. */
static inline BOOLEAN FitsEnvelope(const OP8_ENVELOPE *e,const OP8_ISLAND_PLAN *p,ULONG64 gen)
{
    ULONG64 now=KeQueryInterruptTime();
    if (!e->reservation || e->generation!=gen || !e->issued || e->issued>now ||
        e->expires<=now || e->tripped || !e->pinned || !e->active) return FALSE;
    for (ULONG i=0;i<IslandCount;i++)
        if (p->value[i] && !(e->covered&(1u<<i))) return FALSE;
    return p->value[IslandMmcx]<=e->railMax && p->value[IslandMdpHz]<=e->maxMdpHz &&
        p->value[IslandRotHz]<=e->maxRotHz && p->value[IslandVideoHz]<=e->maxVideoHz &&
        p->value[IslandVideoDdr]<=e->maxDdr && p->value[IslandVideoCache]<=e->maxCache &&
        p->value[IslandDisplayBus]<=e->maxDisplay && p->value[IslandDisplayPeak]<=e->maxPeak;
}
