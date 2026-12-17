/* 2026-12-14: Version, generation, contract
 * mask, rejected mask, then per-component valid mask and six requested values.
 * Capture without gaps or mixing registration generations. No hardware read. */
VOID Op8ReadDisplayDemand(ULONG64 *out)
{
    const ULONG length=(4+12*7)*sizeof(ULONG64);
    RtlZeroMemory(out,length);
    ULONG64 lifetime=(ULONG64)InterlockedCompareExchange64(&g_Lifetime[0],0,0);
    PEPHANDLE handle=(PEPHANDLE)(ULONG_PTR)(((lifetime>>32)<<8)|1);
    OP8_OWNED *owner=Op8Own(handle);
    if(!owner)return;
    for(ULONG i=0;i<12;i++){
        if(i==1)continue;
        ULONG64 record=(ULONG64)InterlockedCompareExchange64(&g_DisplayRequest[i],0,0);
        if(record&0x80u){out[3]|=1u<<i;continue;}
        if(!(record&0x40u))continue;
        out[2]|=1u<<i;
        DisplayPerf row={0};
        row.valid=(unsigned)(record&63);
        ULONG64 *dest=out+4+7*i;
        for(unsigned j=0;j<6;j++){
            if(!(row.valid&(1u<<j)))continue;
            row.index[j]=(unsigned)((record>>(8u+8u*j))&255u);
            uint64_t value=0;
            if(!Op8DisplayValue(&row,i,j,&value))goto finish;
            dest[j+1]=value;
        }
        dest[0]=row.valid;
    }
    if(InterlockedCompareExchange(&owner->Registered,0,0)==1){
        out[1]=lifetime>>32;
        out[0]=1;
    }
finish:
    if(!out[0])RtlZeroMemory(out,length);
    ReleaseOwner(owner);
}
