/* 2026-12-14:
 * Firmware-held desktop. Resolve the live PoFx client's GCC requirements
 * using only PEP0 CM descriptors. An assignment is not a power grant.
 * Keep GPUCC and the actual hardware operations with their own providers. */
#if !defined(OP8_POFX_HOLD_WORKER) || !defined(OP8_NATIVE_QCOM2519) || defined(OP8_BOARD_SUPPLY) || defined(OP8_M1_PARENT)
#error Desktop GCC requires the no-vote native owner
#endif
enum { M1Address=0x0017d000 };
static LONG BclAtomic(volatile LONG *x){return InterlockedCompareExchange(x,0,0);}
#include "PEP_M1Assigned.inc"
enum { DeskGccNone,DeskGccIrqOnly,DeskGccAssigned,DeskGccConflict,DeskGccClosed };
static volatile LONG gccLayout,gccWriter,gccSeq,gccRecord[11];
static int DesktopIrqs(WDFCMRESLIST list,int raw)
{
    static const ULONG irq[]={538,540,539,541,37,161,421,64,65,613};
    if(!list || WdfCmResourceListGetCount(list)!=10)return 0;
    for(ULONG i=0;i<10;i++){
        PCM_PARTIAL_RESOURCE_DESCRIPTOR x=WdfCmResourceListGetDescriptor(list,i);
        if(!x || x->Type!=CmResourceTypeInterrupt || (raw && x->u.Interrupt.Vector!=irq[i]))return 0;
    }
    return 1;
}
static VOID DesktopGccPrepare(WDFCMRESLIST raw,WDFCMRESLIST tr)
{
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL)return;
    M1PrepareAssigned(raw,tr);
    LONG layout=BclAtomic(&m1Assigned)==1 ? DeskGccAssigned :
        DesktopIrqs(raw,1) && DesktopIrqs(tr,0) ? DeskGccIrqOnly : DeskGccConflict;
    if(InterlockedCompareExchange(&gccLayout,layout,DeskGccNone)!=DeskGccNone)
        InterlockedExchange(&gccLayout,DeskGccClosed);
}
static VOID DesktopGccStop(VOID)
{
    InterlockedExchange(&gccLayout,DeskGccClosed);
    InterlockedExchange(&m1Assigned,-1);
}
/* 2026-12-14: A final display idle
 * transition can supersede both queued jobs. Re-evaluate the same demand
 * as the power report without publishing another job or granting a vote. */
static int DesktopGccResolve(ULONG64 queued,const OP8_POWER_REPORT *report,LONG layout,ULONG *out)
{
    Op8Plan plan={0};
    ULONG required=0,assigned=0;
    ULONG veto=report->veto;
    if(!queued || queued!=report->demand || queued!=Op8DemandSnapshot() || !Op8ResolveDemand(queued,&plan))
        veto|=Op8DemandMoved;
    else{
        const ULONG ids[]={GpuSmmuClock,GpuCfgAhb,GfxMemnoc,GpuSnocDvm,DdrAxi,MmuTcu,GpuSmmuDomain};
        for(unsigned i=0;i<7;i++)if(plan.refs[ids[i]])required|=1u<<i;
    }
    if(layout==DeskGccAssigned && BclAtomic(&m1Assigned)==1 && m1Grant.count==7)assigned=127;
    if(required&~assigned)veto|=Op8NoBackend;
    if(layout==DeskGccConflict)veto|=Op8StateFault;
    if(BclAtomic(&gccLayout)!=layout)return 0;
    if(Op8DemandSnapshot()!=queued)veto|=Op8DemandMoved;
    const ULONG data[]={1,(ULONG)(queued>>32),required,assigned,required&~assigned,veto,
                        plan.refs[GpuSmmuClock],plan.refs[GpuSmmuDomain],plan.refs[MmuTcu],
                        plan.refs[CxDomain],plan.refs[GmuClock]};
    RtlCopyMemory(out,data,sizeof(data));
    return 1;
}
VOID Op8DesktopGccNow(const OP8_POWER_REPORT *report,ULONG *out)
{
    RtlZeroMemory(out,12*sizeof(*out));
    LONG layout=BclAtomic(&gccLayout);
    if(!report || report->version!=1 || layout==DeskGccNone || layout==DeskGccClosed)return;
    if(DesktopGccResolve(report->demand,report,layout,out)){
        out[11]=(ULONG)layout;
        if(BclAtomic(&gccLayout)!=layout || report->demand!=Op8DemandSnapshot())
            RtlZeroMemory(out,12*sizeof(*out));
    }
}
VOID Op8DesktopGccRun(ULONG64 queued,const OP8_POWER_REPORT *report)
{
    if(!report || report->version!=1 || KeGetCurrentIrql()!=PASSIVE_LEVEL ||
       InterlockedCompareExchange(&gccWriter,1,0))return;
    LONG layout=BclAtomic(&gccLayout);
    if(layout==DeskGccClosed || layout==DeskGccNone)goto done;
    ULONG data[11];
    if(!DesktopGccResolve(queued,report,layout,data))goto done;
    LONG seq=BclAtomic(&gccSeq);
    InterlockedExchange(&gccSeq,seq|1);
    for(unsigned i=0;i<11;i++)InterlockedExchange(gccRecord+i,(LONG)data[i]);
    InterlockedExchange(&gccSeq,(LONG)((ULONG)seq+2u));
done:
    InterlockedExchange(&gccWriter,0);
}
VOID Op8DesktopGccStatus(ULONG *out)
{
    RtlZeroMemory(out,24*sizeof(*out));
    LONG layout=BclAtomic(&gccLayout),seq=BclAtomic(&gccSeq);
    if(!layout || (seq&1))return;
    out[0]=1;out[1]=(ULONG)layout;
    if(layout==DeskGccClosed)return;
    ULONG info[12];
    Op8M1AssignedReport(info);
    for(unsigned i=0;i<10;i++)out[2+i]=info[i+2];
    for(unsigned i=0;i<11;i++)out[12+i]=(ULONG)BclAtomic(gccRecord+i);
    out[23]=(ULONG)seq/2;
    if(BclAtomic(&gccSeq)!=seq || BclAtomic(&gccLayout)!=layout ||
       (layout==DeskGccAssigned && info[1]!=1))RtlZeroMemory(out,24*sizeof(*out));
}
