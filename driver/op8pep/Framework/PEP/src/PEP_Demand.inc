/* 2026-12-13: F0/F1/F2 encoded as
 * 1/2/3 so a missing notification always has a distinct representation. */
static volatile LONG64 g_Op8DemandWord;
static ULONG64 ReadDemandWord(VOID)
{
    return (ULONG64)InterlockedCompareExchange64(&g_Op8DemandWord,0,0);
}
#ifdef OP8_BOARD_OWNER
ULONG64 Op8ResetEpoch(VOID);
#endif
static ULONG64 DemandEpoch(VOID)
{
#ifdef OP8_BOARD_OWNER
    return Op8ResetEpoch();
#else
    return 0;
#endif
}
static BOOLEAN UpdateDemandAt(ULONG index,ULONG mask,ULONG value,BOOLEAN requireLive,ULONG64 epoch)
{
    ULONG64 old=ReadDemandWord();
    for (;;) {
        if(requireLive && !((ULONG)old & (1u<<(28u+index))))
            return FALSE;
        /* 2026-12-14: Acknowledge stale GPU0.C1
         * and MMU1.C0 notifications without publishing a vote. Reset changes
         * the demand word, so each CAS retry must check the original epoch. */
        if(requireLive && (mask & ((3u<<2)|(3u<<26))) &&
           ((epoch&1) || epoch!=DemandEpoch()))return TRUE;
        ULONG bits=((ULONG)old & ~mask) | value;
        ULONG64 next=(((old>>32)+1u)<<32) | bits;
        ULONG64 observed=(ULONG64)InterlockedCompareExchange64(&g_Op8DemandWord,(LONG64)next,(LONG64)old);
        if(observed==old)
            return TRUE;
        old=observed;
    }
}
static BOOLEAN UpdateDemand(ULONG index,ULONG mask,ULONG value,BOOLEAN requireLive)
{
    return UpdateDemandAt(index,mask,value,requireLive,requireLive?DemandEpoch():0);
}
static VOID SetDemandOwner(ULONG index,BOOLEAN live)
{
    if(index>=OP8_OWN_DEVICES)return;
    ULONG bit=1u<<(28u+index);
    ULONG fields=index ? 3u<<Op8Shift(index,0) : 0x00ffffffu;
    (VOID)UpdateDemand(index,bit|fields,live?bit:0,FALSE);
}
static BOOLEAN RecordDemandAt(OP8_OWNED *owner,ULONG component,ULONG idle,ULONG64 epoch)
{
    if(idle>=Op8IdleLimit(owner->Index,component))
        return FALSE;
    ULONG shift=Op8Shift(owner->Index,component);
    return UpdateDemandAt(owner->Index,3u<<shift,(idle+1u)<<shift,TRUE,epoch);
}
static BOOLEAN RecordDemand(OP8_OWNED *owner,ULONG component,ULONG idle)
{
    return RecordDemandAt(owner,component,idle,DemandEpoch());
}
#ifdef OP8_BOARD_OWNER
/* 2026-12-14: A rejected reset can
 * still be followed by an external restart. Odd epochs quarantine both
 * affected clients. Never convert stale F0 values to release requests. */
static volatile LONG64 g_ResetEpoch;
ULONG64 Op8ResetEpoch(VOID)
{
    return (ULONG64)InterlockedCompareExchange64(&g_ResetEpoch,0,0);
}
static VOID InvalidateResetDemand(VOID)
{
    (void)UpdateDemand(0,(3u<<2)|(3u<<26),0,FALSE);
}
VOID Op8ResetReject(VOID)
{
    ULONG64 old=Op8ResetEpoch();
    for(;;){
        ULONG64 next=old>=UINT64_MAX-2?UINT64_MAX:((old+1)|1ULL);
        ULONG64 was=(ULONG64)InterlockedCompareExchange64(&g_ResetEpoch,(LONG64)next,(LONG64)old);
        if(was==old)break;
        old=was;
    }
    InvalidateResetDemand();
}
BOOLEAN Op8ResetResume(ULONG64 epoch)
{
    if(!(epoch&1) || epoch==UINT64_MAX || epoch!=Op8ResetEpoch())return FALSE;
    InvalidateResetDemand();
    return (ULONG64)InterlockedCompareExchange64(&g_ResetEpoch,(LONG64)(epoch+1),(LONG64)epoch)==epoch;
}
#endif
ULONG64 Op8DemandSnapshot(VOID)
{
    return ReadDemandWord();
}
