/* 2026-12-13: A registration belongs to one prepared
 * device lifetime. The observer never votes clocks or domains. Low word 0 closed,
 * 1 accepting, 2 validated, 3 rejected until a fresh prepare. */
static volatile LONG64 g_SmmcGate;
ULONG64 Op8SmmcState(VOID)
{
    return (ULONG64)InterlockedCompareExchange64(&g_SmmcGate,0,0);
}
BOOLEAN Op8SmmcBegin(VOID)
{
    ULONG64 token=Op8SmmcState();
    /* 2026-12-13: V1 callback has no context.
     * Refuse same-boot reuse after stop: an old function pointer cannot
     * distinguish a new generation. A fresh plugin load is required. */
    if (token != 0) return FALSE;
    ULONG64 next=token+0x100000001ULL;
    return (ULONG64)InterlockedCompareExchange64(&g_SmmcGate,(LONG64)next,(LONG64)token)==token;
}
VOID Op8SmmcEnd(VOID)
{
    InterlockedAnd64(&g_SmmcGate,(LONG64)0xffffffff00000000ULL);
}
static BOOLEAN SmmcAccepting(ULONG64 token)
{
    return (token>>32)!=0 && ((ULONG)token==1 || (ULONG)token==2);
}
static BOOLEAN SmmcCommit(ULONG64 token,BOOLEAN valid)
{
    ULONG64 current=token;
    while (SmmcAccepting(current) && (current>>32)==(token>>32)) {
        ULONG64 next=(current&0xffffffff00000000ULL)|(valid?2u:3u);
        ULONG64 old=(ULONG64)InterlockedCompareExchange64(&g_SmmcGate,(LONG64)next,(LONG64)current);
        if (old==current) return TRUE;
        current=old;
    }
    return FALSE;
}
