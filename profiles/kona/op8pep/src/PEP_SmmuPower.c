/* SPDX-License-Identifier: MIT
 *
 * Only the four HLOS1 votes. No writes to an IOMMU, GPUCC or UFS.
 * TCU is a boot-storage parent and stays on, even when its PoFx client
 * is idle. A pre-existing UEFI vote remains the minimum for this boot.
 */
#include "op8pep.h"
#include "Op8Fabric.h"
#include "Op8Island.h"
#include "Op8MmuGate.h"
#include "Op8Handoff.h"
#include "Op8PlatformV1.h"
#include "Op8UfsDpm.h"
#include "Op8Exit.h"
#include "Op8DmaArrival.h"
#include <devpkey.h>
enum { MgClock, MgCfg, MgMem, MgDvm, MgDdr, MgTcu, MgGpuDomain, MgTcuDomain, MgCount };
static const ULONG words[MgCount]={0x17d000,0x171004,0x17100c,0x171018,0x171154,
                                    0x17d02c,0x17d03c,0x17d068};
#define VOTES ((1u<<MgClock)|(1u<<MgTcu)|(1u<<MgGpuDomain)|(1u<<MgTcuDomain))
#define ACTIVE 0x80000000u
static KMUTEX smLock;
static volatile LONG claimed,gmuPin,gxPin,videoPin;
/* A powered TCU is not proof that
 * qcsmmu still has the same live mapping. Protected by smLock. */
static ULONG64 videoOwner;
static BOOLEAN videoLost,appsD0;
static struct {
    PUCHAR map[MgCount];
    ULONG floor,own,d3,live,last,reason,changes,releases,kept,blocked,transfer;
    ULONG raw[MgCount];
    BOOLEAN started,fault,sleeping,rail;
    ULONG joined,entered,filteredDown,checks,badResume,restored,awake;
    ULONG tcuEdges,tcuChecks,tcuRecoveries,tcuFailed,tcuState;
    BOOLEAN tcuFixed;
    ULONG gateCycles,clockOff,domainOff,clockShared,domainShared;
    ULONG edgeClock,edgeGds,polls,restoreMask;
    ULONG64 generation,ticket[3];
    WDFDEVICE publisher;
#ifdef OP8_VCM_RATE_V2
    /* the VCM route has no lower driver
     * GateJoin. Track the device that established the SMMU votes separately
     * from gate tickets. No DMA, D3 or TCU transfer rights are implied. */
    WDFDEVICE vcmProvider;
#endif
    BOOLEAN restoreDebt;
} sm;
static ULONG Sample(ULONG r);
#include "PEP_MmuEdges.inc"
static VOID PcInit(VOID);
static VOID TcInit(VOID);
VOID Op8MmuInit(VOID) { KeInitializeMutex(&smLock,0);KeInitializeSpinLock(&mp.lock);PcInit();TcInit(); }
BOOLEAN Op8MmuBound(VOID) { return InterlockedCompareExchange(&claimed,0,0)!=0; }
static VOID EnterSm(VOID) { KeWaitForSingleObject(&smLock,Executive,KernelMode,FALSE,NULL); }
static VOID LeaveSm(VOID) { KeReleaseMutex(&smLock,FALSE); }
static VOID DropMaps(VOID)
{
    for (ULONG i=MgCount;i;i--) if (sm.map[i-1]) {
        MmUnmapIoSpace(sm.map[i-1],4);
        sm.map[i-1]=NULL;
    }
    InterlockedExchange(&claimed,0);
}
/* Validate all memory assignments
 * before PoFx registration. The first 18 retain their original order. */
BOOLEAN Op8MmuList(WDFCMRESLIST raw,WDFCMRESLIST tr)
{
    static const ULONG irq[]={538,540,539,541,37,161,421,64,65,613};
    if (!raw || !tr || KeGetCurrentIrql()!=PASSIVE_LEVEL ||
        !Op8RscAssigned(raw,tr)) return FALSE;
    for (ULONG i=0;i<18;i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR a=WdfCmResourceListGetDescriptor(raw,i);
        PCM_PARTIAL_RESOURCE_DESCRIPTOR b=WdfCmResourceListGetDescriptor(tr,i);
        if (!a || !b) return FALSE;
        if (i<10) {
            if (a->Type!=CmResourceTypeInterrupt || b->Type!=CmResourceTypeInterrupt ||
                a->u.Interrupt.Vector!=irq[i]) return FALSE;
            continue;
        }
        ULONG r=i-10;
        ULONG flags=(VOTES&(1u<<r))?CM_RESOURCE_MEMORY_READ_WRITE:CM_RESOURCE_MEMORY_READ_ONLY;
        if (a->Type!=CmResourceTypeMemory || b->Type!=CmResourceTypeMemory ||
            a->ShareDisposition!=CmResourceShareDeviceExclusive || b->ShareDisposition!=a->ShareDisposition ||
            a->Flags!=flags || b->Flags!=flags || a->u.Memory.Length!=4 || b->u.Memory.Length!=4 ||
            a->u.Memory.Start.QuadPart!=words[r] || b->u.Memory.Start.QuadPart!=words[r]) return FALSE;
    }
    return TRUE;
}
BOOLEAN Op8MmuGrant(WDFCMRESLIST raw,WDFCMRESLIST tr)
{
    if (!Op8MmuList(raw,tr)) return FALSE;
    EnterSm();
    if (claimed || sm.started) { LeaveSm();return FALSE; }
    for (ULONG i=0;i<MgCount;i++) {
        PHYSICAL_ADDRESS p;
        p.QuadPart=words[i];
        ULONG access=(VOTES&(1u<<i))?PAGE_READWRITE:PAGE_READONLY;
        sm.map[i]=(PUCHAR)MmMapIoSpaceEx(p,4,access|PAGE_NOCACHE);
        if (!sm.map[i]) { DropMaps();LeaveSm();return FALSE; }
    }
    InterlockedExchange(&claimed,1);
    LeaveSm();return TRUE;
}
static ULONG Sample(ULONG r)
{
    sm.last=r;
    return sm.raw[r]=READ_REGISTER_ULONG((volatile ULONG *)sm.map[r]);
}
/* Match ClockDxe's branch FSM,
 * which accepts 0 and 2 only. A transitioning clock is not ready. */
static BOOLEAN Halted(ULONG v) {return !(v&1u) && Op8BranchHalted(v);}
static BOOLEAN Running(ULONG v) {return !!(v&1u) && Op8BranchOn(v);}
static BOOLEAN Parents(VOID)
{
    for (ULONG i=MgCfg;i<=MgDvm;i++)
        if (!Running(Sample(i))) return FALSE;
    return TRUE;
}
static BOOLEAN VoteHeld(ULONG r,BOOLEAN enable)
{
    ULONG bit=1u<<r;
    if (!(VOTES&bit) || !claimed) return FALSE;
    BOOLEAN domain=r==MgGpuDomain || r==MgTcuDomain;
    ULONG v=Sample(r),desired=(ULONG)(enable!=domain);
    if (v==MAXULONG || (domain && (v&6u))) return FALSE;
    if (!enable && (!(sm.own&bit) || (sm.floor&bit) || r==MgTcu || r==MgTcuDomain))
        return FALSE;
    if ((v&1u)!=desired) {
        if (!enable && MpEnabled()) {
            if (!MpReleaseWord(r,v,(v&~1u)|desired)) return FALSE;
        } else WRITE_REGISTER_ULONG((volatile ULONG *)sm.map[r],(v&~1u)|desired);
        KeMemoryBarrier();
        KeStallExecutionProcessor(1);
        sm.changes++;
        if (enable) sm.own|=bit;
    }
    for (ULONG i=0;i<500;i++) {
        ULONG after=Sample(r);
        if (after==MAXULONG) break;
        /* On release other masters may keep the effective state active. */
        if ((after&1u)==desired && (!enable || (domain?!!(after&ACTIVE):Op8BranchOn(after)))) {
            if (!enable) { sm.own&=~bit;sm.releases++; }
            return TRUE;
        }
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}
/* The retained profile never grants a
 * direct TcuSet. All of its HLOS1 writes take this reference. */
static BOOLEAN Vote(ULONG r,BOOLEAN enable)
{
    if (!Op8ExitEnter()) return FALSE;
    BOOLEAN ok=VoteHeld(r,enable);
    Op8ExitLeave();
    return ok;
}
/* Re-establish a lost apps TCU request on
 * resume, independently of the GPU domain. The UFS boot disk, PCIe0 and
 * DSP clients may issue DMA in MMU0 F1, so F1 never grants a collapse. */
/* SM8250 does not report the apps TCU's domain in this word. read 1 (no vote, power bit
 * clear) and an idle vote on the clock while the boot disk ran through the TCU, and a vote waits for that bit without end in ClockDxe.
 * Op8MmuStart recognises such a TCU before any write. It is then only watched: a change of either word counts as not on. */
static BOOLEAN TcuFixed(ULONG domain,ULONG clock)
{
    return domain==1u && clock!=MAXULONG && !(clock&1u) && Op8BranchOn(clock);
}
static BOOLEAN TcuOn(VOID)
{
    ULONG domain=Sample(MgTcuDomain),clock=Sample(MgTcu);
    if (sm.tcuFixed) return TcuFixed(domain,clock);
    return (domain&(ACTIVE|7u))==ACTIVE && Running(clock);
}
#include "PEP_SmmuBcm.inc"
#include "PEP_TcuRequest.inc"
static BOOLEAN TcuEnsure(VOID)
{
    sm.tcuChecks++;
    /* Even if an early D0 restored
     * CLK_ENABLE, the rail and interconnect transaction is still due. */
    if (tcReq.debt && !TcRestore()) return FALSE;
    /* GCC may retain the APSS vote while
     * ARC or the DDR fabric has lost state. Join the wake batch first. */
    if (TcuOn()) return Op8ResumeFabric();
    if (sm.tcuFixed) {sm.tcuFailed++;sm.fault=TRUE;sm.reason=20;return FALSE;}
    if (g_Op8Features.ExitFence) {
        ULONG domain=Sample(MgTcuDomain);
        if (sm.fault || domain==MAXULONG || (domain&(ACTIVE|6u))!=ACTIVE) {
            sm.tcuFailed++;sm.fault=TRUE;sm.reason=16;return FALSE;
        }
    }
    if (!Op8ExitEnter()) return FALSE;
    /* Replay the ordered rail+bus set as
     * one transaction before marking the logical bus client active. */
    BOOLEAN ok=sm.rail && !Op8FabricFrozen() && Op8RestoreTcuFloor() &&
        (!g_Op8Features.ExitFence || TrafficUp(GateApps)) &&
        Vote(MgTcuDomain,TRUE) && Vote(MgTcu,TRUE) && TcuOn();
    Op8ExitLeave();
    if (!ok) {
        sm.tcuFailed++;sm.reason=2;sm.fault=TRUE;return FALSE;
    }
    sm.tcuRecoveries++;
    return TRUE;
}
static BOOLEAN GpuReadback(VOID);
/* A shared MMU1 clock can stay on after
 * our own vote has been withdrawn. Resume and teardown cancel all
 * delayed work before any new hardware transaction is admitted. */
enum { LateNone,LateHalt,LateBcm };
static struct {
    WDFTIMER timer;
    ULONG64 demand,gpu,mmu,due;
    ULONG phase,step,scheduled,stale,halted,retired,blocked,cycle;
} lateMmu;
static EVT_WDF_TIMER MmuRetry;
static VOID MmuRetry(WDFTIMER timer)
{
    UNREFERENCED_PARAMETER(timer);
    Op8QueueReconcile();
}
static VOID MmuDelayStart(WDFDEVICE device)
{
    if (!g_Op8Features.SmmuBcm || !device || lateMmu.timer) return;
    WDF_TIMER_CONFIG cfg;
    WDF_TIMER_CONFIG_INIT(&cfg,MmuRetry);
    cfg.AutomaticSerialization=FALSE;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);attr.ParentObject=device;
    WDFTIMER timer=NULL;
    if (NT_SUCCESS(WdfTimerCreate(&cfg,&attr,&timer))) lateMmu.timer=timer;
}
static VOID MmuDelayCancel(VOID)
{
    lateMmu.phase=LateNone;lateMmu.due=0;lateMmu.step=0;
    if (lateMmu.timer) WdfTimerStop(lateMmu.timer,FALSE);
}
static BOOLEAN Raise(VOID)
{
    MmuDelayCancel();
    /* Rebuild APSS bandwidth before
     * restoring the domain and opening the GPU SMMU clock. */
    if (g_Op8Features.ExitFence && sm.rail && !TcuEnsure()) return FALSE;
    if (!TrafficUp(GateApps) || !TrafficUp(GateMmu1)) return FALSE;
    if (!sm.rail && g_Op8Features.FabricVotes) {
        sm.rail=Op8FabricVote(RailSmmu,256,256,0);
        if (!sm.rail) { sm.reason=1;return FALSE; }
    }
    if (!TcuEnsure()) return FALSE;
    if (!Parents()) {sm.reason=3;return FALSE;}
    if (!Vote(MgGpuDomain,TRUE) || !Vote(MgClock,TRUE)) {sm.reason=4;return FALSE;}
    if (!GpuReadback()) return FALSE;
    sm.sleeping=FALSE;
    return TRUE;
}
/* This optional method is supplied by the same
 * boot as the grant. A missing or ambiguous reply keeps the full floor. */
static ULONG Lease(WDFDEVICE d)
{
    ULONG got=0,count=0,mask=0;
    OP8_ARGS it;
    UCHAR *buf=ExAllocatePool2(POOL_FLAG_NON_PAGED,256,OP8PEP_TAG);
    if (g_Op8Features.ExitFence) mask=MAXULONG;
    if (!buf) return mask;
    if (d && Op8AcpiEvaluate(d,'WO1M',buf,256,&got)==STATUS_SUCCESS && got<=256 &&
        Op8ArgsBegin(buf,got,&it,&count)==STATUS_SUCCESS && count==1) {
        const ACPI_METHOD_ARGUMENT UNALIGNED *a=Op8ArgsNext(&it);
        ULONG64 v=0;
        if (a && a->Type==ACPI_METHOD_ARGUMENT_INTEGER && it.Cur==it.End &&
            it.End==buf+got && (a->DataLength==4 || a->DataLength==8)) {
            RtlCopyMemory(&v,(const VOID *)a->Data,a->DataLength);
            if (v==0x4d314c00ULL || v==0x4d314c01ULL || v==0x4d314c03ULL) mask=(ULONG)v&3u;
        }
    }
    ExFreePoolWithTag(buf,OP8PEP_TAG);
    return mask;
}
/* Before registering PoFx, read only
 * the eight individual translated GCC words granted to this PDO.
 * The same checks run again after the normal mappings are acquired. */
BOOLEAN Op8CheckMmuExit(WDFDEVICE dev,WDFCMRESLIST tr)
{
    if (!dev || !tr || KeGetCurrentIrql()!=PASSIVE_LEVEL || !g_Op8Features.ExitFence ||
        (WdfCmResourceListGetCount(tr)!=19 && WdfCmResourceListGetCount(tr)!=19+UcWords &&
         WdfCmResourceListGetCount(tr)!=19+UcWords+PcWords)) return FALSE;
    ULONG lease=Lease(dev);
    if (lease==MAXULONG) return FALSE;
    for (ULONG pass=0;pass<2;pass++) {
        ULONG v[MgCount];
        for (ULONG i=0;i<MgCount;i++) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR r=WdfCmResourceListGetDescriptor(tr,i+10);
            if (!r || r->Type!=CmResourceTypeMemory || r->u.Memory.Length!=4 ||
                r->u.Memory.Start.QuadPart!=words[i]) return FALSE;
            PULONG reg=MmMapIoSpaceEx(r->u.Memory.Start,4,PAGE_READONLY|PAGE_NOCACHE);
            if (!reg) return FALSE;
            v[i]=READ_REGISTER_ULONG(reg);
            MmUnmapIoSpace(reg,4);
            if (v[i]==MAXULONG) return FALSE;
        }
        if (!Op8ExitLease(lease,Op8PairBits(v[MgTcu],v[MgTcuDomain]),
                Op8PairBits(v[MgClock],v[MgGpuDomain]),
                Op8ParentBits(v[MgCfg],v[MgMem],v[MgDvm],v[MgDdr]))) return FALSE;
        KeMemoryBarrier();
    }
    return TRUE;
}
VOID Op8MmuStart(VOID)
{
    if (!claimed || !g_Op8Features.SmmuVotes || !g_Op8Features.AcceptDevices ||
        KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    WDFDEVICE device=(WDFDEVICE)g_Op8PublishedDevice;
    ULONG lease=Lease(device);
    MmuDelayStart(device);
    OP8_TCU_EXIT primary,second;
    BOOLEAN handoff=Op8TcuExitRead(device,&primary) && Op8TcuExitRead(device,&second) &&
        RtlEqualMemory(&primary,&second,sizeof(primary));
    /* Pre-vote the DT configuration path.
     * A missing cache disables the loan, not the existing boot votes. */
    if (!g_Op8Features.SmmuBcm) (void)Op8TcuBusActivate();
    EnterSm();
    if (!claimed || sm.started) goto done;
    sm.started=TRUE;
    for (ULONG i=0;i<MgCount;i++) if (VOTES&(1u<<i)) {
        ULONG value=Sample(i);
        if (value==MAXULONG) {sm.reason=5;sm.fault=TRUE;goto done;}
        if (!!(value&1)!=(i==MgGpuDomain || i==MgTcuDomain)) sm.floor|=1u<<i;
    }
    sm.tcuFixed=TcuFixed(sm.raw[MgTcuDomain],sm.raw[MgTcu]);
    if (sm.floor&(1u<<MgClock)) sm.floor|=1u<<MgGpuDomain;
    /* Reject a changed vote set between
     * the two boot stages and PEP. Do not acquire a new lease by guess. */
    if (g_Op8Features.ExitFence && !Op8ExitLease(lease,
        Op8PairBits(Sample(MgTcu),Sample(MgTcuDomain)),
        Op8PairBits(Sample(MgClock),Sample(MgGpuDomain)),
        Op8ParentBits(Sample(MgCfg),Sample(MgMem),Sample(MgDvm),Sample(MgDdr)))) {
        sm.reason=15;sm.fault=TRUE;goto done;
    }
    TrafficStart();
    if (!Raise()) sm.fault=TRUE;
#ifdef OP8_VCM_RATE_V2
    if (device && device==g_Op8PublishedDevice && sm.rail && !sm.fault)
        sm.vcmProvider=device;
#endif
    if (!sm.fault && handoff) TcAttach(&primary);
    if (!sm.fault && sm.rail && lease && (sm.floor&(1u<<MgClock)) &&
             Running(Sample(MgClock)) && (Sample(MgGpuDomain)&(ACTIVE|7u))==ACTIVE) {
        sm.transfer=(1u<<MgClock)|((lease&2)?1u<<MgGpuDomain:0u);
        sm.own|=sm.transfer;
        sm.floor&=~sm.transfer;
    }
done:
    LeaveSm();
}
static BOOLEAN ReadyToRetire(VOID)
{
    return sm.joined==GateBoth && sm.entered==GateBoth &&
        sm.filteredDown==GateBoth && MpCheck(GateBoth,TRUE) && sm.publisher==g_Op8PublishedDevice &&
        sm.rail && g_Op8Registered && !g_Op8KernelMissing;
}
static BOOLEAN Quiet(VOID)
{
    if (!MpCheck(GateBoth,TRUE) || gmuPin || gxPin || (sm.d3&GateBoth)!=GateBoth || Op8SmmcState()!=OP8_SMMC_ACCEPTED || sm.fault ||
        !g_Op8PublishedDevice || !g_Op8Features.AcceptDevices) return FALSE;
    ULONG64 word=Op8DemandSnapshot();
    Op8Demand d=Op8DescribeDemand(word);
    if (!d.complete || (d.clients&(Op8GpuMmu|Op8Graphics))) return FALSE;
    return word==Op8DemandSnapshot();
}
static BOOLEAN MastersHeldLocked(ULONG64 generation);
static BOOLEAN MastersReservedLocked(VOID);
static BOOLEAN ResumeBeforeAccessLocked(VOID);
static BOOLEAN GateTarget(PDEVICE_OBJECT,ULONG);
static BOOLEAN ValidGate(PVOID,ULONG,ULONG64);
#include "PEP_AppsTcu.inc"
#include "PEP_Mmu1Sync.inc"
/* A deasserted vote can coexist with an
 * active clock. Record the physical result while the GCC page is
 * available. Never release a parent under a running GPU SMMU clock. */
enum { OffConfirmed,OffHeld,OffNewRequest,OffUncertain };
static ULONG WaitInactive(ULONG reg,ULONG64 retiring)
{
    BOOLEAN clock=reg==MgClock;
    for (ULONG us=0;us<500;us++) {
        if (!Quiet() || retiring!=Op8DemandSnapshot()) return OffNewRequest;
        ULONG v=Sample(reg);
        sm.polls++;
        if (clock) sm.edgeClock=v;
        else sm.edgeGds=v;
        if (v==MAXULONG || (clock ? (v&1u)!=0 : (v&7u)!=1u)) return OffUncertain;
        if (clock?Op8BranchHalted(v):!(v&ACTIVE)) return OffConfirmed;
        KeStallExecutionProcessor(1);
    }
    return OffHeld;
}
/* Queue at most three one-shots per
 * ownership epoch. Later real power notifications may still make
 * progress. A timer is never itself a clock-off acknowledgement. */
static VOID MmuDelay(ULONG phase,ULONG64 word)
{
    static const ULONG ms[]={1,8,32};
    if (!g_Op8Features.SmmuBcm) return;
    if (!lateMmu.phase) {
        lateMmu.gpu=sm.ticket[GateGpu];lateMmu.mmu=sm.ticket[GateMmu1];
        lateMmu.cycle=sm.gateCycles;lateMmu.demand=word;
        lateMmu.step=0;
    }
    lateMmu.phase=phase;lateMmu.due=0;
    if (lateMmu.timer && lateMmu.step<RTL_NUMBER_OF(ms)) {
        ULONG gap=ms[lateMmu.step++];
        lateMmu.scheduled++;
        lateMmu.due=KeQueryInterruptTime()+(ULONG64)gap*10000;
        WdfTimerStart(lateMmu.timer,WDF_REL_TIMEOUT_IN_MS(gap));
    }
}
static BOOLEAN FinishRetire(ULONG64 retiring,BOOLEAN afterClock)
{
    ULONG result;
    if (!afterClock) sm.clockOff++;
    if (!Quiet() || Op8DemandSnapshot()!=retiring) goto moved;
    if (!afterClock && (sm.own&(1u<<MgGpuDomain))) {
        ULONG clk=Sample(MgClock);
        if (clk==MAXULONG || ((clk&1u) || !Op8BranchHalted(clk)) || !Parents() ||
            !Quiet() || Op8DemandSnapshot()!=retiring) goto moved;
        if (!Vote(MgGpuDomain,FALSE)) {
            if (!MpCheck(GateBoth,TRUE)) goto moved;
            goto undo;
        }
        result=WaitInactive(MgGpuDomain,retiring);
        if (result==OffNewRequest) goto moved;
        if (result==OffUncertain) goto undo;
        if (result==OffConfirmed) sm.domainOff++;
        else sm.domainShared++;
    }
    if (!Quiet() || Op8DemandSnapshot()!=retiring) goto moved;
    /* A shared clock returned above. Only
     * release this route after observing an actual halt a second time. */
    if (traffic.live&GraphicsBus) {
        ULONG clk=Sample(MgClock);
        if (clk==MAXULONG || ((clk&1u) || !Op8BranchHalted(clk))) goto moved;
        if (!TrafficVote(GateMmu1,FALSE)) {
            if (traffic.unknown || sm.fault) goto undo;
            /* Only a known non-submission can be retried. Do not
             * repeat the domain operation after a busy BCM sender. */
            MmuDelay(LateBcm,retiring);
            return TRUE;
        }
        if (!Quiet() || retiring!=Op8DemandSnapshot()) {traffic.raced++;goto moved;}
    }
    if (lateMmu.phase) lateMmu.retired++;
    MmuDelayCancel();
    return TRUE;
moved:
    sm.blocked++;
    if (Raise()) { sm.reason=9;return TRUE; }
undo:
    sm.reason=6;
    sm.fault=TRUE;
    return Raise();
}
static BOOLEAN Retire(VOID)
{
    if (sm.sleeping || sm.restoreDebt || !ReadyToRetire() || !Quiet()) return TRUE;
    if (!Op8XoCurrent()) {sm.blocked++;return TRUE;}
    /* A vetoed MDSS edge cannot grant a GPU
     * retirement. Do not take the MDSS mutex under smLock. Both lower
     * filters publish the result of their own serialized D0Exit. */
    ULONG64 retiring=Op8DemandSnapshot();
    ULONG local=sm.own&((1u<<MgGpuDomain)|(1u<<MgClock));
    if (g_Op8Features.SmmuBcm && !(traffic.live&GraphicsBus)) {sm.kept++;return TRUE;}
    if (!local) { sm.kept++;return TRUE; }
    if (!sm.rail) { sm.blocked++;return TRUE; }
    if (!Parents() || retiring!=Op8DemandSnapshot() || !Quiet()) { sm.blocked++;return TRUE; }
    /* A positive acknowledgement from each
     * lower D0Entry is required even if the PEP notification restored it. */
    /* Without a clock transfer a parent vote is kept, even if it
     * was originally raised by this driver. */
    if (!(local&(1u<<MgClock))) {sm.kept++;return TRUE;}
    /* Do not convert a missing MMU
     * register clock or failed flush into a power transition. */
    if (!Op8LpiAcquire()) {sm.blocked++;return TRUE;}
    if (!GpuLastWrite(retiring)) {
        Op8LpiRelease();sm.kept++;return TRUE;
    }
    sm.restoreDebt=TRUE;sm.restoreMask=GateBoth;
    sm.sleeping=TRUE;sm.gateCycles++;
    sm.edgeClock=sm.edgeGds=MAXULONG;sm.polls=0;
    BOOLEAN removed=Vote(MgClock,FALSE);
    Op8LpiRelease();
    if (!removed) {
        if (!MpCheck(GateBoth,TRUE)) goto moved;
        goto undo;
    }
    ULONG result=WaitInactive(MgClock,retiring);
    if (result==OffNewRequest) goto moved;
    if (result==OffUncertain) goto undo;
    if (result==OffHeld) {
        sm.clockShared++;sm.kept++;
        MmuDelay(LateHalt,retiring);
        return TRUE;
    }
    return FinishRetire(retiring,FALSE);
moved:
    sm.blocked++;
    if (Raise()) {sm.reason=9;return TRUE;}
undo:
    sm.reason=6;sm.fault=TRUE;
    return Raise();
}
/* Resume only the unfinished suffix.
 * The earlier ID0 barrier is valid only until a new F/D-state,
 * device lifetime or owner change. No new GPU or SMMU reads here. */
static VOID MmuDelayRun(VOID)
{
    if (!lateMmu.phase) return;
    if (!claimed || !sm.started || sm.fault || !sm.sleeping || !sm.restoreDebt ||
        sm.restoreMask!=GateBoth || lateMmu.cycle!=sm.gateCycles ||
        sm.ticket[GateGpu]!=lateMmu.gpu || sm.ticket[GateMmu1]!=lateMmu.mmu ||
        (g_Op8Features.ExitFence && !sync1.armed) || !Quiet() || !ReadyToRetire() ||
        lateMmu.demand!=Op8DemandSnapshot() || sm.awake || tcReq.debt ||
        !(traffic.live&GraphicsBus) || traffic.unknown) {
        lateMmu.stale++;MmuDelayCancel();return;
    }
    if (lateMmu.due) {
        ULONG64 now=KeQueryInterruptTime();
        if (now<lateMmu.due) {
            if (lateMmu.timer) WdfTimerStart(lateMmu.timer,-(LONGLONG)(lateMmu.due-now));
            return;
        }
    }
    if (!Op8LpiAcquire()) {
        MmuDelay(lateMmu.phase,lateMmu.demand);return;
    }
    ULONG64 word=lateMmu.demand;
    ULONG phase=lateMmu.phase;
    ULONG clk=Sample(MgClock);
    KeMemoryBarrier();
    ULONG second=Sample(MgClock);
    sm.polls+=2;sm.edgeClock=second;
    if (clk==MAXULONG || second==MAXULONG || ((clk|second)&1u) ||
        !Parents() || Op8FabricFrozen() || !Op8XoCurrent() ||
        !Quiet() || word!=Op8DemandSnapshot()) {
        lateMmu.stale++;MmuDelayCancel();
        if (!Raise()) sm.fault=TRUE;
    } else if (!Halted(clk) || !Halted(second)) {
        lateMmu.blocked++;
        if (phase==LateBcm) {
            /* A clock reappeared after the domain vote changed.
             * Restore the whole chain rather than withdrawing bandwidth. */
            if (!Raise()) sm.fault=TRUE;
        } else MmuDelay(phase,word);
    } else {
        if (phase==LateHalt) lateMmu.halted++;
        if (!FinishRetire(word,phase==LateBcm)) sm.fault=TRUE;
    }
    Op8LpiRelease();
}
VOID Op8MmuLateReport(ULONG *out)
{
    EnterSm();
    ULONG v[]={1,lateMmu.timer!=NULL,lateMmu.phase,lateMmu.step,lateMmu.scheduled,
        lateMmu.stale,lateMmu.halted,lateMmu.retired,lateMmu.blocked,lateMmu.cycle};
    RtlCopyMemory(out,v,sizeof(v));
    LeaveSm();
}
BOOLEAN Op8MmuPower(ULONG device,DEVICE_POWER_STATE d,BOOLEAN complete,BOOLEAN system)
{
    if (!claimed) return TRUE;
    /* PoFx may deliver D0 before the
     * lower filter. Revoke the stale root admission before any rail
     * lookup. COMPLETE still has its own independent accounting. */
    if (d==PowerDeviceD0 && !complete && device<=GateMmu1) {
        if (KeGetCurrentIrql()==PASSIVE_LEVEL) Op8ExitWakeBus();
        else Op8TcuEarlyDemand();
    }
    if (device==GateApps) {
        if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
        EnterSm();
        BOOLEAN ok=ResumeBeforeAccessLocked() && claimed && sm.started && sm.rail;
        if (ok) {
            sm.tcuState=(ULONG)d|(complete?0x100:0)|(system?0x200:0);
            sm.tcuEdges++;
            if (d!=PowerDeviceD0 && videoPin) videoLost=TRUE;
            if (system || d!=PowerDeviceD3) tcu.down=0;
            ok=TcuInterruptLocked() && TcuEnsure();
        }
        LeaveSm();
        if (g_Op8Features.SmmuBcm) Op8StorageChanged();
        return ok;
    }
    if (device!=GateGpu && device!=GateMmu1) return TRUE;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    /* Stop the scheduler before the
     * D-IRP can remove QCDX clocks. The final vote still needs D0. */
    if (!complete && d!=PowerDeviceD0) Op8GmuPower(1u<<device,FALSE);
    BOOLEAN ok=TRUE;
    EnterSm();
    if (!claimed || !sm.started) goto done;
    ULONG bit=1u<<device;
    if (!ResumeBeforeAccessLocked() || !claimed || !sm.started || !TcuInterruptLocked()) {ok=FALSE;goto done;}
    if (!complete || system || d!=PowerDeviceD3) sm.d3&=~bit;
    /* A PoFx D3 pre-notification can
     * follow lower ExitD0. Only keep a matching in-flight exit. */
    if (system || d!=PowerDeviceD3 || (!complete && (!MpEnabled() || !MpCheck(bit,FALSE))))
        sm.filteredDown&=~bit;
    if (complete && d==PowerDeviceD3 && !system) sm.d3|=bit;
    if (!complete && d!=PowerDeviceD3 && sm.sleeping) ok=Raise();
    else if (complete && !system && d==PowerDeviceD3) ok=Retire();
    if (!ok) sm.fault=TRUE;
done:
    LeaveSm();
    if (complete && Op8HandoffActive()) Op8IslandChanged();
    else Op8StorageChanged();
    return ok;
}
VOID Op8MmuDemand(VOID)
{
    if (!claimed || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    EnterSm();
    if (claimed && sm.started) {
        Op8Demand d=Op8DescribeDemand(Op8DemandSnapshot());
        sm.live=d.clients;
        if (tcu.active && tcu.word==Op8DemandSnapshot() && d.complete && !d.clients) {
            LeaveSm();return;
        }
        if (MastersReservedLocked()) {
            if (d.complete && !d.clients) {LeaveSm();return;}
            if (!ResumeBeforeAccessLocked() || !claimed || !sm.started) {LeaveSm();return;}
            d=Op8DescribeDemand(Op8DemandSnapshot());
            sm.live=d.clients;
        }
        /* A second all-idle job may arrive
         * while the retained TCU vote is out. Do not let TcuEnsure
         * reopen one clock without completing the saved route epoch. */
        if (tcReq.debt && d.complete && !d.clients && routes.local &&
            routes.demand==Op8DemandSnapshot() && routes.wake==Op8LpiCheckEpoch() &&
            routes.key==Op8KeyToken() && Op8IpccHeld() && TcRetained(routes.local)) {
            LeaveSm();return;
        }
        if ((!d.complete || d.clients || tcReq.debt) && !ResumeBeforeAccessLocked()) {LeaveSm();return;}
        if (!TcuInterruptLocked() || (sm.rail && !TcuEnsure())) {LeaveSm();return;}
        if (sm.sleeping && (!d.complete || (d.clients&(Op8GpuMmu|Op8Graphics)))) {
            if (!Raise()) sm.fault=TRUE;
        } else if (!Retire()) sm.fault=TRUE;
    }
    LeaveSm();
}
static VOID UfsGccStopLocked(VOID);
static VOID PcStopLocked(VOID);
VOID Op8MmuStop(VOID)
{
    EnterSm();
    MmuDelayCancel();
    WDFTIMER pending=lateMmu.timer;lateMmu.timer=NULL;
    if (claimed && g_Op8Features.ExitFence && !ResumeBeforeAccessLocked()) sm.fault=TRUE;
    if (claimed && !g_Op8Features.ExitFence && !TrafficUp(GateApps)) sm.fault=TRUE;
    if (claimed && !TcuInterruptLocked()) sm.fault=TRUE;
    if (claimed && sm.sleeping && !Raise()) sm.fault=TRUE;
    TcDetach();
    PcStopLocked();
    UfsGccStopLocked();
    /* Leave active parent references in place for storage and an orderly restart. */
    UnbindRoutes();
    ForgetGpu(GateMmu1,0);ForgetGpu(GateGpu,0);
    for (ULONG r=0;r<=GateMmu1;r++) MpAttach(r,0);
#ifdef OP8_VCM_RATE_V2
    sm.vcmProvider=NULL;
#endif
    sm.publisher=NULL;sm.joined=sm.entered=sm.filteredDown=sm.awake=0;
    DropMaps();
    LeaveSm();
    if (pending) WdfTimerStop(pending,TRUE);
}
VOID Op8MmuReport(ULONG *out)
{
    EnterSm();
    ULONG v[SMMU_WORDS]={1,(ULONG)claimed,sm.started,sm.fault,sm.floor,sm.own,sm.d3,sm.live,
        sm.sleeping,sm.rail,sm.last,sm.reason,sm.changes,sm.releases,sm.kept,sm.blocked};
    RtlCopyMemory(v+16,sm.raw,sizeof(sm.raw));
    v[24]=sm.transfer;
    v[25]=sm.joined;v[26]=sm.entered;v[27]=sm.filteredDown;
    v[28]=sm.checks;v[29]=sm.badResume;v[30]=sm.restored;v[31]=sm.restoreDebt;
    RtlCopyMemory(out,v,sizeof(v));
    LeaveSm();
}
VOID Op8Mmu1GateReport(ULONG *out)
{
    EnterSm();
    ULONG data[10]={1,sm.gateCycles,sm.clockOff,sm.domainOff,sm.clockShared,sm.domainShared,
        sm.edgeClock,sm.edgeGds,sm.polls,sm.restoreMask};
    RtlCopyMemory(out,data,sizeof(data));LeaveSm();
}
VOID Op8TcuReport(ULONG *out)
{
    EnterSm();
    ULONG info[10]={1,sm.tcuEdges,sm.tcuChecks,sm.tcuRecoveries,sm.tcuFailed,
                    sm.tcuState|(sm.tcuFixed?0x1000u:0u),sm.raw[MgTcuDomain],sm.raw[MgTcu],sm.awake,(ULONG)gxPin};
    RtlCopyMemory(out,info,sizeof(info));
    LeaveSm();
}
BOOLEAN Op8MmuReady(VOID)
{
    EnterSm();
    BOOLEAN ready=claimed && sm.started && sm.awake==GateBoth && sm.rail && !sm.fault && !sm.sleeping && !sm.restoreDebt && !(sm.d3&5);
    LeaveSm();
    return ready;
}
/* Storage needs both the vote and effective state. */
BOOLEAN Op8MmuRetained(VOID)
{
    EnterSm();
    BOOLEAN held=claimed && sm.started && !sm.fault && Op8MmuEdgesDone() && ReadyToRetire() && Quiet() &&
        TcRetained(routes.local) && (!g_Op8Features.ExitFence || (routes.local && routes.epoch==routes.local &&
        routes.wake==Op8LpiCheckEpoch() && routes.key==Op8KeyToken() &&
        routes.demand==Op8DemandSnapshot() && !(traffic.live&AppsBus)));
    LeaveSm();
    return held;
}
/* Claim and retire share the same mutex.
 * No reverse acquisition of the GMU policy lock. A failed HFI transaction
 * retains the rail and clock reference even if the client closes. */
BOOLEAN Op8MmuPinGmu(BOOLEAN take)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    EnterSm();
    BOOLEAN ok=FALSE;
    if (take) {
        if (claimed && sm.started && sm.awake==GateBoth && sm.rail && !sm.fault && !sm.sleeping && !sm.restoreDebt && !(sm.d3&5) &&
            !gmuPin && Parents() && (Sample(MgGpuDomain)&(ACTIVE|7))==ACTIVE &&
            Running(Sample(MgClock))) {
            InterlockedExchange(&gmuPin,1);
            ok=TRUE;
        }
    } else ok=InterlockedExchange(&gmuPin,0)!=0;
    LeaveSm();
    return ok;
}
/* Protect the apps TCU for the entire
 * video session, including PIL and the final VCM teardown. */
BOOLEAN Op8VideoPinned(VOID) {return InterlockedCompareExchange(&videoPin,0,0)!=0;}
static BOOLEAN VideoPathLocked(VOID)
{
    return claimed && sm.started && sm.rail && !sm.fault &&
        sm.publisher && sm.publisher==g_Op8PublishedDevice &&
        tcu.owner && tcu.owner==sm.ticket[GateApps] && appsD0 &&
        tcu.entered && !tcu.down && !tcu.active && !tcu.epoch &&
        (!sm.tcuEdges || ((sm.tcuState&0x1ff)==(0x100|PowerDeviceD0))) &&
        !Op8FabricFrozen() && Op8SmmcState()==OP8_SMMC_ACCEPTED && TcuOn();
}
BOOLEAN Op8MmuVideoReady(VOID)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    EnterSm();
    BOOLEAN ok=videoPin && !videoLost && videoOwner==tcu.owner && VideoPathLocked();
    LeaveSm();return ok;
}
BOOLEAN Op8MmuVideoPin(BOOLEAN take)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    EnterSm();
    BOOLEAN ok=FALSE;
    if (take) {
        if (!videoPin && !MastersReservedLocked() && VideoPathLocked()) {
            InterlockedExchange(&videoPin,1);
            if (Op8FabricFrozen()) InterlockedExchange(&videoPin,0);
            else {videoOwner=tcu.owner;videoLost=FALSE;ok=TRUE;}
        }
    } else if (videoPin && !videoLost && videoOwner==tcu.owner) {
        videoOwner=0;
        InterlockedExchange(&videoPin,0);
        ok=TRUE;
    }
    LeaveSm();return ok;
}
/* RAM profile. The existing qcsmmu video
 * interface has already granted power and activated CB10. No SMMU register
 * writes and no synthetic PDO ticket. Any power-loss notification revokes
 * the lease; registration of the lower gate remains mutually exclusive. */
#ifdef OP8_VCM_RATE_V2
static BOOLEAN VcmPathLocked(VOID)
{
    return claimed && sm.started && sm.rail && !sm.fault && !sm.sleeping &&
           !sm.restoreDebt && sm.vcmProvider && sm.vcmProvider==g_Op8PublishedDevice &&
           (!sm.publisher || sm.publisher==sm.vcmProvider) &&
           (!sm.joined || sm.publisher==sm.vcmProvider) &&
           !tcu.owner && !tcu.down && !tcu.active && !tcu.epoch && !MastersReservedLocked() &&
           !g_Op8Features.TcuRetention && !g_Op8Features.ExitFence && !g_Op8Features.SleepTcs &&
           !g_Op8Features.DmaGuard && !g_Op8Features.RetainedLpi &&
           (!sm.tcuEdges || (sm.tcuState&0x1ff)==(0x100|PowerDeviceD0)) &&
           Op8SmmcState()==OP8_SMMC_ACCEPTED && !Op8FabricFrozen() && TcuOn();
}
BOOLEAN Op8VcmAlive(VOID)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL)return FALSE;
    EnterSm();
    BOOLEAN ok=videoPin==2 && !videoLost && VcmPathLocked();
    LeaveSm();return ok;
}
BOOLEAN Op8VcmHold(BOOLEAN take)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL)return FALSE;
    EnterSm();
    BOOLEAN ok=FALSE;
    if (take && !videoPin && VcmPathLocked()) {
        InterlockedExchange(&videoPin,2);
        if (Op8FabricFrozen())InterlockedExchange(&videoPin,0);
        else {videoLost=FALSE;ok=TRUE;}
    } else if (!take && videoPin==2 && !videoLost) {
        InterlockedExchange(&videoPin,0);ok=TRUE;
    }
    LeaveSm();return ok;
}
#endif
BOOLEAN Op8MmuGmuPinned(VOID)
{
    return InterlockedCompareExchange(&gmuPin,0,0)!=0;
}
BOOLEAN Op8GraphicsPinned(VOID)
{
    return Op8MmuGmuPinned() ||
           InterlockedCompareExchange(&gxPin,0,0)!=0;
}

/* PoFx notifies, the lower stack can actually
 * return a failed D0Entry to PnP. Keep access serialized with Retire. */
static BOOLEAN GateRole(ULONG r) { return r==GateGpu || r==GateMmu1 || r==GateApps; }
static BOOLEAN GateTarget(PDEVICE_OBJECT pdo,ULONG r)
{
    static const WCHAR apps[]=L"ACPI\\VEN_QCOM&DEV_2509&SUBSYS_MTP08250&REV_0002\\0";
    static const WCHAR mmu[]=L"ACPI\\VEN_QCOM&DEV_2509&SUBSYS_MTP08250&REV_0002\\1";
    for (ULONG i=0;i<2;i++) {
        WCHAR buf[128];
        DEVPROPTYPE type;
        ULONG size=0;
        NTSTATUS st=IoGetDevicePropertyData(pdo,i?&DEVPKEY_Device_InstanceId:&DEVPKEY_Device_Service,
            LOCALE_NEUTRAL,0,sizeof(buf),buf,&size,&type);
        if (st!=STATUS_SUCCESS || type!=DEVPROP_TYPE_STRING || size<4 || size>sizeof(buf) ||
            (size&1) || buf[size/2-1]) return FALSE;
        UNICODE_STRING value,expected;
        RtlInitUnicodeString(&value,buf);
        if (value.Length+sizeof(WCHAR)!=size) return FALSE;
        RtlInitUnicodeString(&expected,i?(r==GateGpu?L"ACPI\\QCOM253A\\0":r==GateApps?apps:mmu):
            (r==GateGpu?L"QCDX":L"qcsmmu"));
        if (RtlEqualUnicodeString(&value,&expected,TRUE)) continue;
        if (i!=1 || r==GateGpu) return FALSE;
        RtlInitUnicodeString(&expected,r==GateApps?L"ACPI\\QCOM2509\\0":L"ACPI\\QCOM2509\\1");
        if (!RtlEqualUnicodeString(&value,&expected,TRUE)) return FALSE;
    }
    return TRUE;
}
static BOOLEAN ValidGate(PVOID ctx,ULONG r,ULONG64 id)
{
    return GateRole(r) && ctx && ctx==sm.publisher && claimed && sm.started &&
           id && sm.ticket[r]==id && (r==GateApps?tcu.owner==id:!!(sm.joined&(1u<<r)));
}
static NTSTATUS GateJoin(PVOID ctx,PDEVICE_OBJECT pdo,ULONG r,ULONG64 *id)
{
    if (!ctx || !pdo || !GateRole(r) || !id || KeGetCurrentIrql()!=PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    *id=0;
    if (!GateTarget(pdo,r)) return STATUS_NO_SUCH_DEVICE;
    EnterSm();
    NTSTATUS st=STATUS_DEVICE_NOT_READY;
    ULONG bit=1u<<r;
    if (claimed && sm.started && !sm.fault && !sm.sleeping && sm.rail &&
        ctx==g_Op8PublishedDevice && (!sm.publisher || sm.publisher==ctx) &&
        !(sm.joined&bit) && !tcu.active && sm.generation!=MAXULONGLONG) {
        if (r==GateApps) {
            /* The decoder may observe MMU0
             * D0 without gaining the separate TcuPrepare rights. */
            if ((!g_Op8Features.VideoRate && !g_Op8Features.DmaGuard && (!g_Op8Features.TcuRetention ||
                !g_Op8Features.SleepTcs)) || videoPin || tcu.owner || !TcuOn()) {LeaveSm();return STATUS_DEVICE_NOT_READY;}
            sm.publisher=(WDFDEVICE)ctx;
            *id=tcu.owner=sm.ticket[r]=++sm.generation;
            MpAttach(r,*id);
            appsD0=FALSE;tcu.entered=tcu.down=0;
            LeaveSm();return STATUS_SUCCESS;
        }
        sm.publisher=(WDFDEVICE)ctx;
        sm.joined|=bit;
        sm.filteredDown&=~bit;sm.d3&=~bit;sm.entered&=~bit;
        *id=sm.ticket[r]=++sm.generation;
        MpAttach(r,*id);
        st=STATUS_SUCCESS;
    }
    LeaveSm();
    return st;
}
static BOOLEAN VerifyVotes(VOID)
{
    return Parents() && TcuOn() && (Sample(MgGpuDomain)&(ACTIVE|7))==ACTIVE &&
        Running(Sample(MgClock));
}
/* The native GPU owner borrows MMU1
 * in place, never its MMIO. Successful admission keeps smLock across
 * only the bounded CX/GX write and readback. No callbacks under this lock.
 * For an actual CX collapse, the independent lower stacks must already
 * have retired the GPU clock. A retained CX floor needs no such write. */
BOOLEAN Op8MmuGuardGpu(BOOLEAN gx,BOOLEAN on,BOOLEAN collapse)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    EnterSm();
    if (!claimed || !sm.started || !sm.rail || sm.fault || gmuPin || tcReq.debt ||
        sm.publisher!=g_Op8PublishedDevice || sm.joined!=GateBoth ||
        Op8FabricFrozen() || !Parents()) goto refused;
    if (gx) {
        if (on==!!gxPin || sm.sleeping || sm.restoreDebt || !VerifyVotes()) goto refused;
        if (on && (sm.awake!=GateBoth || (sm.d3&GateBoth))) goto refused;
    } else if (gxPin) goto refused;
    else if (on) {
        if (sm.awake!=GateBoth || sm.sleeping || sm.restoreDebt ||
            (sm.d3&GateBoth) || !VerifyVotes()) goto refused;
    } else if (collapse) {
        ULONG clk=Sample(MgClock);
        if (!sm.sleeping || !ReadyToRetire() || !Quiet() || clk==MAXULONG ||
            ((clk&1u) || !Op8BranchHalted(clk))) goto refused;
    }
    return TRUE;
refused:
    LeaveSm();
    return FALSE;
}
VOID Op8MmuCommitGpu(BOOLEAN gx,BOOLEAN on,BOOLEAN success,BOOLEAN uncertain)
{
    if (uncertain) {
        sm.reason=10;sm.fault=TRUE;
        if (gx) InterlockedExchange(&gxPin,1);
    } else if (gx && success) InterlockedExchange(&gxPin,on?1:0);
    LeaveSm();
}
/* This runs before QCDX has a PDO power
 * edge. Verify boot votes, without substituting for runtime GateEnter. */
BOOLEAN Op8MmuPrepared(VOID)
{
    EnterSm();
    BOOLEAN ok=claimed && sm.started && sm.rail && !sm.fault && !sm.sleeping &&
               !sm.restoreDebt && VerifyVotes();
    LeaveSm();
    return ok;
}
static NTSTATUS GateEnter(PVOID ctx,ULONG r,ULONG64 id)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    EnterSm();
    NTSTATUS st=STATUS_INVALID_DEVICE_STATE;
    if (ValidGate(ctx,r,id)) {
        ULONG bit=1u<<r;
        (void)MpLeft(r,id,FALSE);
        Op8ExitWakeBus();
        if (!ResumeBeforeAccessLocked() || !ValidGate(ctx,r,id) || !TcuInterruptLocked()) {
            LeaveSm();return STATUS_DEVICE_HARDWARE_ERROR;
        }
        if (r==GateApps) {
            tcu.down=0;
            tcu.entered=TcuEnsure() && TcuOn();
            appsD0=!!tcu.entered;
            st=tcu.entered?STATUS_SUCCESS:STATUS_DEVICE_HARDWARE_ERROR;
            LeaveSm();
            if (st==STATUS_SUCCESS && g_Op8Features.UfsBranch) Op8DmaAnnounce();
            return st;
        }
        sm.filteredDown&=~bit;sm.d3&=~bit;
        sm.checks++;
        BOOLEAN restore=sm.restoreDebt || sm.sleeping;
        BOOLEAN ok=(!sm.sleeping || Raise()) && VerifyVotes();
        if (!ok && restore) ok=Raise() && VerifyVotes();
        if (ok) {
            /* One D0Entry cannot attest to
             * the other lower stack. Both must observe restored votes. */
            sm.restoreMask&=~bit;
            if (restore && !sm.restoreMask) sm.restored++;
            sm.restoreDebt=sm.restoreMask!=0;
            sm.entered|=bit;sm.awake|=bit;
            st=STATUS_SUCCESS;
        } else {
            sm.fault=TRUE;sm.reason=7;sm.badResume++;
            st=STATUS_DEVICE_HARDWARE_ERROR;
        }
    }
    LeaveSm();
    if (st==STATUS_SUCCESS) Op8GmuPower(1u<<r,TRUE);
    return st;
}
static NTSTATUS GateLeave(PVOID ctx,ULONG r,ULONG64 id,BOOLEAN runtimeD3)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    EnterSm();
    NTSTATUS st=STATUS_INVALID_DEVICE_STATE;
    if (ValidGate(ctx,r,id)) {
        ULONG bit=1u<<r;
        if (r==GateApps) {
            appsD0=FALSE;
            if (videoPin) videoLost=TRUE;
            tcu.down=MpLeft(r,id,runtimeD3 && tcu.entered && !sm.fault);
            LeaveSm();
            if (g_Op8Features.SmmuBcm) Op8StorageChanged();
            return STATUS_SUCCESS;
        }
        LeaveSm();
        Op8GmuPower(bit,FALSE);
        EnterSm();
        if (!ValidGate(ctx,r,id)) {LeaveSm();return st;}
        if (MpLeft(r,id,runtimeD3 && (sm.awake&bit) && !sm.restoreDebt)) sm.filteredDown|=bit;
        else sm.filteredDown&=~bit;
        sm.awake&=~bit;
        st=STATUS_SUCCESS;
        /* Either lower client may be the
         * last one to publish its receipt. Require both D3 completions. */
        if (g_Op8Features.SmmuBcm && !sm.awake && !sm.restoreDebt &&
            ReadyToRetire() && !Retire()) st=STATUS_DEVICE_HARDWARE_ERROR;
    }
    LeaveSm();
    if (g_Op8Features.SmmuBcm) Op8StorageChanged();
    return st;
}
static VOID GateDrop(PVOID ctx,ULONG r,ULONG64 id,BOOLEAN gone)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    EnterSm();
    if (ValidGate(ctx,r,id)) {
        ULONG bit=1u<<r;
        MpAttach(r,0);
        /* Never run a GR0 readback
         * through a PDO that notified surprise removal. */
        if (gone && r==GateApps && (g_Op8Features.ExitFence || g_Op8Features.TcuRetention)) {
            /* Revoke without touching the
             * removed MMU. Never attempt GR0 readback after surprise. */
            appsD0=FALSE;sm.fault=TRUE;sm.reason=8;
            if (videoPin) videoLost=TRUE;
            UnbindRoutes();tcu.entered=tcu.down=0;tcu.owner=sm.ticket[r]=0;
            LeaveSm();Op8StorageChanged();return;
        }
        if (gone && r!=GateApps && g_Op8Features.ExitFence) {
            ForgetGpu(r,id);sm.fault=TRUE;sm.reason=8;
            sm.awake&=~bit;sm.filteredDown&=~bit;sm.joined&=~bit;
            sm.entered&=~bit;sm.d3&=~bit;sm.ticket[r]=0;
            LeaveSm();Op8GmuPower(bit,FALSE);return;
        }
        if (!ResumeBeforeAccessLocked() || !ValidGate(ctx,r,id)) {
            if (r==GateApps && routes.owner==id) UnbindRoutes();
            if (r!=GateApps) ForgetGpu(r,id);
            sm.fault=TRUE;sm.reason=12;LeaveSm();return;
        }
        (void)TcuInterruptLocked();
        if (r==GateApps) {
            appsD0=FALSE;
            if (videoPin) videoLost=TRUE;
            UnbindRoutes();
            tcu.entered=tcu.down=0;tcu.owner=sm.ticket[r]=0;
            if (gone) {sm.fault=TRUE;sm.reason=8;}
            LeaveSm();return;
        }
        LeaveSm();
        Op8GmuPower(bit,FALSE);
        EnterSm();
        if (!ValidGate(ctx,r,id)) {LeaveSm();return;}
        /* Finish normal return while both
         * resources still have a valid PnP owner and ticket. */
        if (!gone && sm.sleeping && !Raise()) sm.fault=TRUE;
        ForgetGpu(r,id);
        sm.awake&=~bit;
        sm.filteredDown&=~bit;sm.joined&=~bit;sm.entered&=~bit;sm.d3&=~bit;
        sm.ticket[r]=0;
        if (gone) { sm.fault=TRUE;sm.reason=8; }
    }
    LeaveSm();
}
static VOID GateReference(PVOID ctx) { WdfObjectReference((WDFDEVICE)ctx); }
static VOID GateDereference(PVOID ctx) { WdfObjectDereference((WDFDEVICE)ctx); }
NTSTATUS Op8MmuGatePublish(WDFDEVICE device)
{
    OP8_MMU_GATE v={0};
    v.header.Size=sizeof(v);v.header.Version=1;v.header.Context=device;
    v.header.InterfaceReference=GateReference;v.header.InterfaceDereference=GateDereference;
    v.join=GateJoin;v.enter=GateEnter;v.leave=GateLeave;v.drop=GateDrop;
    WDF_QUERY_INTERFACE_CONFIG cfg;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&cfg,&v.header,&Op8MmuGateGuid,NULL);
    NTSTATUS st=WdfDeviceAddQueryInterface(device,&cfg);
    if (st==STATUS_SUCCESS) st=MpPublish(device,&v.header);
    if (st!=STATUS_SUCCESS || (!g_Op8Features.TcuRetention && !g_Op8Features.ExitFence && !g_Op8Features.VoicePath)) return st;
    OP8_TCU_OBSERVER obs={0};
    obs.header.Size=sizeof(obs);obs.header.Version=1;obs.header.Context=device;
    obs.header.InterfaceReference=GateReference;obs.header.InterfaceDereference=GateDereference;
    obs.bind=BindRoutes;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&cfg,&obs.header,&Op8TcuObserverGuid,NULL);
    st=WdfDeviceAddQueryInterface(device,&cfg);
    if (st!=STATUS_SUCCESS || !g_Op8Features.ExitFence) return st;
    OP8_GPU_OBSERVER gpu={0};
    gpu.header=obs.header;gpu.header.Size=sizeof(gpu);
    gpu.bind=BindGpu;gpu.lost=GpuLost;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&cfg,&gpu.header,&Op8GpuObserverGuid,NULL);
    return WdfDeviceAddQueryInterface(device,&cfg);
}

#include "PEP_DmaMasters.inc"
static BOOLEAN MastersHeldLocked(ULONG64 generation)
{
    return generation && generation==dma.reservation && MastersQuiet();
}
static BOOLEAN MastersReservedLocked(VOID) {return dma.reservation!=0;}
