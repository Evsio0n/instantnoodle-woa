/* SPDX-License-Identifier: MIT
 *  Observe the two UFS context banks across
 * a real qcsmmu power IRP. Only the nonsecure S1/S2-bypass view sampled
 * in the board's EL2 KD captures is eligible. No IOMMU writes or page
 * table walks. TTBR values are private equality checks, never exported.
 * All functions in this file run at PASSIVE under smLock.
 */
typedef struct {
    ULONG slot,match,target,cbar,cba2r;
    ULONG sctlr,actlr,tcr2,tcr,mair0,mair1;
    ULONG64 ttbr0,ttbr1;
} UFS_CONTEXT;
enum { UcOk,UcResource,UcIdentity,UcUnpaired,UcFormat,UcDomain,
       UcMap,UcInvalid,UcChanging,UcFault,UcChanged,UcDetached };
enum { UcNeedMmu=1,UcNeedDisk=2 };
static struct {
    ULONG64 ticket,owner,diskTicket;
    PDEVICE_OBJECT pdo;
    volatile ULONG *page[2];
    ULONG banks[2],pending,reason,arms,verified,diskReturns,mmuReturns,skipped,lost;
    BOOLEAN online,prepared;
    UFS_CONTEXT saved[2];
} storageCb;

static ULONG64 CurrentDiskTicket(VOID);
static BOOLEAN UfsPaired(VOID)
{
    return storageCb.ticket && storageCb.pdo && storageCb.pdo==routes.pdo &&
        routes.page && routes.owner && routes.owner==tcu.owner &&
        routes.owner==sm.ticket[GateApps] && routes.bytes==0x100000 &&
        routes.length==2*PAGE_SIZE;
}
static VOID UfsClearView(VOID)
{
    for (ULONG i=2;i;i--) {
        if (storageCb.page[i-1]) MmUnmapIoSpace((PVOID)storageCb.page[i-1],PAGE_SIZE);
        storageCb.page[i-1]=NULL;storageCb.banks[i-1]=0;
    }
    RtlSecureZeroMemory(storageCb.saved,sizeof(storageCb.saved));
    storageCb.owner=storageCb.diskTicket=0;storageCb.prepared=FALSE;
}
static VOID UfsLost(ULONG reason)
{
    storageCb.reason=reason;storageCb.lost++;
    sm.reason=18;sm.fault=TRUE;
}
static VOID UfsRevoke(VOID)
{
    if (storageCb.pending) UfsLost(UcDetached);
    storageCb.pending=0;
    UfsClearView();
}
/* Resolve the two exact SIDs again instead of trusting their old slots.
 * All address arithmetic derives from this PDO's translated descriptor.
 * The register layout and bank count must agree with the EL2 aperture. */
static ULONG UfsLayout(const APP_ROUTES *a)
{
    if (!UfsPaired() || !Op8TcuBusHeld() || !TcuOn() || !GlobalQuiet()) return UcResource;
    if (a->id0!=0x7c017e96u || a->id1!=0x6000005fu || (a->scr&9u) ||
        !(a->scr&(1u<<10)) || (a->matched&3u)!=3u) return UcIdentity;
    if ((a->stream[0].s2cr&255u)==(a->stream[1].s2cr&255u)) return UcUnpaired;
    for (ULONG j=0;j<2;j++) {
        ULONG b=a->stream[j].s2cr&255u;
        if (b>=64 || b>=(a->id1&255u) || a->stream[j].slot>=(a->id0&255u) ||
            a->stream[j].smr!=(0x80000000u|appSid[j]) || a->stream[j].s2cr!=b)
            return UcFormat;
        for (ULONG k=2;k<RTL_NUMBER_OF(appSid);k++)
            if ((a->matched&(1u<<k)) && (a->stream[k].s2cr&0x300ffu)==b) return UcUnpaired;
        if (Global(0x1000+4*b)!=0x1f000u || Global(0x1800+4*b)!=1u) return UcDomain;
    }
    return UcOk;
}
static BOOLEAN UfsBindBanks(const APP_ROUTES *a)
{
    ULONG shift=(a->id1&(1u<<31))?16u:12u;
    ULONG start=(2u<<((a->id1>>28)&7u))<<shift;
    if (shift!=12 || start!=routes.bytes/2u || PAGE_SIZE!=(1u<<shift)) return FALSE;
    for (ULONG j=0;j<2;j++) {
        ULONG b=a->stream[j].s2cr&255u;
        ULONG offset=start+(b<<shift);
        if (offset>routes.bytes-PAGE_SIZE) return FALSE;
        PHYSICAL_ADDRESS pa=routes.base;
        pa.QuadPart+=offset;
        storageCb.page[j]=MmMapIoSpaceEx(pa,PAGE_SIZE,PAGE_READONLY|PAGE_NOCACHE);
        if (!storageCb.page[j]) return FALSE;
        storageCb.banks[j]=b;
    }
    storageCb.owner=routes.owner;
    return TRUE;
}
static ULONG UfsBankWord(volatile ULONG *page,ULONG offset)
{
    return READ_REGISTER_ULONG(page+offset/sizeof(*page));
}
static BOOLEAN UfsQuiet(volatile ULONG *page)
{
    /* FSR.FORMAT by itself does not indicate a translation fault. */
    return !(UfsBankWord(page,0x58)&0xc00001feu) && !(UfsBankWord(page,0x7f4)&1u);
}
static ULONG UfsReadContext(const APP_ROUTES *a,ULONG j,UFS_CONTEXT *v)
{
    ULONG cb=storageCb.banks[j],slot=a->stream[j].slot;
    volatile ULONG *p=storageCb.page[j];
    if (!p || cb!=a->stream[j].s2cr || !TcuOn() || !GlobalQuiet()) return UcResource;
    v->slot=slot;v->match=Global(0x800+4*slot);v->target=Global(0xc00+4*slot);
    v->cbar=Global(0x1000+4*cb);v->cba2r=Global(0x1800+4*cb);
    if (v->match!=a->stream[j].smr || v->target!=cb ||
        v->cbar!=0x1f000u || v->cba2r!=1) return UcDomain;
    KeMemoryBarrier();
    if (!UfsQuiet(p)) return UcFault;
    v->sctlr=UfsBankWord(p,0);v->actlr=UfsBankWord(p,4);
    v->tcr2=UfsBankWord(p,0x10);v->tcr=UfsBankWord(p,0x30);
    if (!(v->sctlr&1u) || v->sctlr==MAXULONG || v->actlr==MAXULONG ||
        v->tcr2==MAXULONG || v->tcr==MAXULONG || (v->tcr&(1u<<7))) return UcInvalid;
    v->mair0=UfsBankWord(p,0x38);v->mair1=UfsBankWord(p,0x3c);
    v->ttbr0=READ_REGISTER_ULONG64((volatile ULONG64 *)(p+0x20/4));
    if (!v->ttbr0 || v->ttbr0==MAXULONGLONG) return UcInvalid;
    if (!(v->tcr&(1u<<23))) {
        v->ttbr1=READ_REGISTER_ULONG64((volatile ULONG64 *)(p+0x28/4));
        if (v->ttbr1==MAXULONGLONG) return UcInvalid;
    }
    KeMemoryBarrier();
    if (!UfsQuiet(p) || UfsBankWord(p,0)!=v->sctlr || Global(0x800+4*slot)!=v->match ||
        Global(0xc00+4*slot)!=v->target || Global(0x1000+4*cb)!=v->cbar ||
        Global(0x1800+4*cb)!=v->cba2r || !TcuOn()) return UcChanging;
    return UcOk;
}
static ULONG UfsInspect(const APP_ROUTES *a,BOOLEAN establish)
{
    ULONG rc=UfsLayout(a);
    if (rc!=UcOk) return rc;
    if (establish && !UfsBindBanks(a)) return UcMap;
    if (!storageCb.owner || storageCb.owner!=routes.owner ||
        (storageCb.pending && (!storageCb.diskTicket || storageCb.diskTicket!=CurrentDiskTicket())))
        return UcUnpaired;
    UFS_CONTEXT first[2]={0},second[2]={0};
    for (ULONG pass=0;pass<2 && rc==UcOk;pass++) {
        for (ULONG j=0;j<2 && rc==UcOk;j++)
            rc=UfsReadContext(a,j,pass?&second[j]:&first[j]);
        KeMemoryBarrier();
    }
    if (rc==UcOk && (!RtlEqualMemory(first,second,sizeof(first)) ||
        !GlobalQuiet() || Global(0x20)!=a->id0 || Global(0x24)!=a->id1 || Global(0)!=a->scr))
        rc=UcChanging;
    if (rc==UcOk) {
        if (establish) RtlCopyMemory(storageCb.saved,first,sizeof(first));
        else if (!RtlEqualMemory(storageCb.saved,first,sizeof(first))) rc=UcChanged;
    }
    RtlSecureZeroMemory(first,sizeof(first));
    RtlSecureZeroMemory(second,sizeof(second));
    /* The final read of ID0 follows the
     * new GR1 and CB accesses as well, before any clock vote. */
    if (rc==UcOk && (!GlobalQuiet() || !TcuOn() || Global(0x20)!=a->id0)) rc=UcChanging;
    KeMemoryBarrier();
    return rc;
}
/* Called above qcsmmu, before its own D0Exit. Never learn a new
 * baseline while an older disk or MMU resume still needs verification. */
static VOID UfsBeforeDriver(VOID)
{
    APP_ROUTES live;
    BOOLEAN fresh=!storageCb.pending;
    if (fresh) UfsClearView();
    ULONG rc=UcResource;
    if (UfsPaired() && appsD0 && !tcu.active && !routes.epoch && !Op8FabricFrozen() &&
        !sm.fault && Op8TcuBusHeld() && ReadRoutes(&live)==RouteOk)
        rc=UfsInspect(&live,fresh);
    storageCb.reason=rc;
    storageCb.prepared=rc==UcOk;
    if (rc!=UcOk) {
        storageCb.skipped++;
        if (fresh) UfsClearView();
        else UfsLost(rc);
    }
}
static BOOLEAN UfsConfirm(const APP_ROUTES *a,BOOLEAN entering)
{
    if (!storageCb.prepared || storageCb.online || storageCb.owner!=routes.owner) {
        storageCb.reason=UcUnpaired;return FALSE;
    }
    ULONG rc=UfsInspect(a,FALSE);
    storageCb.reason=rc;
    if (rc!=UcOk) {
        if (!entering) UfsLost(rc);
        else storageCb.skipped++;
        return FALSE;
    }
    if (entering) {
        storageCb.diskTicket=CurrentDiskTicket();
        if (!storageCb.diskTicket) {storageCb.reason=UcUnpaired;return FALSE;}
        storageCb.arms++;
        storageCb.pending=UcNeedMmu|UcNeedDisk;
    } else storageCb.verified++;
    return TRUE;
}
static BOOLEAN UfsAfterDriver(ULONG bit)
{
    if (!(storageCb.pending&bit)) return TRUE;
    APP_ROUTES a;
    ULONG rc=UcResource;
    if (!routes.epoch && !tcu.active && !tcu.epoch && !Op8FabricFrozen() &&
        Op8TcuBusHeld() && ReadRoutes(&a)==RouteOk)
        rc=UfsInspect(&a,FALSE);
    if (rc!=UcOk) {UfsLost(rc);return FALSE;}
    storageCb.pending&=~bit;
    if (bit==UcNeedDisk) storageCb.diskReturns++;
    else storageCb.mmuReturns++;
    /* A disk may wake twice in one
     * qcsmmu D3 interval. Never erase an in-force pre-D3 image. */
    if (!storageCb.pending && storageCb.online) UfsClearView();
    return TRUE;
}
VOID Op8StorageCtxReport(ULONG *out)
{
    EnterSm();
    ULONG v[]={1,!!storageCb.ticket,storageCb.online,storageCb.prepared,storageCb.pending,
        storageCb.reason,storageCb.arms,storageCb.verified,storageCb.diskReturns,
        storageCb.mmuReturns,storageCb.skipped,storageCb.lost};
    RtlCopyMemory(out,v,sizeof(v));
    LeaveSm();
}
