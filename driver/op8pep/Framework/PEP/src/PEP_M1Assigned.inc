/* 2026-12-14: Independent readback at
 * pin entry and after a reference change. Never infer an owner from a
 * register value. One PnP lifetime, no fallback address and no stores.
 * Called under PlatformPin rundown, closed only after Op8PlatformStop. */
static volatile LONG m1Assigned;
enum { M1Preparing=2 };
#if defined(OP8_MMU_GCC) || defined(OP8_DESKTOP_GCC)
static const ULONG mmuWords[2]={0x0017d02c,0x0017d03c};
#endif
#if defined(OP8_FABRIC_CLOCKS) || defined(OP8_DESKTOP_GCC)
/* 2026-12-14: PEP0 resources 12..19.
 * D ClockDxe, daily qcpep8250, SM8250 GCC and GPUCC. Last word is the
 * CX GDSCR guard, never an endpoint and never a clock request. */
#ifndef OP8_DESKTOP_GCC
static const unsigned fabricIds[7]={GpuCfgAhb,GfxMemnoc,GpuSnocDvm,DdrAxi,GpuCcAhb,GpuCxo,GmuClock};
#endif
static const ULONG fabricWords[8]={0x171004,0x17100c,0x171018,0x171154,0x3d91078,0x3d9109c,0x3d91098,0x3d9106c};
#endif
/* 2026-12-14: Describe raw and
 * translated resource attributes without exporting pointers or identities.
 * Observation only. Counters do not grant access or prove a vote. */
static volatile LONG m1Info[10];
static void M1Describe(WDFCMRESLIST list,unsigned offset)
{
    if(!list)return;
    ULONG n=WdfCmResourceListGetCount(list);
    InterlockedExchange(m1Info+offset,(LONG)n);
    if(n>256)return;
    for(ULONG i=0;i<n;i++){
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d=WdfCmResourceListGetDescriptor(list,i);
        if(!d || d->Type!=CmResourceTypeMemory)continue;
#if defined(OP8_FABRIC_CLOCKS) || defined(OP8_DESKTOP_GCC)
        if(i!=10)continue;
#endif
        InterlockedExchange(m1Info+offset+1,(LONG)(i+1));
        InterlockedExchange(m1Info+offset+2,d->Flags);
        InterlockedExchange(m1Info+offset+3,d->ShareDisposition);
        InterlockedExchange(m1Info+offset+4,(d->u.Memory.Start.QuadPart==M1Address?1:0) |
            (d->u.Memory.Length==sizeof(ULONG)?2:0));
    }
}
void Op8M1AssignedReport(ULONG *out)
{
    out[0]=1;
    out[1]=(ULONG)BclAtomic(&m1Assigned);
    if(out[1]==M1Preparing){
        for(unsigned i=1;i<12;i++)out[i]=0;
        return;
    }
    for(unsigned i=0;i<10;i++)out[2+i]=(ULONG)BclAtomic(&m1Info[i]);
    if(out[1]!=(ULONG)BclAtomic(&m1Assigned))out[1]=0;
}
static int M1Range(WDFCMRESLIST list)
{
    if(!list)return -1;
    ULONG n=WdfCmResourceListGetCount(list);
    if(!n || n>256)return -1;
#if defined(OP8_MMU_GCC) || defined(OP8_DESKTOP_GCC)
    if(n!=17)return -1;
#elif defined(OP8_FABRIC_CLOCKS)
    /* 2026-12-14: Supersedes the
     * proposed 12..19 PnP layout. Only 12..15 belong to PEP0. */
    if(n!=15)return -1;
#elif defined(OP8_M1_LOCAL)
    if(n!=11)return -1;
#endif
    int found=-1;
    for(ULONG i=0;i<n;i++){
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d=WdfCmResourceListGetDescriptor(list,i);
        if(!d)return -1;
#if defined(OP8_FABRIC_CLOCKS) || defined(OP8_DESKTOP_GCC)
#if defined(OP8_MMU_GCC) || defined(OP8_DESKTOP_GCC)
        if(i>=15){
            if(d->Type!=CmResourceTypeMemory || d->Flags!=CM_RESOURCE_MEMORY_READ_ONLY ||
               d->ShareDisposition!=CmResourceShareDeviceExclusive ||
               d->u.Memory.Length!=sizeof(ULONG) ||
               d->u.Memory.Start.QuadPart!=mmuWords[i-15])return -1;
            continue;
        }
#endif
        if(i>=11){
            if(d->Type!=CmResourceTypeMemory || d->Flags!=CM_RESOURCE_MEMORY_READ_ONLY ||
               d->ShareDisposition!=CmResourceShareDeviceExclusive ||
               d->u.Memory.Length!=sizeof(ULONG) ||
               d->u.Memory.Start.QuadPart!=fabricWords[i-11])return -1;
            continue;
        }
#endif
        if(d->Type==CmResourceTypeInterrupt)continue;
        if(d->Type!=CmResourceTypeMemory || found>=0 ||
           d->u.Memory.Start.QuadPart!=M1Address || d->u.Memory.Length!=sizeof(ULONG) ||
           d->Flags!=CM_RESOURCE_MEMORY_READ_ONLY ||
           d->ShareDisposition!=CmResourceShareDeviceExclusive)return -1;
#if defined(OP8_M1_LOCAL) || defined(OP8_DESKTOP_GCC)
        if(i!=10)return -1;
#endif
        found=(int)i;
    }
    return found;
}
/* 2026-12-14:
 * Cache translated PnP words, never borrowed WDF descriptors. Board constants
 * select allowed resources only. Publication is one-shot under M1Preparing.
 * A GPU0 window cannot be obtained here, even if its address is known. */
static struct { ULONG count; PHYSICAL_ADDRESS word[7]; } m1Grant;
static int M1CaptureWords(WDFCMRESLIST tr,int first)
{
    ULONG allowed[]={M1Address
#if defined(OP8_FABRIC_CLOCKS) || defined(OP8_DESKTOP_GCC)
       ,fabricWords[0],fabricWords[1],fabricWords[2],fabricWords[3]
#endif
#if defined(OP8_MMU_GCC) || defined(OP8_DESKTOP_GCC)
       ,mmuWords[0],mmuWords[1]
#endif
    };
    ULONG count=(ULONG)(sizeof(allowed)/sizeof(allowed[0]));
    if(first<0 || !tr || (ULONG)first+count>WdfCmResourceListGetCount(tr))return 0;
    for(ULONG j=0;j<count;j++){
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r=WdfCmResourceListGetDescriptor(tr,(ULONG)first+j);
        if(!r || r->Type!=CmResourceTypeMemory || r->Flags!=CM_RESOURCE_MEMORY_READ_ONLY ||
           r->ShareDisposition!=CmResourceShareDeviceExclusive ||
           r->u.Memory.Length!=sizeof(ULONG) || r->u.Memory.Start.QuadPart!=allowed[j])return 0;
        m1Grant.word[j].QuadPart=r->u.Memory.Start.QuadPart;
    }
    m1Grant.count=count;
    return 1;
}
#ifndef OP8_DESKTOP_GCC
static PULONG M1MapGranted(ULONG selector)
{
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL || BclAtomic(&m1Assigned)!=1 ||
       !m1Grant.count || m1Grant.count>7)return NULL;
    for(ULONG i=0;i<m1Grant.count;i++){
        PHYSICAL_ADDRESS addr=m1Grant.word[i];
        if(addr.QuadPart!=selector)continue;
        PULONG mapped=MmMapIoSpaceEx(addr,sizeof(ULONG),PAGE_READONLY|PAGE_NOCACHE);
        if(mapped && BclAtomic(&m1Assigned)!=1){
            MmUnmapIoSpace(mapped,sizeof(ULONG));
            return NULL;
        }
        return mapped;
    }
    return NULL;
}
#endif
static void M1PrepareAssigned(WDFCMRESLIST raw,WDFCMRESLIST translated)
{
    /* 2026-12-14: Reserve the single writer
     * before inspecting either list. A duplicate revokes the assignment
     * without replacing its descriptors. Stop must win over publication. */
    if(InterlockedCompareExchange(&m1Assigned,M1Preparing,0)!=0){
        InterlockedExchange(&m1Assigned,-1);
        return;
    }
    int i=-1;
    if(KeGetCurrentIrql()==PASSIVE_LEVEL){
        M1Describe(raw,0);M1Describe(translated,5);
    }
    if(KeGetCurrentIrql()==PASSIVE_LEVEL && raw && translated &&
       WdfCmResourceListGetCount(raw)==WdfCmResourceListGetCount(translated)){
        i=M1Range(raw);
        if(i!=M1Range(translated))i=-1;
#if defined(OP8_M1_LOCAL) || defined(OP8_DESKTOP_GCC)
        /* 2026-12-14: Only the board IRQ
         * order qualifies. Translated vectors are Windows assignments. */
        static const ULONG irq[]={538,540,539,541,37,161,421,64,65,613};
        for(unsigned j=0;i>=0 && j<10;j++){
            PCM_PARTIAL_RESOURCE_DESCRIPTOR d=WdfCmResourceListGetDescriptor(raw,j);
            if(!d || d->Type!=CmResourceTypeInterrupt || d->u.Interrupt.Vector!=irq[j])i=-1;
        }
#endif
    }
    if(i>=0 && !M1CaptureWords(translated,i))i=-1;
    (void)InterlockedCompareExchange(&m1Assigned,i>=0?1:-1,M1Preparing);
}
#ifndef OP8_DESKTOP_GCC
#if defined(OP8_M1_LOCAL) || defined(OP8_DESKTOP_GCC)
static PULONG LocalPinnedWord(void);
#endif
static int M1AssignedRead(const Op8PlatformRequest *r,uint32_t expected)
{
    if(BclAtomic(&m1Assigned)!=1 || !M1Permitted(r) || !PlatformEdge())return 0;
#if defined(OP8_M1_LOCAL) || defined(OP8_DESKTOP_GCC)
    PULONG reg=LocalPinnedWord();
#else
    PULONG reg=M1MapGranted(M1Address);
#endif
    if(!reg)return 0;
    int ok=0;
    if(BclAtomic(&m1Assigned)==1 && M1Permitted(r) && PlatformEdge()){
        ULONG word=READ_REGISTER_ULONG(reg);
        ok=Op8M1Compare(word)==Op8M1Running && !((word^expected)&0xf0000001u);
    }
#ifndef OP8_M1_LOCAL
    MmUnmapIoSpace(reg,sizeof(ULONG));
#endif
    return ok && BclAtomic(&m1Assigned)==1 && M1Permitted(r) && PlatformEdge();
}

#endif
