/* SPDX-License-Identifier: MIT
 *  Only the nonsecure EL2 StreamRoutes
 * allocation handed to the Windows audio and sensor drivers. Resolve
 * its bank and slots at runtime. No TBU debug commands, CB writes,
 * addresses of translated pages or secure context reads.
 * All accesses at PASSIVE_LEVEL with smLock and the TCU path held.
 */
enum { QrHost=1u,QrMmu=2u,QrCore=4u,QrFirst=64,QrLast=126 };
enum { QrOk,QrGate,QrSid,QrBank,QrSlot,QrLayout,QrFormat,QrMap,QrFault,
       QrDifferent,QrDetached };
typedef struct {
    ULONG slot[QrLast-QrFirst+1];
    ULONG bank,cbar,cba2r,sctlr,actlr,rows;
} Q6_ROUTE_SET;
static struct {
    Q6_ROUTE_SET saved;
    ULONG64 owner,upper;
    ULONG pending,last,armed,denied,lost,checked,returned[3];
} qroute;
static BOOLEAN QrEnabled(VOID)
{
    return g_Op8Features.DmaGuard && (g_Op8Features.ExitFence || g_Op8Features.TcuRetention);
}
static VOID QrLost(ULONG reason)
{
    qroute.last=reason;qroute.lost++;
    sm.reason=22;sm.fault=TRUE;
}
static VOID QrClear(VOID)
{
    if (qroute.pending) QrLost(QrDetached);
    qroute.pending=0;qroute.owner=qroute.upper=0;
    RtlZeroMemory(&qroute.saved,sizeof(qroute.saved));
}
/* The firmware selects one unused bank for both Q6s. Other clients
 * in the ADSP SID range, including qcsmmu's own clients, may use
 * different banks. Do not read those banks. */
static ULONG QrSelectBank(const APP_ROUTES *a,ULONG *out)
{
    static const ULONG required[]={0x540,0x560,0x56b,0x541,0x542,0x543,0x1800,0x1801};
    ULONG bank=0;
    if (!UfsPaired() || !Op8TcuBusHeld() || !TcuOn() || !GlobalQuiet() ||
        a->id0!=0x7c017e96u || a->id1!=0x6000005fu || (a->scr&9u) ||
        !(a->scr&(1u<<10)) || routes.bytes!=0x100000u ||
        routes.length!=2*PAGE_SIZE || PAGE_SIZE!=4096) return QrGate;
    for (ULONG n=0;n<RTL_NUMBER_OF(required);n++) {
        ULONG j=0;
        while (j<RTL_NUMBER_OF(appSid) && appSid[j]!=required[n]) j++;
        if (j==RTL_NUMBER_OF(appSid) || !(a->matched&(1u<<j))) return QrSid;
        ULONG candidate=a->stream[j].s2cr;
        if (candidate<57 || candidate>61 || (bank && bank!=candidate)) return QrBank;
        if (a->stream[j].slot<QrFirst || a->stream[j].slot>QrLast) return QrSlot;
        if ((required[n]==0x1801 || (required[n]>=0x541 && required[n]<=0x543)) &&
            a->stream[j].smr!=(0x80000000u|required[n])) return QrSid;
        bank=candidate;
    }
    if (bank==storageCb.banks[0] || bank==storageCb.banks[1] ||
        Global(0x1000+4*bank)!=0x1f000u) return QrBank;
    *out=bank;return QrOk;
}
static ULONG QrRead(const APP_ROUTES *a,ULONG bank,volatile ULONG *page,Q6_ROUTE_SET *out)
{
    if (!TcuOn() || !GlobalQuiet() || !UfsPaired() || Global(0)!=a->scr ||
        Global(0x20)!=a->id0 || Global(0x24)!=a->id1) return QrGate;
    RtlZeroMemory(out,sizeof(*out));
    out->bank=bank;
    out->cbar=Global(0x1000+4*bank);
    out->cba2r=Global(0x1800+4*bank);
    if (out->cbar!=0x1f000u || out->cba2r==MAXULONG) return QrFormat;
    for (ULONG i=0;i<(a->id0&255u);i++) {
        ULONG smr=Global(0x800+4*i);
        if (smr==MAXULONG) return QrSlot;
        if (!(smr&0x80000000u)) continue;
        ULONG target=Global(0xc00+4*i);
        if (Global(0x800+4*i)!=smr || target==MAXULONG) return QrDifferent;
        if ((target&0x300ffu)!=bank) continue;
        if (target!=bank || i<QrFirst || i>QrLast) return QrSlot;
        ULONG sid=smr&0x7fffu,mask=(smr>>16)&0x7fffu;
        ULONG lo=sid&~mask,hi=sid|mask;
        if (!((lo>=0x540 && hi<=0x57f) || (lo>=0x1800 && hi<=0x1bff))) return QrLayout;
        for (ULONG k=QrFirst;k<i;k++) {
            ULONG previous=out->slot[k-QrFirst];
            if (previous && !((sid^previous)&~(mask|(previous>>16))&0x7fffu))
                return QrLayout;
        }
        out->slot[i-QrFirst]=smr;out->rows++;
    }
    for (ULONG j=0;j<RTL_NUMBER_OF(appSid);j++) {
        if (!(a->matched&(1u<<j)) || a->stream[j].s2cr!=bank) continue;
        ULONG i=a->stream[j].slot;
        if (i<QrFirst || i>QrLast || out->slot[i-QrFirst]!=a->stream[j].smr) return QrDifferent;
    }
    if (!out->rows || !TcuOn() || !GlobalQuiet() ||
        Global(0x1000+4*bank)!=out->cbar) return QrBank;
    KeMemoryBarrier();
    out->sctlr=UfsBankWord(page,0);out->actlr=UfsBankWord(page,4);
    if (out->sctlr!=0xe0u || out->actlr==MAXULONG) return QrFormat;
    if (!UfsQuiet(page)) return QrFault;
    KeMemoryBarrier();
    if (Global(0x1800+4*bank)!=out->cba2r || !GlobalQuiet() || Global(0x20)!=a->id0)
        return QrDifferent;
    KeMemoryBarrier();
    return QrOk;
}
static ULONG QrCollect(const APP_ROUTES *a,Q6_ROUTE_SET *out)
{
    ULONG bank=0,rc=QrSelectBank(a,&bank);
    if (rc!=QrOk) return rc;
    ULONG cb0=PAGE_SIZE*(2u<<((a->id1>>28)&7u));
    if (cb0!=routes.bytes/2 || bank>=(routes.bytes-cb0)/PAGE_SIZE) return QrLayout;
    PHYSICAL_ADDRESS address=routes.base;
    address.QuadPart+=cb0+bank*PAGE_SIZE;
    volatile ULONG *p=MmMapIoSpaceEx(address,PAGE_SIZE,PAGE_READONLY|PAGE_NOCACHE);
    if (!p) return QrMap;
    Q6_ROUTE_SET again;
    rc=QrRead(a,bank,p,out);
    if (rc==QrOk) rc=QrRead(a,bank,p,&again);
    if (rc==QrOk && !RtlEqualMemory(out,&again,sizeof(again))) rc=QrDifferent;
    MmUnmapIoSpace((PVOID)p,PAGE_SIZE);
    return rc;
}
static BOOLEAN QrPrepare(const APP_ROUTES *a,Q6_ROUTE_SET *snap)
{
    if (!QrEnabled()) return TRUE;
    ULONG why=QrCollect(a,snap);
    if (why==QrOk && qroute.pending && (qroute.owner!=routes.owner ||
        qroute.upper!=storageCb.ticket || !RtlEqualMemory(&qroute.saved,snap,sizeof(*snap))))
        why=QrDifferent;
    qroute.last=why;
    if (why==QrOk) return TRUE;
    if (qroute.pending) QrLost(why);
    else qroute.denied++;
    return FALSE;
}
static VOID QrArm(const Q6_ROUTE_SET *snap)
{
    if (!QrEnabled()) return;
    qroute.saved=*snap;qroute.owner=routes.owner;qroute.upper=storageCb.ticket;
    qroute.pending=QrCore|QrHost|QrMmu;qroute.armed++;
}
static BOOLEAN QrReturn(ULONG bit,const APP_ROUTES *known)
{
    if (!(qroute.pending&bit)) return TRUE;
    APP_ROUTES live;
    if (!known) {
        if (!Op8TcuBusHeld() || !TcuOn() || ReadRoutes(&live)!=RouteOk) {
            QrLost(QrGate);return FALSE;
        }
        known=&live;
    }
    Q6_ROUTE_SET snap;
    ULONG why=qroute.owner==routes.owner && qroute.upper==storageCb.ticket?
        QrCollect(known,&snap):QrDetached;
    if (why==QrOk && !RtlEqualMemory(&snap,&qroute.saved,sizeof(snap))) why=QrDifferent;
    if (why!=QrOk) {QrLost(why);return FALSE;}
    qroute.pending&=~bit;
    qroute.returned[bit==QrHost?0:bit==QrMmu?1:2]++;
    qroute.checked++;qroute.last=QrOk;
    return TRUE;
}
BOOLEAN Op8Q6ReleaseReady(VOID)
{
    if (!QrEnabled()) return TRUE;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    EnterSm();
    BOOLEAN ready=!sm.fault && !qroute.lost && (!(qroute.pending&QrHost) ||
        (!tcu.active && !tcu.epoch && !routes.epoch &&
         !Op8FabricFrozen() && claimed && sm.started && QrReturn(QrHost,NULL)));
    LeaveSm();
    return ready;
}
VOID Op8Q6RouteReport(ULONG *out)
{
    EnterSm();
    ULONG r[10]={1,qroute.pending,qroute.last,qroute.saved.rows,qroute.armed,qroute.denied,
        qroute.lost,qroute.returned[0],qroute.returned[1],qroute.returned[2]};
    RtlCopyMemory(out,r,sizeof(r));
    LeaveSm();
}
