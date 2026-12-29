/* SPDX-License-Identifier: MIT
 *  Retained root entry on the IN2010.
 * DRV2 belongs to this boot's QCOM2519 PnP resource. Firmware selects
 * the power sequence. Never assert PdcFenced or accept a TCU/GDS loan.
 * The stored programs preserve current live minima. A pre-existing
 * sleep/wake floor can raise them. No clock collapse is authorized here.
 */
enum { SetsFree,SetsPreparing,SetsArmed,SetsBroken };
static struct {
    OP8_ROOT_PROGRAM data;
    ULONG fw[64],valid;
    volatile LONG state,online,entries,returns,rejected,interrupted;
    volatile LONG64 stamp,loan;
    ULONG64 epoch;
    ULONG attempts,armed,denied,withdrawn,errors,code;
    KDPC resume;
} rootSet;
#include "Rpmh_ArcFloor.inc"
static KDEFERRED_ROUTINE RootWork;
static VOID RootWork(PKDPC dpc,PVOID context,PVOID a,PVOID b)
{
    UNREFERENCED_PARAMETER(dpc);UNREFERENCED_PARAMETER(context);
    UNREFERENCED_PARAMETER(a);UNREFERENCED_PARAMETER(b);
    if (rootSet.online) Op8StorageChanged();
}
static VOID RootCacheRead(WDFDEVICE device)
{
    if (!g_Op8Features.RootSets) return;
    rootSet.valid=0;
    KeInitializeDpc(&rootSet.resume,RootWork,NULL);
    UCHAR buf[288]={0};
    ULONG bytes=0,n=0;
    OP8_ARGS it;
    if (!device ||
        Op8AcpiEvaluate(device,'3VSR',buf,sizeof(buf),&bytes)!=STATUS_SUCCESS ||
        bytes>sizeof(buf) || Op8ArgsBegin(buf,bytes,&it,&n)!=STATUS_SUCCESS || n!=1) return;
    const ACPI_METHOD_ARGUMENT UNALIGNED *a=Op8ArgsNext(&it);
    if (!a || a->Type!=ACPI_METHOD_ARGUMENT_BUFFER || a->DataLength!=sizeof(rootSet.fw) ||
        it.Cur!=it.End || it.End!=buf+bytes) return;
    ULONG *w=rootSet.fw;
    RtlCopyMemory(w,(const VOID *)a->Data,sizeof(rootSet.fw));
    if (w[0]!=3 || w[1]!=OP8_RSC_DRV || w[2]!=8 || w[3]!=16 ||
        w[4]!=2 || w[5]!=5 || w[6]!=14 || (w[7]>>14)) return;
    static const ULONG arc[]={0x30010u,0x30000u,0x30080u};
    static const ULONG tail[]={RadioSn12,0x30040u,0x30030u};
    for (ULONG i=0;i<14;i++) {
        const ULONG *row=w+8+4*i;
        if (row[0]!=(i<3?arc[i]:i>=11?tail[i-11]:path[i-3].addr)) return;
        if (!(w[7]&(1u<<i))) {
            if (row[1] || row[2] || row[3]) return;
            continue;
        }
        if (i<3 || i>=12) {
            for (ULONG k=1;k<=3;k++) if (row[k]>=OP8_RAIL_LEVELS) return;
        } else {
            for (ULONG k=1;k<=3;k++)
                if (!TcuWord(row[k]) || (i==7 && (row[k]&0x0ffffff7u))) return;
            if (i<11 && (scan.present&(1u<<(i-3))) && ((scan.base[i-3]^row[1])&~0x40000000u))
                return;
        }
    }
    rootSet.valid=w[7];
    if ((rootSet.valid&7u)==7u && tcuBus.known && scan.ready) {
        if (rootSet.valid&(1u<<11)) RadioFloor(w+52);
        InterlockedExchange(&rootSet.online,1);
    }
}
/* ACTIVE and WAKE retain the
 * maximum DSP proxy vote. Only the PDC-triggered SLEEP image can
 * remove the extra APSS request. Preserve the maximum of all three
 * XBL levels and each rail's cmd-db minimum operating level. */
static BOOLEAN RootLocalSleep(OP8_ROOT_PROGRAM *p)
{
    static const ULONG full[]={4,6};
    const OP8_RAIL_TABLE *table[]={&lmx,&lcx};
    ULONG levels[]={minLmx,minLcx},target[2];
    if ((rootSet.valid&0x3000)!=0x3000 || !minLcx || !minLmx ||
        fabricState[32]!=3 || !g_Op8Features.ExitFence || !g_Op8Features.DspIdle) return TRUE;
    for (ULONG i=0;i<2;i++) {
        const ULONG *row=rootSet.fw+56+4*i;
        if (row[0]!=table[i]->Addr || table[i]->Count!=full[i]+1) return FALSE;
        ULONG minimum=Op8RailCorner(table[i],levels[i]);
        if (!minimum || minimum>full[i] || table[i]->Level[minimum]!=levels[i]) return FALSE;
        target[i]=max(max(row[1],row[2]),max(row[3],minimum));
        if (target[i]>full[i]) return FALSE;
    }
    ULONG compatible=Op8RailCorner(&lmx,lcx.Level[target[1]]);
    if (compatible>full[0] || !Op8DspIdleReady() || !Op8DspEdgeReady()) return FALSE;
    target[0]=max(target[0],compatible);
    p->arcSleep[0].Data=target[1];
    p->arcSleep[1].Data=target[0];
    return TRUE;
}
static BOOLEAN RootRails(OP8_ROOT_PROGRAM *p)
{
    if (!osc.valid || !osc.requested || osc.last!=OP8_RSC_OK ||
        osc.epoch!=Op8LpiCheckEpoch()) return FALSE;
    p->xo=(OP8_RPMH_CMD){XoAddr,XoCorner};
    const OP8_RAIL *rails[]={&fabric[1],&fabric[0],&activeRail};
    for (ULONG i=0;i<3;i++) {
        const ULONG *r=rootSet.fw+8+4*i;
        const OP8_RAIL *s=rails[i];
        ULONG live=s->Floor;
        for (ULONG j=0;j<OP8_RAIL_USERS;j++) live=max(live,s->Want[j]);
        if (s->Table.Addr!=r[0] || !live || live!=s->Sent || live>=s->Table.Count ||
            s->Table.Level[live]<(i==2?128u:256u)) return FALSE;
        ULONG held=max(max(live,r[1]),max(r[2],r[3]));
        if (held>=s->Table.Count || !s->Table.Level[held]) return FALSE;
        p->arc[p->rails++]=(OP8_RPMH_CMD){r[0],held};
    }
    /* DSP local ARC requests are already at the actual cmd-db
     * maximum. They are lifetime holds, not suppressible votes. */
    if (fabricState[30]) {
        if (!fabricState[32] || fabricState[32]>3 || lmx.Addr!=0x30040 ||
            lcx.Addr!=0x30030 || lmx.Count!=5 || lcx.Count!=7 ||
            lmx.Level[4]!=384 || lcx.Level[6]!=384) return FALSE;
        p->arc[p->rails++]=(OP8_RPMH_CMD){lmx.Addr,4};
        p->arc[p->rails++]=(OP8_RPMH_CMD){lcx.Addr,6};
    }
    /* Reverse the order for falling
     * requests. Legacy holds keep identical effective corners. */
    for (ULONG i=0;i<p->rails;i++) p->arcSleep[i]=p->arc[p->rails-1-i];
    return (p->rails!=5 || RootLocalSleep(p)) && SharedArcSleep(p);
}
static BOOLEAN RootPaths(OP8_ROOT_PROGRAM *p)
{
    enum { Sh4=8,Sn0,Sn7,Sn11,Cn0,Sn12 };
    static const UCHAR rows[]={0,1,7,Sh4,Sn0,Sn7,Sn11,Sn12,2,3,5,6,Cn0,4};
    static const UCHAR groups[]={0,1,4,4,11,4,4,1,1,3,3,3,5,3};
    _Static_assert(RTL_NUMBER_OF(rows)==RTL_NUMBER_OF(p->sleep),"native BCM capacity");
    if (!tcuBus.known || tcuBus.held || scan.pending || scan.consumers || ufsBus.live || ioBus.physical ||
        (scan.submitted&~scan.present) || (scan.submitted&~(rootSet.valid>>3)) ||
        (ufsBus.submitted && !ufsBus.known)) return FALSE;
    /* While D3 is confirmed, sleep at
     * the inherited floor and arm a matching full I/O wake vote.
     * Never wake SN12 without its downstream fabric. */
    OP8_RPMH_CMD io[UsRows];
    if (ufsBus.submitted && !IoWords(IoRootMask(),io)) return FALSE;
    ULONG prior=MAXULONG;
    for (ULONG k=0;k<RTL_NUMBER_OF(rows);k++) {
        ULONG i=rows[k],g=groups[i],addr,sleep,wake;
        if (i<Sh4) {
            if (!(scan.submitted&(1u<<i))) continue;
            const ULONG *r=rootSet.fw+8+4*(i+3);
            addr=r[0];
            if (addr!=path[i].addr || g!=path[i].vcd || !TcuWord(scan.live[i])) return FALSE;
            sleep=TcuUnion(scan.live[i],r[1],0);
            sleep=TcuUnion(sleep,r[2],0);
            wake=TcuUnion(sleep,r[3],0);
            if (ufsBus.submitted && (i<2 || i==4))
                wake=TcuUnion(wake,io[i==4?UsAcv:i].Data,0);
        } else if (i==Sn12) {
            /* Restore the PCIe service
             * floor before either endpoint leaves runtime D3. */
            if (!rfBus.submitted) continue;
            if (!rfBus.known || rfBus.clients || rfBus.live!=rfBus.base) return FALSE;
            addr=RadioSn12;sleep=rfBus.base;wake=RadioWord(3);
        } else if (i<Sn11) {
            if (!ufsBus.submitted) continue;
            ULONG u=i-Sh4;
            addr=storagePath[UsApps+u].addr;
            sleep=ufsBus.base[u];
            wake=TcuUnion(sleep,io[UsApps+u].Data,0);
        } else {
            ULONG t=i-Sn11;
            addr=tcuAddr[t];sleep=tcuBus.idle[t];wake=tcuBus.active[t];
            if (ufsBus.submitted) wake=TcuUnion(wake,io[UsSn11+t].Data,0);
        }
        if (p->paths && prior==g) {
            p->sleep[p->paths-1].Data&=~0x40000000u;
            p->wake[p->paths-1].Data&=~0x40000000u;
        }
        p->sleep[p->paths]=(OP8_RPMH_CMD){addr,sleep|0x40000000u};
        p->wake[p->paths]=(OP8_RPMH_CMD){addr,wake|0x40000000u};
        p->paths++;prior=g;
    }
    return TRUE;
}
static BOOLEAN RootStamp(LONG64 stamp)
{
    return !g_Op8Features.RootSets || (rootSet.online && rootSet.state==SetsArmed &&
        InterlockedCompareExchange64(&rootSet.stamp,0,0)==stamp && SharedArcHeld());
}
static BOOLEAN RootFault(ULONG code)
{
    rootSet.errors++;rootSet.code=code;
    activeRsc.Broken=TRUE;railReady=FALSE;
    InterlockedExchange64(&edgeRsc.ready,0);
    InterlockedExchange(&rootSet.state,SetsBroken);
    return FALSE;
}
static BOOLEAN RootRemoveLocked(VOID)
{
    if (!g_Op8Features.RootSets || rootSet.state==SetsFree) return TRUE;
    if (rootSet.state!=SetsArmed) return FALSE;
    InterlockedExchange64(&edgeRsc.ready,0);
    ULONG rc=Op8RscRoot(&activeRsc,&rootSet.data,RootRemove);
    if (rc!=OP8_RSC_OK) return RootFault(rc);
    rootSet.withdrawn++;
    InterlockedExchange64(&rootSet.stamp,0);
    InterlockedExchange64(&rootSet.loan,0);
    InterlockedExchange(&rootSet.state,SetsFree);
    return TRUE;
}
/* Called AFTER taking the nonpaged admission counter. RSC senders
 * already hold railLock. Other writers drop a previous program before
 * touching any clock or power vote. No smLock acquisition in this file. */
static BOOLEAN RootWriter(BOOLEAN locked)
{
    if (!g_Op8Features.RootSets || rootSet.state==SetsFree) return TRUE;
    if (!railEnabled || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    if (locked) return RootRemoveLocked();
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    BOOLEAN ok=RootRemoveLocked();
    KeReleaseMutex(&railLock,FALSE);
    return ok;
}
static BOOLEAN RootStageLocked(LONG64 stamp,ULONG64 epoch)
{
    if (!g_Op8Features.RootSets) return StableController(&activeRsc,FALSE);
    if (!rootSet.online || !Op8LpiRootAvailable()) return FALSE;
    if (RootStamp(stamp) && rootSet.epoch==epoch) {
        /* An old set can still have
         * correct bytes after a DSP has independently resumed. */
        if (!Op8DspIdleReady() || !Op8DspEdgeReady()) return FALSE;
        ULONG rc=Op8RscRoot(&activeRsc,&rootSet.data,RootVerify);
        return rc==OP8_RSC_OK || RootFault(rc);
    }
    if (!RootRemoveLocked()) return FALSE;
    rootSet.attempts++;
    InterlockedExchange(&rootSet.state,SetsPreparing);
    InterlockedExchange64(&rootSet.loan,0);
    RtlZeroMemory(&rootSet.data,sizeof(rootSet.data));
    ULONG rc=OP8_RSC_BAD_REQUEST;
    if (edgeRsc.qualified && !edgeRsc.users && !freeze && railReady &&
        epoch==Op8LpiCheckEpoch() && stamp==InterlockedCompareExchange64(&edgeRsc.serial,0,0) &&
        RootRails(&rootSet.data) && RootPaths(&rootSet.data) && StableController(&activeRsc,FALSE) &&
        SharedArcHeld())
        rc=Op8RscRoot(&activeRsc,&rootSet.data,RootInstall);
    rootSet.code=rc;
    if (rc!=OP8_RSC_OK) {
        rootSet.denied++;
        InterlockedExchange64(&rootSet.loan,0);
        if (activeRsc.Broken || rc>=OP8_RSC_TIMEOUT) return RootFault(rc);
        InterlockedExchange(&rootSet.state,SetsFree);return FALSE;
    }
    rootSet.armed++;rootSet.epoch=epoch;
    InterlockedExchange64(&rootSet.stamp,stamp);
    InterlockedExchange(&rootSet.state,SetsArmed);
    if (edgeRsc.users || epoch!=Op8LpiCheckEpoch() ||
        stamp!=InterlockedCompareExchange64(&edgeRsc.serial,0,0) || !Op8LpiRootAvailable() ||
        !Op8DspIdleReady() || !Op8DspEdgeReady() || !SharedArcHeld()) {
        (void)RootRemoveLocked();return FALSE;
    }
    return TRUE;
}
VOID Op8RootCancel(VOID)
{
    if (!g_Op8Features.RootSets || !railEnabled || KeGetCurrentIrql()!=PASSIVE_LEVEL ||
        rootSet.state==SetsFree || !Op8LpiAcquire()) return;
    (void)RootWriter(FALSE);
    Op8LpiRelease();
}
static VOID RootStopLocked(VOID)
{
    if (!g_Op8Features.RootSets) return;
    if (InterlockedExchange(&rootSet.online,0)) (void)KeRemoveQueueDpc(&rootSet.resume);
    (void)RootRemoveLocked();
}
/* No MMIO in PRE, COMPLETE, or on a guessed timeout. The next
 * synchronous active request can win the race with this queued work. */
VOID Op8RootReturn(BOOLEAN complete)
{
    if (!g_Op8Features.RootSets || !rootSet.online) return;
    InterlockedExchange64(&edgeRsc.ready,0);
    if (complete) InterlockedIncrement(&rootSet.returns);
    else InterlockedIncrement(&rootSet.interrupted);
    KeInsertQueueDpc(&rootSet.resume,NULL,NULL);
}
VOID Op8RootReport(ULONG *out)
{
    RtlZeroMemory(out,16*sizeof(*out));
    if (!railEnabled || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    ULONG r[]={1,g_Op8Features.RootSets,(ULONG)rootSet.online,(ULONG)rootSet.state,
        rootSet.valid,rootSet.attempts,rootSet.armed,rootSet.denied,rootSet.withdrawn,
        rootSet.errors,rootSet.code,rootSet.data.rails,rootSet.data.paths,
        (ULONG)rootSet.returns,(ULONG)rootSet.interrupted,(ULONG)rootSet.epoch};
    RtlCopyMemory(out,r,sizeof(r));KeReleaseMutex(&railLock,FALSE);
}

/* Command selection only. The AOSS
 * counters still own evidence of actual entry and return. */
VOID Op8Q6ArcReport(ULONG *out)
{
    RtlZeroMemory(out,12*sizeof(*out));
    if (!railEnabled || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    OP8_ROOT_PROGRAM *p=&rootSet.data;
    ULONG record[12]={1,(rootSet.valid>>12)&3u,fabricState[32],minLmx,minLcx,
        p->rails==5,p->rails==5?p->arcSleep[1].Data:0,p->rails==5?p->arcSleep[0].Data:0,
        p->rails==5?p->arc[3].Data:0,p->rails==5?p->arc[4].Data:0,
        rootSet.state==SetsArmed,rootSet.code};
    RtlCopyMemory(out,record,sizeof(record));
    KeReleaseMutex(&railLock,FALSE);
}

/* Only the
 * four retained command sets previously committed by this owner.
 * Called under the LPI writer exclusion, never acquires railLock. */
BOOLEAN Op8WakeSlotsReady(ULONG idle,ULONG enabled)
{
    const ULONG used=(1u<<2)|(1u<<3)|(1u<<5)|(1u<<6);
    return g_Op8Features.RootSets && idle==0xffu && enabled==used &&
        rootSet.state==SetsArmed && Op8ExitReady() && SharedArcHeld();
}
