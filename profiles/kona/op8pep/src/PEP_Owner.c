/* SPDX-License-Identifier: MIT */
/*
 * Owned devices.
 *
 * A PEPHANDLE is a generation and a slot number, not a pointer. g_Lifetime holds one word per slot: generation in the
 * high half; live bit and number of references in the low half. Running callbacks, queued idle jobs and the status
 * reader hold references. Closing a device clears the live bit, so no new reference can be taken; the slot is reused
 * only after the last one is gone.
 *
 * The second part keeps the idle state of every component in one 64-bit word (layout in Op8Demand.h), so a reader
 * always gets a consistent picture of all three devices.
 */
#include "op8pep.h"
#include "Op8Island.h"

OP8_OWNED g_Op8Own[OP8_OWN_DEVICES];
#define OP8_LIVE 0x80000000u
#define OP8_REFS 0x7fffffffu
volatile LONG64 g_Lifetime[OP8_OWN_DEVICES];

/* Starts a new generation, or returns NULL while the slot is still in use. */
PEPHANDLE ReserveOwner(ULONG Index)
{
    volatile LONG64 *word = &g_Lifetime[Index];
    ULONG64 old = InterlockedCompareExchange64(word, 0, 0);
    ULONG64 generation = (old >> 32) + 1;
    ULONG64 staging = (generation << 32) | 1;
    if ((ULONG)old != 0 || generation > 0xffffffffULL ||
        (ULONG64)InterlockedCompareExchange64(word, (LONG64)staging, (LONG64)old) != old)
        return NULL;
    return (PEPHANDLE)(ULONG_PTR)((generation << 8) | (Index + 1));
}

VOID PublishOwner(OP8_OWNED *Owner, PEPHANDLE Handle)
{
    ULONG64 generation = (ULONG_PTR)Handle >> 8;
    InterlockedExchange(&Owner->Registered, 1);
    InterlockedExchange64(&g_Lifetime[Owner->Index], (LONG64)((generation << 32) | OP8_LIVE));
}

/* Takes a reference. NULL for a handle that is not ours or belongs to an earlier registration. */
OP8_OWNED *Op8Own(PEPHANDLE Handle)
{
    ULONG index = (ULONG)((ULONG_PTR)Handle & 0xff) - 1;
    ULONG64 generation = (ULONG_PTR)Handle >> 8;
    ULONG64 old;
    if (index >= OP8_OWN_DEVICES || !generation)
        return NULL;
    old = InterlockedCompareExchange64(&g_Lifetime[index], 0, 0);
    while ((old >> 32) == generation && (old & OP8_LIVE) && (old & OP8_REFS) != OP8_REFS) {
        ULONG64 observed = InterlockedCompareExchange64(&g_Lifetime[index], (LONG64)(old + 1), (LONG64)old);
        if (observed == old)
            return &g_Op8Own[index];
        old = observed;
    }
    return NULL;
}

VOID CloseOwner(OP8_OWNED *Owner)
{
    InterlockedAnd64(&g_Lifetime[Owner->Index], ~(LONG64)OP8_LIVE);
    InterlockedExchange(&Owner->Registered, 0);
}

VOID ReleaseOwner(OP8_OWNED *Owner)
{
    InterlockedDecrement64(&g_Lifetime[Owner->Index]);
}

static volatile LONG64 g_Op8DemandWord;

static ULONG64 ReadDemandWord(VOID)
{
    return (ULONG64)InterlockedCompareExchange64(&g_Op8DemandWord, 0, 0);
}

/* The high half counts updates. requireLive refuses the change when the device is not registered. */
static BOOLEAN UpdateDemand(ULONG index, ULONG mask, ULONG value, BOOLEAN requireLive)
{
    ULONG64 old = ReadDemandWord();
    for (;;) {
        if (requireLive && !((ULONG)old & (1u << (28u + index))))
            return FALSE;
        ULONG bits = ((ULONG)old & ~mask) | value;
        ULONG64 next = (((old >> 32) + 1u) << 32) | bits;
        ULONG64 observed = (ULONG64)InterlockedCompareExchange64(&g_Op8DemandWord, (LONG64)next, (LONG64)old);
        if (observed == old)
            return TRUE;
        old = observed;
    }
}

VOID SetDemandOwner(ULONG index, BOOLEAN live)
{
    if (index >= OP8_OWN_DEVICES)
        return;
    ULONG bit = 1u << (28u + index);
    ULONG fields = index ? 3u << Op8Shift(index, 0) : 0x00ffffffu;
    (void)UpdateDemand(index, bit | fields, live ? bit : 0, FALSE);
    Op8IslandChanged();
}

BOOLEAN RecordDemand(OP8_OWNED *owner, ULONG component, ULONG idle)
{
    if (idle >= Op8IdleLimit(owner->Index, component))
        return FALSE;
    ULONG shift = Op8Shift(owner->Index, component);
    return UpdateDemand(owner->Index, 3u << shift, (idle + 1u) << shift, TRUE);
}

ULONG64 Op8DemandSnapshot(VOID)
{
    return ReadDemandWord();
}
