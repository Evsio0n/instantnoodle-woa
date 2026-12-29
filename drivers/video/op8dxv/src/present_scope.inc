/* SPDX-License-Identifier: MIT
 *  Only the ordinary DXGI present entry points
 * name all source handles and the optional destination. A missing
 * destination is a legal kernel-selected target. Match entire resources
 * (including all subresources), never infer resource identity from PTS.
 * Blits, shared resolves, MPO, Flush, QueryEnd and command-list barriers
 * remain on their original paths. WDK 26100 dxgiddi.h, D3D10 DDI handles.
 */
#define OP8_PRESENT_LIMIT 16u
static int Op8PresentDependencies(UINT slot, const void *arg, UINT_PTR list[OP8_PRESENT_LIMIT+1])
{
    UINT count;
    UINT_PTR dst;
    if (!arg)return 0;
    if (slot==0) {
        const DXGI_DDI_ARG_PRESENT *p=arg;
        if (p->Flags.Value & ~0x7fu)return 0;
        list[0]=p->hSurfaceToPresent;
        count=1;
        dst=p->hDstResource;
    } else if (slot==16) {
        const DXGI1_6_1_DDI_ARG_PRESENT *p=arg;
        count=p->SurfacesToPresent;
        if (!count || count>OP8_PRESENT_LIMIT || !p->phSurfacesToPresent ||
            (p->Flags.Value & ~0x7fu))return 0;
        for (UINT i=0;i<count;i++)list[i]=p->phSurfacesToPresent[i].hSurface;
        dst=p->hDstResource;
    } else return 0;
    if (dst)list[count++]=dst;
    for (UINT i=0;i<count;i++)
        if (!list[i] || list[i]==(UINT_PTR)Q_ANY || list[i]==~(UINT_PTR)0)return 0;
    return (int)count;
}
static void Op8CollectAtDxgi(DEV *d, D3D10DDI_HDEVICE h, UINT slot, const void *arg)
{
    if(!d->Decs && !d->Lates)return;
    UINT_PTR list[OP8_PRESENT_LIMIT+1];
    int n=0;
    if ((slot==0 || slot==16) && d->Dev[DFlush] && d->Dev[DQueryEnd] && HooksIntact(d)) {
        /* Timeline is registered only by Chrome's 4K VP9 decoder. Never
         * keep a DEC pointer or hold the device lock across a wait. */
        AcquireSRWLockShared(&d->Lock);
        DEC *c=d->Decs;
        /* Match the client directly even when
         * ETW is absent or registration failed. Retain all resource checks. */
        BOOL known=!d->Lates && c && !c->Next && c->ChromeUhd && c->Open &&
            c->Q.Threaded && !c->Failed && c->BatchAble &&
            op8_pipe_size(c->Codec==CVp9,c->W,c->H);
        ReleaseSRWLockShared(&d->Lock);
        if (known)n=Op8PresentDependencies(slot,arg,list);
    }
    if(!n){
        CollectBeforeUse(d,h,NULL,WPresent);
        return;
    }
    for(int i=0;i<n;i++){
        int j=0;
        while(j<i && list[j]!=list[i])++j;
        if(j==i)CollectBeforeUse(d,h,(void*)list[i],WPresent);
    }
}
