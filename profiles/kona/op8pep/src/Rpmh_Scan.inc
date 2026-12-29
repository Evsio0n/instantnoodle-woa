/* SPDX-License-Identifier: MIT
 *  Aggregate Windows scanout requests for
 * APSS DRV2, separate from the GPU's GMU/HFI bandwidth table.
 * The HLOS route is MDP0 -> MNOC HF -> LLCC -> EBI. Never touch
 * the alternate display RSC, the video SF route or a sleep slot.
 */
static const struct {const char *name;ULONG addr,unit,width,vcd,ports,bus;} path[]={
    {"MC0",0x50000,2700000,16,0,4,4},
    {"SH0",0x50004,4000000,64,1,4,16},
    {"MM0",0x5009c,2090000,64,4,2,32},
    {"MM1",0x500a0,2090000,32,4,1,32},
    {"ACV",0x5007c,1,0,11,0,0},
    /* Optional SF route in BWV2. */
    {"MM2",0x50094,2090000,64,4,2,32},
    {"MM3",0x50098,2090000,32,4,1,32},
    /* KGSL SMMU, 1 port, 8 bytes.
     * The other SH2 source is SYS_TCU. Always retain its AP floor. */
    {"SH2",0x5000c,4000000,8,1,1,8}
};
static struct {
    ULONG base[8],live[8],attempts,success,refused,result;
    ULONG present,consumers,lastClient,lastCount,submitted;
    ULONG64 a[TrafficSlots],b[TrafficSlots];
    BOOLEAN db,ready,pending;
    ULONG64 ab,ib;
} scan;
/* Separate VCM profile. Mode 1 only
 * reads BWV2. Mode 2 can submit the fixed 8-bit UHD route under a live
 * VCM grant. Require the feature set and no other software SF owner. */
#ifdef OP8_VCM_BW
#if !defined(OP8_VCM_RATE_V2) || (OP8_VCM_BW != 1 && OP8_VCM_BW != 2)
#error OP8_VCM_BW requires the V2 decoder. Use 1 for observation or 2 for active requests.
#endif
#include "Op8VcmTraffic.h"
/* and last less than the periodic
 * monitor interval. Latch only commands whose completion was confirmed.
 * No extra accesses to firmware or hardware. The rail mutex owns this data. */
static struct {
    ULONG64 raised,dropped;
    ULONG add[5],release[5];
#if OP8_VCM_BW == 2
    ULONG ack[16];
#endif
} vcmBus;
static BOOLEAN VcmBusProfile(VOID)
{
    /* The five verified resources describe
     * the bus, independent of which documented MVS0 level is requested.
     * r10-board.dts 26313 and videocc-sm8250. No new voltage/PLL pairs. */
    ULONG cap=g_Op8Features.VideoRate;
    return (cap==338 || cap==366 || cap==444) && g_Op8Features.NativeGpu &&
           g_Op8Features.EmbeddedGovernor && g_Op8Features.RpmhVote &&
           g_Op8Features.SmmuVotes && g_Op8Features.FabricVotes &&
           !g_Op8Features.MediaBcm && !g_Op8Features.DisplayBcm &&
           !g_Op8Features.SmmuBcm && !g_Op8Features.DmaGuard &&
           !g_Op8Features.ExitFence && !g_Op8Features.TcuRetention &&
           !g_Op8Features.RetainedLpi && !g_Op8Features.SleepTcs &&
           !g_Op8Features.UfsPoFx && !g_Op8Features.RootSets;
}
#else
#define VcmBusProfile() FALSE
#endif
static VOID ScanDb(const UCHAR *db,ULONG bytes)
{
    scan.db=FALSE;scan.ready=FALSE;scan.submitted=0;
    if ((!g_Op8Features.DisplayBcm && !g_Op8Features.SmmuBcm && !VcmBusProfile()) || scan.pending || scan.consumers) return;
#ifdef OP8_VCM_BW
    if (VcmBusProfile()) {
        scan.present=0;
        RtlZeroMemory(scan.base,sizeof(scan.base));
        RtlZeroMemory(scan.live,sizeof(scan.live));
    }
#endif
    ULONG paths=g_Op8Features.SmmuBcm?8:(g_Op8Features.MediaBcm || VcmBusProfile())?7:5;
    for (ULONG i=0;i<paths;i++) {
        OP8_RPMH_ENTRY e={0};
        ULONG unit;
        if (!Op8CmdDbFind(db,bytes,path[i].name,OP8_RPMH_BCM,&e) ||
            e.Addr!=path[i].addr || e.AuxBytes!=8) return;
        RtlCopyMemory(&unit,e.Aux,4);
        if (unit!=path[i].unit || (e.Aux[4]|((ULONG)e.Aux[5]<<8))!=path[i].width ||
            e.Aux[6]!=path[i].vcd || e.Aux[7]) return;
    }
    scan.db=TRUE;
}
static VOID ScanInit(WDFDEVICE device)
{
    if (!scan.db || (!g_Op8Features.DisplayBcm && !g_Op8Features.SmmuBcm && !VcmBusProfile()) ||
        scan.pending || scan.consumers) return;
#ifdef OP8_VCM_BW
    if (VcmBusProfile()) {
        /* Any re-read of BWV2 must succeed in its entirety. */
        scan.ready=FALSE;
        scan.present=0;
    }
#endif
    BOOLEAN gpu=!!g_Op8Features.SmmuBcm;
    BOOLEAN mixed=gpu || g_Op8Features.MediaBcm || VcmBusProfile();
    ULONG rows=gpu?8:mixed?7:5;
    UCHAR out[160]={0};
    ULONG bytes=0,n=0,msg[20]={0};
    OP8_ARGS args;
    if (Op8AcpiEvaluate(device,gpu?'3VWB':mixed?'2VWB':'1VWB',out,sizeof(out),&bytes)!=STATUS_SUCCESS ||
        bytes>sizeof(out) || Op8ArgsBegin(out,bytes,&args,&n)!=STATUS_SUCCESS || n!=1) return;
    const ACPI_METHOD_ARGUMENT UNALIGNED *arg=Op8ArgsNext(&args);
    if (!arg || arg->Type!=ACPI_METHOD_ARGUMENT_BUFFER || arg->DataLength!=(4+rows*2)*sizeof(ULONG) ||
        args.Cur!=args.End || args.End!=out+bytes) return;
    RtlCopyMemory(msg,(const VOID *)arg->Data,arg->DataLength);
    if (msg[0]!=(gpu?3u:mixed?2u:1u) || msg[1]!=OP8_RSC_DRV || msg[2]!=rows ||
        (msg[3]>>rows) || (!mixed && msg[3]!=31)) return;
    scan.present=0;
    for (ULONG k=0;k<rows;k++) {
        ULONG v=msg[5+k*2];
        if (msg[4+k*2]!=path[k].addr) return;
        if (!(msg[3]&(1u<<k))) continue;
        if ((v&0x90000000u) || (!(v&0x20000000u) && (v&0x0fffffffu)) ||
            (k==4 && (v&0x0fffffffu&~8u))) continue;
        if (!mixed && (!(v&0x20000000u) || !(v&0x0fffffffu))) return;
        /* Commit terminates a batch, not a persistent bandwidth attribute. */
        scan.base[k]=scan.live[k]=(v&~0x40000000u)|((k==2 || k==5)?0u:0x40000000u);
        scan.present|=1u<<k;
    }
    scan.ready=(scan.present&0x13)==0x13;
#ifdef OP8_VCM_BW
    if (VcmBusProfile())
        scan.ready=scan.present==OP8_VCM_SF_MASK && msg[3]==OP8_VCM_SF_MASK;
#endif
}
static BOOLEAN ScanScale(ULONG i,ULONG64 bps,BOOLEAN avg,ULONG *out)
{
    ULONG64 divisor=(ULONG64)path[i].unit*path[i].bus*(avg?path[i].ports:1);
    if (!divisor || bps%1000 || bps>MAXULONGLONG/path[i].width) return FALSE;
    ULONG64 num=bps*path[i].width;
    /* Round up to preserve a minimum. Explicitly reject saturation. */
    ULONG64 val=num/divisor+(num%divisor!=0);
    if (val>0x3fff) return FALSE;
    *out=(ULONG)val;return TRUE;
}
/* The aggregate is recomputed for shared
 * resources under railLock. Never replay one client’s cached package
 * over a concurrent vote from another stack. The board SF path splits
 * VED at LLCC, so DDR and LLCC quantities are intentionally distinct. */
static VOID MediaTotals(ULONG client,ULONG64 a,ULONG64 b,ULONG i,ULONG64 *avg,ULONG64 *peak)
{
    ULONG64 panel=client==TrafficPanel?a:scan.a[TrafficPanel];
    ULONG64 panelPeak=client==TrafficPanel?b:scan.b[TrafficPanel];
    ULONG64 rot=client==TrafficRot?b:scan.b[TrafficRot];
    ULONG64 ddr=client==TrafficVed?a:scan.a[TrafficVed];
    ULONG64 llcc=client==TrafficVed?b:scan.b[TrafficVed];
    ULONG64 pil=client==TrafficPil?b:scan.b[TrafficPil];
    ULONG64 walk=client==TrafficMmu1?b:scan.b[TrafficMmu1];
    ULONG64 sharedPeak=max(max(panelPeak,rot),max(pil,walk));
    switch (i) {
    case 0: *avg=panel+ddr;*peak=sharedPeak;break;
    case 1: *avg=panel+llcc;*peak=sharedPeak;break;
    case 2:case 3:*avg=panel;*peak=panelPeak;break;
    case 5:*avg=llcc;*peak=max(rot,pil);break;
    case 6:*avg=llcc;*peak=pil;break;
    case 7:*avg=0;*peak=walk;break;
    default:*avg=panel+ddr;*peak=sharedPeak;break;
    }
}
/* The inherited AP vote may
 * already include UFS. Preserve that minimum and add independent
 * display/video requests exactly once. Never wrap the 14-bit fields. */
static BOOLEAN SharedMediaWord(ULONG i,ULONG64 average,ULONG64 peak,ULONG io,ULONG *out)
{
    ULONG data=scan.base[i];
    /* All callers use the effective I/O
     * set, including a provisional root wake or an in-flight downvote. */
    if (i<2 && !IoMinimum(i,data,io,&data)) return FALSE;
    if (i!=4) {
        ULONG x,y;
        if (!ScanScale(i,average,TRUE,&x) || !ScanScale(i,peak,FALSE,&y)) return FALSE;
        /* Preserve the entire previous client's average. The
         * instantaneous field is a minimum common bus speed. */
        x+=((data>>14)&0x3fff);
        if (x>0x3fff) return FALSE;
        y=max(y,data&0x3fff);
        data=(data&0x20000000u)|(x<<14)|y;
        if (x || y) data|=0x20000000u;
    } else if (average || peak || io) data=0x20000008u;
    *out=data;
    return TRUE;
}
#if defined(OP8_VCM_BW) && OP8_VCM_BW == 2
static BOOLEAN SubmitMedia(ULONG client,ULONG64 a,ULONG64 b,BOOLEAN vcm)
{
#else
BOOLEAN Op8MediaBandwidth(ULONG client,ULONG64 a,ULONG64 b)
{
    const BOOLEAN vcm=FALSE;
#endif
    BOOLEAN mmu=client==TrafficMmu1;
    if (vcm) {
#if defined(OP8_VCM_BW) && OP8_VCM_BW == 2
        if (client!=TrafficVed || !VcmBusProfile() || !Op8VideoPinned() ||
            a!=b || (a && a!=OP8_VCM_UHD_BPS)) return FALSE;
#else
        return FALSE;
#endif
    }
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || (!vcm && !(mmu?g_Op8Features.SmmuBcm:g_Op8Features.DisplayBcm)) ||
        !InterlockedCompareExchange(&railEnabled,1,1)) return FALSE;
    /* Static route selectors, in commit order. Never take addresses
     * from a perf request, a client or the firmware resource list. */
    static const UCHAR hf[]={0,1,2,3,4},sf[]={0,1,5,6,4},rot[]={0,1,5,4},walk[]={0,1,7,4};
    const UCHAR *order=hf;
    ULONG count=5;
    if (a>15817700000ULL || b>15000000000ULL || (a%1000) || (b%1000)) return FALSE;
    if (!vcm && !mmu && client!=TrafficPanel && !g_Op8Features.MediaBcm) return FALSE;
    switch (client) {
    case TrafficMmu1:if (a || (b && b!=1000000ULL)) return FALSE;order=walk;count=4;break;
    case TrafficPanel:if (b>800000000ULL) return FALSE;break;
    case TrafficRot:if (a || b>6400000000ULL) return FALSE;order=rot;count=4;break;
    case TrafficVed:if (a>15000000000ULL || (!vcm && g_Op8Features.VideoRate)) return FALSE;order=sf;break;
    case TrafficPil:if (a || (b && b!=304000000ULL) || !g_Op8Features.VideoRate) return FALSE;
        order=sf;break;
    default:return FALSE;
    }
    OP8_RPMH_CMD next[5];
    BOOLEAN changed=FALSE,ok=FALSE;
    if (!BeginActive()) return FALSE;
    scan.attempts++;scan.result=OP8_RSC_BAD_REQUEST;
    if (!scan.ready || scan.pending || !railReady || !fabricReady || freeze ||
        activeRsc.Broken || !activeRsc.Context || !activeRsc.AllowWrite) goto done;
#ifdef OP8_VCM_BW
    /* Check the whole route before issuing any command. A busy or
     * unobserved row must never be restored as an implicit zero. */
    if (vcm && (scan.present!=OP8_VCM_SF_MASK || ioBus.physical ||
        scan.consumers!=(a?0u:(1u<<TrafficVed)))) goto done;
#endif
    scan.lastClient=client;scan.lastCount=count;
    for (ULONG j=0;j<count;j++) {
        ULONG i=order[j];
        if (!(scan.present&(1u<<i))) goto done;
        ULONG64 average=0,peak=0;
        MediaTotals(client,a,b,i,&average,&peak);
        ULONG data=0;
        /* A large panel/video request
         * admitted in D3 must leave room for every later D0. */
        if (i<2 && ufsBus.known && !SharedMediaWord(i,average,peak,
                ioBus.ready?IoAll:IoDisk,&data)) goto done;
        if (!SharedMediaWord(i,average,peak,ioBus.physical,&data)) goto done;
        /* SH0+SH2 share VCD1.
         * Commit only the final member. All clients contribute their
         * current requests even when the initiating client retires. */
        BOOLEAN last=j+1==count || path[i].vcd!=path[order[j+1]].vcd;
        next[j]=(OP8_RPMH_CMD){path[i].addr,(data&~0x40000000u)|
            (last?0x40000000u:0u)};
        if ((data^scan.live[i])&~0x40000000u) changed=TRUE;
    }
    if (changed) {
        for (ULONG i=0;i<count;i++) if (!OtherTcsIdle(next[i].Addr)) {
            scan.result=OP8_RSC_BUSY;goto done;
        }
        scan.pending=TRUE;
#if defined(OP8_VCM_BW) && OP8_VCM_BW == 2
        if (vcm) {
            activeRsc.videoWait=0;
            RtlZeroMemory(activeRsc.videoStatus,sizeof(activeRsc.videoStatus));
        }
#endif
        scan.result=Op8RscScan(&activeRsc,next,count);
#if defined(OP8_VCM_BW) && OP8_VCM_BW == 2
        if (vcm) {
            /* Keep rise and release independent even for a short clip.
             * No extra register access and no dependency on the monitor tick. */
            if (a) RtlZeroMemory(vcmBus.ack,sizeof(vcmBus.ack));
            vcmBus.ack[0]=1;vcmBus.ack[1]=scan.attempts;
            ULONG *v=vcmBus.ack+(a?2:9);
            v[0]=scan.result;v[1]=activeRsc.videoWait;
            RtlCopyMemory(v+2,activeRsc.videoStatus,sizeof(activeRsc.videoStatus));
        }
#endif
        if (activeRsc.Broken || scan.result>=OP8_RSC_TIMEOUT) {
            railReady=FALSE;scan.ready=FALSE;goto done;
        }
        scan.pending=FALSE;
        if (scan.result!=OP8_RSC_OK) goto done;
        for (ULONG i=0;i<count;i++) {
            scan.live[order[i]]=next[i].Data;
            scan.submitted|=1u<<order[i];
        }
        scan.success++;
#if defined(OP8_VCM_BW) && OP8_VCM_BW == 2
        if (vcm) {
            ULONG *record=a?vcmBus.add:vcmBus.release;
            for (ULONG i=0;i<5;i++) record[i]=next[i].Data;
            if (a) {
                vcmBus.raised=KeQueryInterruptTime();
                vcmBus.dropped=0;
                RtlZeroMemory(vcmBus.release,sizeof(vcmBus.release));
            } else vcmBus.dropped=KeQueryInterruptTime();
        }
#endif
    }
    scan.result=OP8_RSC_OK;
    scan.a[client]=a;scan.b[client]=b;
    if (a || b) scan.consumers|=1u<<client;
    else scan.consumers&=~(1u<<client);
    if (client==TrafficPanel) {scan.ab=a;scan.ib=b;}
    ok=TRUE;
done:
    if (!ok) scan.refused++;
    EndActive();
    return ok;
}
#if defined(OP8_VCM_BW) && OP8_VCM_BW == 2
BOOLEAN Op8MediaBandwidth(ULONG client,ULONG64 a,ULONG64 b)
{
    return SubmitMedia(client,a,b,FALSE);
}
BOOLEAN Op8VcmBandwidth(BOOLEAN take)
{
    ULONG64 bps=take?OP8_VCM_UHD_BPS:0;
    return SubmitMedia(TrafficVed,bps,bps,TRUE);
}
#endif
#ifdef OP8_VCM_BW
/* One coherent snapshot even if a video closes
 * while the monitor is saving other registry values. Times in 100 ns.
 * Slot order MC0, SH0, MM2, MM3, ACV is the controller's commit order.
 * Stamp advances on each report, never accepted as proof by itself. */
#if OP8_VCM_BW == 2
VOID Op8VcmAckReport(ULONG *out)
{
    RtlZeroMemory(out,16*sizeof(*out));
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !InterlockedCompareExchange(&railEnabled,1,1))return;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    RtlCopyMemory(out,vcmBus.ack,sizeof(vcmBus.ack));
    KeReleaseMutex(&railLock,FALSE);
}
#endif
VOID Op8VcmBusReport(ULONG *out)
{
    RtlZeroMemory(out,OP8_VCM_REPORT_WORDS*sizeof(*out));
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !InterlockedCompareExchange(&railEnabled,1,1)) return;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    ULONG h[]={1,OP8_VCM_BW,VcmBusProfile(),scan.db,scan.present,scan.ready,
               scan.attempts,scan.success,scan.refused,scan.result,scan.consumers,scan.pending};
    ULONG64 at[]={KeQueryInterruptTime(),vcmBus.raised,vcmBus.dropped};
    RtlCopyMemory(out,h,sizeof(h));
    RtlCopyMemory(out+12,at,sizeof(at));
    static const UCHAR slots[]={0,1,5,6,4};
    for (ULONG i=0;i<5;i++) {
        if (!(scan.present&(1u<<slots[i]))) continue;
        out[18+i]=scan.base[slots[i]];
        out[23+i]=scan.live[slots[i]];
    }
    RtlCopyMemory(out+28,vcmBus.add,sizeof(vcmBus.add));
    RtlCopyMemory(out+33,vcmBus.release,sizeof(vcmBus.release));
    KeReleaseMutex(&railLock,FALSE);
}
#endif
VOID Op8ScanReport(ULONG *out)
{
    RtlZeroMemory(out,22*sizeof(*out));
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !InterlockedCompareExchange(&railEnabled,1,1)) return;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    ULONG header[]={1,scan.db,scan.ready,scan.pending,scan.attempts,scan.success,
        scan.refused,scan.result,(ULONG)scan.ab,(ULONG)(scan.ab>>32),(ULONG)scan.ib,(ULONG)(scan.ib>>32)};
    RtlCopyMemory(out,header,sizeof(header));
    RtlCopyMemory(out+12,scan.base,5*sizeof(ULONG));
    RtlCopyMemory(out+17,scan.live,5*sizeof(ULONG));
    KeReleaseMutex(&railLock,FALSE);
}

VOID Op8MediaReport(ULONG *out)
{
    RtlZeroMemory(out,22*sizeof(*out));
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !InterlockedCompareExchange(&railEnabled,1,1)) return;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    ULONG v[]={1,scan.present,scan.consumers,scan.lastClient,scan.lastCount,scan.result,
        scan.live[5],scan.live[6],scan.base[5],scan.base[6]};
    RtlCopyMemory(out,v,sizeof(v));
    for (ULONG i=0;i<3;i++) {
        ULONG c=i==0?TrafficRot:i==1?TrafficVed:TrafficPil;
        RtlCopyMemory(out+10+4*i,&scan.a[c],8);
        RtlCopyMemory(out+12+4*i,&scan.b[c],8);
    }
    KeReleaseMutex(&railLock,FALSE);
}
