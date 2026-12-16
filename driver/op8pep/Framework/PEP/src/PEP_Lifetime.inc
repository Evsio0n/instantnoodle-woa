/* 2026-12-12:
 * Opaque PEPHANDLE = generation and slot. The low half of each atomic word
 * holds the live bit and callback count. Closing blocks new references, and
 * the slot cannot be reused until all existing callbacks have returned. */
#define OP8_LIVE 0x80000000u
#define OP8_REFS 0x7fffffffu
static volatile LONG64 g_Lifetime[OP8_OWN_DEVICES];

static PEPHANDLE ReserveOwner(ULONG Index)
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

static VOID PublishOwner(OP8_OWNED *Owner, PEPHANDLE Handle)
{
    ULONG64 generation = (ULONG_PTR)Handle >> 8;
    InterlockedExchange(&Owner->Registered, 1);
    InterlockedExchange64(&g_Lifetime[Owner->Index], (LONG64)((generation << 32) | OP8_LIVE));
}

static OP8_OWNED *Op8Own(PEPHANDLE Handle)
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

static VOID CloseOwner(OP8_OWNED *Owner)
{
    InterlockedAnd64(&g_Lifetime[Owner->Index], ~(LONG64)OP8_LIVE);
    InterlockedExchange(&Owner->Registered, 0);
}

static VOID ReleaseOwner(OP8_OWNED *Owner)
{
    InterlockedDecrement64(&g_Lifetime[Owner->Index]);
}
