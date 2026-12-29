/* SPDX-License-Identifier: MIT
 *
 * Kona runtime-only retained collapse. Lower GPU filter brackets the interval
 * after the adapter powers down and before it resumes. Never infer that
 * interval from brightness, an idle overlay, a blank frame or screen policy.
 * Keep MDSS clock votes separate from the panel state.
 */
#include "op8pep.h"
#include "Op8KonaPort.h"
#include "Op8Mdss.h"
#include "Op8Fabric.h"
#include "Op8MdssLink.h"
#include <devpkey.h>

enum {
    Gdsc=0x3000, Collapse=1, Hardware=2, Override=4, Retain=1u<<11,
    Ahb=0x2080, NonGdsc=0x4004, Mdp=0x200c, Rot=0x2014, Lut=0x201c,
    Vsync=0x2024, MdpCmd=0x20c8, RotCmd=0x20e0,
    HaltReq=0x208, HaltAck=0x20c, ClockMask=0x371f
};
#define HIGH_BIT 0x80000000u
#define MDSS_SKIP ((NTSTATUS)0x40000001L)
enum {
    MdIdle, MdReady, MdPrepare, MdDrain, MdCollapse, MdOff, MdRestore, MdFault
};
enum {
    NoIssue, NoGrant, NoRail, NoTransition, Thermal, BusOff, NotSoftware,
    NoClocks, HaltConflict, HaltTimeout, DemandMoved, BranchTimeout,
    DownTimeout, UpTimeout, LostContext, Released, NotTarget, HaltRelease,
    BusyClient, NotExclusive
};
enum {
    Version, Phase, Reason, Attempts, Downs, Ups, Rollbacks, Skips, Before,
    After, RtAck, RotAck, Branches, LastStep, LastValue, TemperatureVeto,
    PowerEdge, SeqLow, SeqHigh, Faults, LastLatencyUs, LastGcc, LastDisplay, HaltPending
};
C_ASSERT(HaltPending+1==OP8_MDSS_RECORD_WORDS);
static const ULONG gates[]={Mdp,Rot,Lut,Vsync};
static const ULONG sinkMask[]={0x31,0x11};
typedef struct {
    WDFDEVICE pep;
    ULONG64 id,lastEdge,ab[12],ib[12];
    ULONG busClients;
    PUCHAR cc, vbif[2], gcc, pll0;
    ULONG root[2],bootRoot[2],hz[12],rateMask,mmcxLevel,rateCommits,deferredDrops;
    ULONG original, cfg[2], savedMask, undoMask, haltMask, clients, initialHw;
    BOOLEAN restore, broken;
    ULONG rotOriginal,rotLast;
} MDSS;
static MDSS m;
static KMUTEX mutex;
static volatile LONG bound;
static volatile LONG64 edge,session;
static ULONG64 serial;
static ULONG logData[OP8_MDSS_RECORD_WORDS];
#define REC(i) logData[i]
static VOID LockMd(VOID) { KeWaitForSingleObject(&mutex,Executive,KernelMode,FALSE,NULL); }
static VOID UnlockMd(VOID) { KeReleaseMutex(&mutex,FALSE); }
static ULONG64 EdgeNow(VOID) { return (ULONG64)InterlockedCompareExchange64(&edge,0,0); }
VOID Op8MdssPowerEdge(DEVICE_POWER_STATE target,BOOLEAN completed,BOOLEAN system)
{
    LONG64 old=InterlockedCompareExchange64(&edge,0,0);
    for (;;) {
        ULONG64 next=(((ULONG64)old>>32)+1)<<32;
        next|=(ULONG)target|(completed?0x100u:0u)|(system?0x200u:0u);
        LONG64 seen=InterlockedCompareExchange64(&edge,(LONG64)next,old);
        if (seen==old) return;
        old=seen;
    }
}
BOOLEAN Op8MdssBound(VOID) { return InterlockedCompareExchange(&bound,0,0)!=0; }
VOID Op8MdssInitialize(VOID)
{
    KeInitializeMutex(&mutex,0);
    Op8MdssPerfInit();
    REC(Version)=1;
}
VOID Op8MdssReport(ULONG *out)
{
    LockMd();
    REC(PowerEdge)=(ULONG)EdgeNow();
    REC(HaltPending)=m.haltMask;
    REC(LastDisplay)=m.clients;
    RtlCopyMemory(out,logData,sizeof(logData));
    UnlockMd();
}
static PUCHAR Map(ULONG address,ULONG len,ULONG prot)
{
    PHYSICAL_ADDRESS a;
    a.QuadPart=address;
    return (PUCHAR)MmMapIoSpaceEx(a,len,prot|PAGE_NOCACHE);
}
ULONG64 Op8MdssSession(VOID) { return (ULONG64)InterlockedCompareExchange64(&session,0,0); }
static VOID Unmap(VOID)
{
    InterlockedExchange64(&session,0);
    if (m.pll0) MmUnmapIoSpace(m.pll0,0x1000);
    if (m.cc) MmUnmapIoSpace(m.cc,0x4000);
    for (ULONG i=0;i<2;i++) if (m.vbif[i]) MmUnmapIoSpace(m.vbif[i],0x1000);
    if (m.gcc) MmUnmapIoSpace(m.gcc,0x1000);
    RtlZeroMemory(&m,sizeof(m));
    InterlockedExchange(&bound,0);
}
static ULONG Read(PUCHAR base,ULONG off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(base+off));
}
static ULONG Cc(ULONG off) { return Read(m.cc,off-0x1000); }
static VOID Write(PUCHAR base,ULONG off,ULONG value)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(base+off),value);
    KeMemoryBarrier();
}
static BOOLEAN Poll(ULONG reg,ULONG mask,ULONG value)
{
    REC(LastStep)=reg;
    for (ULONG retry=0;retry<500;retry++) {
        ULONG v=REC(LastValue)=Cc(reg);
        if (v==MAXULONG) return FALSE;
        if ((v&mask)==value) return TRUE;
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}
static BOOLEAN Change(ULONG reg,ULONG mask,ULONG value)
{
    ULONG old=Cc(reg);
    if (old==MAXULONG || (reg==Gdsc && (old&Override))) return FALSE;
    if ((old&mask)!=value) {
        Write(m.cc,reg-0x1000,(old&~mask)|value);
        KeStallExecutionProcessor(1);
    }
    return Poll(reg,mask,value);
}
static BOOLEAN ParentLive(VOID)
{
    /* Same GCC page as RotPrepare. AHB, XO, HF and SF belong to the
     * platform. No clock-source, bandwidth or PLL vote is removed here. */
    static const ULONG cbcr[]={0xc,0x44,0x34,0x38};
    for (ULONG i=0;i<RTL_NUMBER_OF(cbcr);i++) {
        ULONG word=REC(LastGcc)=Read(m.gcc,cbcr[i]);
        REC(LastStep)=0x10b000+cbcr[i];
        if ((word&(HIGH_BIT|1u))!=1u) return FALSE;
    }
    return TRUE;
}
static BOOLEAN Rail(VOID)
{
    ULONG value=0;
    return Op8MmcxRead(0,&value) && value==128;
}
static BOOLEAN Current(ULONG64 power,ULONG64 demand)
{
    return power==EdgeNow() && demand==Op8DemandSnapshot() &&
        m.pep==g_Op8PublishedDevice && g_Op8Features.AcceptDevices &&
        g_Op8Registered && !g_Op8KernelMissing && Op8SmmcState()==OP8_SMMC_ACCEPTED;
}
static BOOLEAN ReleaseHalt(ULONG i)
{
    ULONG bit=1u<<i;
    if (!(m.haltMask&bit)) return TRUE;
    Write(m.vbif[i],HaltReq,0);
    for (ULONG n=0;n<200;n++) {
        ULONG ack=Read(m.vbif[i],HaltAck);
        if (Read(m.vbif[i],HaltReq)==0 && !(ack&1u)) {
            m.haltMask&=~bit;
            return TRUE;
        }
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}
static ULONG Drain(ULONG i,ULONG64 power,ULONG64 demand)
{
    PUCHAR v=m.vbif[i];
    if (Read(v,HaltReq)!=0 || (Read(v,HaltAck)&1u)) return HaltConflict;
    if (!Current(power,demand)) return DemandMoved;
    m.haltMask|=1u<<i;
    Write(v,HaltReq,1);
    ULONG why=HaltTimeout;
    for (ULONG n=0;n<40;n++) {
        ULONG a=REC(RtAck+i)=Read(v,HaltAck);
        if (!Current(power,demand)) { why=DemandMoved;break; }
        if (a==MAXULONG || Read(v,HaltReq)!=1) break;
        if ((a&sinkMask[i])==sinkMask[i]) { why=NoIssue;break; }
        KeStallExecutionProcessor(50);
        KeStallExecutionProcessor(50);
    }
    if (!ReleaseHalt(i)) return HaltRelease;
    return why;
}
/* Kona GxMD set 1 index 0 is
 * an explicit ON override. A passive monitor sample is not a release.
 * Respect late votes and re-evaluate just before asserting collapse. */
static BOOLEAN DisplayReleased(VOID)
{
    return !m.clients && !m.rateMask && !m.busClients && !Op8VideoPinned() && !Op8MdssPerfBusy() && !Op8GraphicsPinned();
}
static BOOLEAN PllReady(VOID)
{
    ULONG mode=Cc(0x1000);
    return mode!=MAXULONG && (mode&HIGH_BIT)!=0;
}
static NTSTATUS Fail(ULONG why);
#include "PEP_MdssRates.inc"
static BOOLEAN RestoreAutonomy(VOID)
{
    return Change(Gdsc,Hardware,m.initialHw);
}
/* A live adapter can request a
 * software-on override. Release returns policy to the prior owner. Only
 * the paired adapter D3 path may physically collapse the shared domain. */
static BOOLEAN LockedOverride(OP8_OWNED *o,ULONG c,ULONG index,ULONG64 generation)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || c>=12 || index>1 || !o || o->Index) return FALSE;
    BOOLEAN ok=FALSE;
    ULONG bit=1u<<c;
    ULONG64 power=EdgeNow();
    if (!m.id || m.id!=generation || m.broken || m.restore || !o->Registered || !m.pep ||
        m.pep!=g_Op8PublishedDevice || !g_Op8Features.AcceptDevices ||
        !g_Op8Registered || g_Op8KernelMissing) goto done;
    if (index==1 && !(m.clients&bit)) { ok=TRUE;goto done; }
    /* Allow the last release from
     * QCDX during its down IRP, but never grant a new override there. */
    if ((ULONG)power!=0 && ((ULONG)power&0xff)!=PowerDeviceD0 &&
        !(index==1 && (ULONG)power==PowerDeviceD3)) goto done;
    if (!Rail() || !ParentLive()) goto done;
    if (index==0) {
        Op8ThermalRecord t;
        Op8IslandThermal(&t);
        if (t.veto || !PllReady()) goto done;
        ULONG raw=Cc(Gdsc);
        if (raw==MAXULONG || (raw&(Collapse|Override))) goto done;
        if (!m.clients) {
            m.initialHw=raw&Hardware;
            if (!Change(Gdsc,Hardware,0) || !Poll(Gdsc,HIGH_BIT|Hardware|Collapse,HIGH_BIT) ||
                power!=EdgeNow() || !o->Registered) {
                if (!RestoreAutonomy()) (void)Fail(UpTimeout);
                goto done;
            }
        } else if ((raw&(HIGH_BIT|Hardware))!=HIGH_BIT) goto done;
        m.clients|=bit;
    } else {
        /* Retry a busy MMCX downvote
         * while software still holds the display island on. */
        if ((m.rateMask&bit) || (m.clients==bit && !ReturnRates())) goto done;
        if (m.clients==bit && !RestoreAutonomy()) {
            if (!Change(Gdsc,Hardware,0)) (void)Fail(UpTimeout);
            goto done;
        }
        m.clients&=~bit;
    }
    ok=TRUE;
done:
    return ok;
}
/* The request's generation and override,
 * rate and RESET(0) form one transaction. Never switch clocks while
 * the hardware still owns automatic power collapse. */
BOOLEAN Op8MdssTransition(OP8_OWNED *o,ULONG c,ULONG64 generation,OP8_MD_VOTE *v)
{
    if (!v || !o || o->Index || c>=12 || c==1 || c==5 ||
        (c==TrafficVed && (v->resetZero || v->override || v->clock || !(v->hasAvg || v->hasPeak))) ||
        KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    if (v->clock && !g_Op8Features.DisplayRate)
        return !v->override && c==3 && Op8MdssRotRate(o,v->index,generation);
    if (!Op8ExitEnter()) return FALSE;
    LockMd();
    BOOLEAN ok=FALSE;
    ULONG64 power=EdgeNow(),demand=Op8DemandSnapshot();
    BOOLEAN held=!!(m.clients&(1u<<c)),added=FALSE;
    BOOLEAN bus=v->hasAvg || v->hasPeak,raised=FALSE;
    ULONG64 ab=v->hasAvg?v->average:m.ab[c],ib=v->hasPeak?v->peak:m.ib[c];
    ULONG64 highAb=max(m.ab[c],ab),highIb=max(m.ib[c],ib);
    ULONG old=m.hz[c];
    if (m.id!=generation || !generation || !o->Registered || m.broken || m.restore) goto done;
    /* Raise before accepting a new clock.
     * Retain the stronger vector until all changes and edge checks pass. */
    if (bus) {
        if ((c!=TrafficPanel && c!=TrafficRot && c!=TrafficVed) || !g_Op8Features.DisplayBcm || !Current(power,demand) || !Rail() ||
            ((ab || ib) && (ULONG)power && ((ULONG)power&0xff)!=PowerDeviceD0) ||
            ((ab || ib) && v->override && v->release)) goto done;
        if (!Op8MediaBandwidth(c,highAb,highIb)) goto done;
        raised=highAb!=m.ab[c] || highIb!=m.ib[c];
        if (!Current(power,demand) || !o->Registered) goto done;
    }
    if (v->override && v->release) {
        if (v->clock && v->hz) goto done;
        if (old && !ClockVote(o,c,0,power,demand)) goto done;
        if (!LockedOverride(o,c,1,generation)) {
            if (old && !ClockVote(NULL,c,old,0,0)) (void)Fail(LostContext);
            goto done;
        }
        if (old && !v->clock) {v->clock=TRUE;v->index=c==3?5:9;}
        ok=TRUE;goto commit;
    }
    if (v->override) {
        if (!LockedOverride(o,c,0,generation)) goto done;
        added=!held;
    }
    if (v->clock) {
        if ((v->hz && (ULONG)power && ((ULONG)power&0xff)!=PowerDeviceD0) ||
            !ClockVote(o,c,v->hz,power,demand)) {
            if (added && !m.broken && !LockedOverride(o,c,1,generation)) (void)Fail(LostContext);
            goto done;
        }
    }
    ok=TRUE;
commit:
    if (bus) {
        if (!Current(power,demand) || !o->Registered ||
            ((ab!=highAb || ib!=highIb) && !Op8MediaBandwidth(c,ab,ib))) {
            /* Acknowledge no mixed request
             * and never lower the high vector on an uncertain clock. */
            if (v->clock || v->override) (void)Fail(LostContext);
            ok=FALSE;goto done;
        }
        m.ab[c]=ab;m.ib[c]=ib;
        if (ab || ib) m.busClients|=1u<<c;
        else m.busClients&=~(1u<<c);
    }
done:
    if (!ok && raised && !m.broken && !Op8MediaBandwidth(c,m.ab[c],m.ib[c])) (void)Fail(NoRail);
    UnlockMd();
    Op8ExitLeave();
    return ok;
}
/* ROTATOR set 2. and show
 * 0x001 (XO) and 0x403 (PLL1/2). MDP is not reparented. Only accept
 * this pair when the original MDP selection and MMCX floor are live. */
static BOOLEAN RotSetting(ULONG from,ULONG to)
{
    if (!Poll(RotCmd,HIGH_BIT|1,0) || !Poll(Rot,HIGH_BIT|1,1) ||
        !Poll(RotCmd+4,ClockMask,from) || !PllReady()) return FALSE;
    if (from==to) return TRUE;
    if (!Change(RotCmd+4,ClockMask,to)) return FALSE;
    ULONG cmd=Cc(RotCmd);
    if (cmd==MAXULONG || (cmd&(HIGH_BIT|1))) return FALSE;
    Write(m.cc,RotCmd-0x1000,cmd|1);
    return Poll(RotCmd,HIGH_BIT|1,0) && Poll(RotCmd+4,ClockMask,to) &&
           Poll(Rot,HIGH_BIT|1,1);
}
BOOLEAN Op8MdssRotRate(OP8_OWNED *o,ULONG index,ULONG64 generation)
{
    if (!o || o->Index || KeGetCurrentIrql()!=PASSIVE_LEVEL || (index!=2 && index!=4))
        return FALSE;
    if (!Op8ExitEnter()) return FALSE;
    LockMd();
    BOOLEAN ok=FALSE;
    ULONG target=index==2?0x403u:1u;
    ULONG64 power=EdgeNow(),demand=Op8DemandSnapshot();
    Op8ThermalRecord t;
    Op8IslandThermal(&t);
    if (!m.id || m.id!=generation || m.broken || m.restore || !o->Registered ||
        !Current(power,demand) || Op8FabricFrozen() || !Rail() ||
        ((ULONG)power && ((ULONG)power&0xff)!=PowerDeviceD0) || !ParentLive() ||
        !Poll(Gdsc,HIGH_BIT|Collapse|Override,HIGH_BIT) || !PllReady() ||
        !Poll(MdpCmd,HIGH_BIT|1,0) || !Poll(MdpCmd+4,ClockMask,0x403u) ||
        !Poll(Mdp,HIGH_BIT|1,1) || !Poll(RotCmd,HIGH_BIT|1,0)) goto done;
    ULONG v=Cc(RotCmd+4),from=v&ClockMask;
    if (v==MAXULONG || (from!=1 && from!=0x403u) ||
        (m.rotLast && m.rotLast!=from) || !Poll(Rot,HIGH_BIT|1,1)) goto done;
    if (from!=target) {
        /* Only the adapter's own explicit software override permits
         * changing a running root. No OPP inference from a blank screen. */
        if (!(m.clients&(1u<<3)) || (Cc(Gdsc)&Hardware) || t.veto ||
            !Current(power,demand)) goto done;
        if (!RotSetting(from,target)) {
            (void)Fail(BranchTimeout);goto done;
        }
        if (!Current(power,demand) || !o->Registered) {
            if (!RotSetting(target,from)) (void)Fail(LostContext);
            goto done;
        }
        if (!m.rotOriginal) m.rotOriginal=from;
        m.rotLast=target;
    }
    ok=TRUE;
done:
    UnlockMd();
    Op8ExitLeave();
    return ok;
}
static BOOLEAN SaveClocks(VOID)
{
    ULONG cmd[2]={MdpCmd,RotCmd};
    if (!Poll(Ahb,HIGH_BIT|1u,1u) || !Poll(NonGdsc,HIGH_BIT|1u,1u))
        return FALSE;
    for (ULONG i=0;i<2;i++) {
        if (!Poll(cmd[i],1,0)) return FALSE;
        ULONG raw=Cc(cmd[i]+4);
        if (raw==MAXULONG) return FALSE;
        m.cfg[i]=raw&ClockMask;
        if ((m.cfg[i]!=0x403u && !(i==1 && m.cfg[i]==1 && (m.rotLast==1 || m.bootRoot[1]==1))) ||
            (i==1 && m.rotLast && m.cfg[i]!=m.rotLast) || !PllReady()) return FALSE;
    }
    m.savedMask=0;
    for (ULONG i=0;i<RTL_NUMBER_OF(gates);i++) {
        ULONG v=Cc(gates[i]);
        if (v==MAXULONG) return FALSE;
        if (v&1) m.savedMask|=1u<<i;
    }
    REC(Branches)=m.savedMask;
    return (m.savedMask&3)==3;
}
static BOOLEAN GateClocks(VOID)
{
    for (ULONG j=RTL_NUMBER_OF(gates);j;j--) {
        ULONG i=j-1,bit=1u<<i;
        if (!(m.savedMask&bit)) continue;
        if (!(Cc(gates[i])&1)) return FALSE;
        m.undoMask|=bit;
        if (!Change(gates[i],1,0) || !Poll(gates[i],HIGH_BIT,HIGH_BIT)) return FALSE;
    }
    return TRUE;
}
/* Only restore the known running
 * 300 MHz PLL1 / 2 selection when the root lost it, with its branches
 * stopped. No PLL reprogramming and no speculative parent selection. */
static BOOLEAN RestoreRoot(ULONG cmd,ULONG saved)
{
    if (!Poll(cmd,1,0) || !PllReady()) return FALSE;
    ULONG raw=Cc(cmd+4);
    if (raw==MAXULONG || (saved!=0x403u && !(cmd==RotCmd && saved==1 && (m.rotLast==1 || m.bootRoot[1]==1)))) return FALSE;
    if ((raw&ClockMask)==saved) return TRUE;
    if (!Poll(cmd==MdpCmd?Mdp:Rot,1,0)) return FALSE;
    if (cmd==MdpCmd && !Poll(Lut,1,0)) return FALSE;
    if (!Change(cmd+4,ClockMask,saved)) return FALSE;
    ULONG control=Cc(cmd);
    if (control==MAXULONG || (control&1)) return FALSE;
    Write(m.cc,cmd-0x1000,control|1u);
    return Poll(cmd,1,0) && Poll(cmd+4,ClockMask,saved);
}
static BOOLEAN RestoreClocks(VOID)
{
    if (!m.undoMask) return TRUE;
    if (!Poll(Ahb,HIGH_BIT|1,1) || !Poll(NonGdsc,HIGH_BIT|1,1) ||
        !RestoreRoot(MdpCmd,m.cfg[0]) || !RestoreRoot(RotCmd,m.cfg[1])) return FALSE;
    for (ULONG i=0;i<RTL_NUMBER_OF(gates);i++) {
        ULONG bit=1u<<i;
        if (!(m.undoMask&bit)) continue;
        if (!Change(gates[i],1,1) || !Poll(gates[i],HIGH_BIT|1u,1u)) return FALSE;
        m.undoMask&=~bit;
    }
    return TRUE;
}
static NTSTATUS Fail(ULONG why)
{
    REC(Reason)=why;
    REC(Phase)=MdFault;
    REC(Faults)++;
    m.broken=TRUE;
    return STATUS_DEVICE_HARDWARE_ERROR;
}
static NTSTATUS Restore(VOID)
{
    if (!m.restore) return STATUS_SUCCESS;
    REC(Phase)=MdRestore;
    /* Never require a fresh sample from the sleeping CPU to bring display back. */
    if (!ParentLive()) return Fail(BusOff);
    if (!Change(Gdsc,Hardware,0) || !Change(Gdsc,Collapse,0) ||
        !Poll(Gdsc,HIGH_BIT|Collapse|Hardware,HIGH_BIT)) return Fail(UpTimeout);
    KeStallExecutionProcessor(1);
    BOOLEAN rotReleased=ReleaseHalt(1);
    if (!ReleaseHalt(0) || !rotReleased) return Fail(HaltRelease);
    if (!RestoreClocks()) return Fail(LostContext);
    if (!Change(Gdsc,Retain,m.original&Retain) ||
        !Change(Gdsc,Hardware,m.original&Hardware)) return Fail(UpTimeout);
    REC(After)=Cc(Gdsc);
    if (REC(After)==MAXULONG || (REC(After)&(Collapse|Hardware|Retain|Override))!=
        (m.original&(Collapse|Hardware|Retain|Override))) return Fail(UpTimeout);
    m.restore=FALSE;
    REC(Phase)=MdReady;
    return STATUS_SUCCESS;
}
static NTSTATUS Skip(ULONG why)
{
    REC(Reason)=why;
    REC(Skips)++;
    if (m.restore) {
        REC(Rollbacks)++;
        NTSTATUS st=Restore();
        if (!NT_SUCCESS(st)) return st;
    }
    return MDSS_SKIP;
}
static NTSTATUS Suspend(VOID)
{
    if (m.restore) return STATUS_INVALID_DEVICE_STATE;
    if (m.broken) return MDSS_SKIP;
    ULONG64 power=EdgeNow(),demand=Op8DemandSnapshot();
    REC(Attempts)++;
    REC(Reason)=NoIssue;
    REC(SeqLow)=(ULONG)demand;
    REC(SeqHigh)=(ULONG)(demand>>32);
    REC(RtAck)=REC(RotAck)=REC(Branches)=0;
    if ((ULONG)power!=PowerDeviceD3 || power==m.lastEdge || !Current(power,demand))
        return Skip(NoTransition);
    m.lastEdge=power;
    if (!DisplayReleased()) return Skip(BusyClient);
    Op8ThermalRecord t;
    Op8IslandThermal(&t);
    REC(TemperatureVeto)=t.veto;
    if (t.veto) return Skip(Thermal);
    if (!Rail()) return Skip(NoRail);
    if (!ParentLive()) return Skip(BusOff);
    m.original=REC(Before)=Cc(Gdsc);
    if (m.original==MAXULONG || (m.original&(Collapse|Override))) return Skip(NotSoftware);
    /* The lower filter is executing AFTER the function driver handed the
     * adapter down. A changed PoFx generation invalidates the transaction. */
    if (!Current(power,demand)) return Skip(DemandMoved);
    m.restore=TRUE;
    REC(Phase)=MdPrepare;
    if (!Change(Gdsc,Hardware,0) || !Poll(Gdsc,HIGH_BIT,HIGH_BIT)) return Skip(UpTimeout);
    if (!SaveClocks()) return Skip(NoClocks);
    if (!Change(Gdsc,Retain,Retain)) return Skip(NotSoftware);
    REC(Phase)=MdDrain;
    for (ULONG i=0;i<2;i++) {
        ULONG why=Drain(i,power,demand);
        if (why) return Skip(why);
    }
    if (!Current(power,demand)) return Skip(DemandMoved);
    if (!GateClocks()) return Skip(BranchTimeout);
    REC(Phase)=MdCollapse;
    if (!Current(power,demand) || !Rail() || !DisplayReleased()) return Skip(DemandMoved);
    if (!Change(Gdsc,Collapse,Collapse) || !Poll(Gdsc,HIGH_BIT|Collapse,Collapse))
        return Skip(DownTimeout);
    REC(After)=Cc(Gdsc);
    if ((REC(After)&(HIGH_BIT|Collapse|Override|Hardware))!=Collapse) return Skip(DownTimeout);
    if (!Current(power,demand) || !DisplayReleased()) return Skip(DemandMoved);
    REC(Phase)=MdOff;
    REC(Downs)++;
    return STATUS_SUCCESS;
}


static BOOLEAN Target(PDEVICE_OBJECT pdo)
{
    WCHAR field[96];
    DEVPROPTYPE type;
    ULONG size;
    for (ULONG i=0;i<2;i++) {
        if (IoGetDevicePropertyData(pdo,i?&DEVPKEY_Device_InstanceId:&DEVPKEY_Device_Service,
            LOCALE_NEUTRAL,0,sizeof(field),field,&size,&type)!=STATUS_SUCCESS ||
            type!=DEVPROP_TYPE_STRING || size<4 || size>sizeof(field) || size%2 ||
            field[size/2-1]) return FALSE;
        UNICODE_STRING actual,expected;
        RtlInitUnicodeString(&actual,field);
        RtlInitUnicodeString(&expected,i?L"ACPI\\QCOM253A\\0":L"QCDX");
        if (actual.Length+sizeof(WCHAR)!=size || !RtlEqualUnicodeString(&actual,&expected,TRUE))
            return FALSE;
    }
    return TRUE;
}
static NTSTATUS Attach(PVOID ctx,PDEVICE_OBJECT pdo,const OP8_MDSS_GRANT *g,ULONG64 *cookie)
{
    if (!ctx || !pdo || !g || !cookie || KeGetCurrentIrql()!=PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    *cookie=0;
    if (!Target(pdo)) {
        LockMd();REC(Reason)=NotTarget;UnlockMd();
        return STATUS_NO_SUCH_DEVICE;
    }
    if (!Op8MdssDescriptor(&g->raw) || !Op8MdssDescriptor(&g->translated))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    LockMd();
    NTSTATUS st=STATUS_DEVICE_BUSY;
    if (ctx!=g_Op8PublishedDevice || !g_Op8Features.AcceptDevices || m.id ||
        !Op8MdssClaim(&bound)) { REC(Reason)=NotExclusive;goto done; }
    if (!Rail()) {
        REC(Reason)=NoRail;st=STATUS_DEVICE_NOT_READY;
        Unmap();goto done;
    }
    /* Only DISPCC and the two VBIF slices come from GPU0. GCC is the
     * existing RotPrepare platform window and is never written here. */
    m.gcc=Map(0x0010b000,0x1000,PAGE_READONLY);
    if (g_Op8Features.DisplayRate) m.pll0=Map(0x0af00000,0x1000,PAGE_READONLY);
    m.cc=Map(0x0af01000,0x4000,PAGE_READWRITE);
    m.vbif[0]=Map(0x0aeb0000,0x1000,PAGE_READWRITE);
    m.vbif[1]=Map(0x0aeb8000,0x1000,PAGE_READWRITE);
    if (!m.cc || !m.vbif[0] || !m.vbif[1] || !m.gcc || (g_Op8Features.DisplayRate && !m.pll0)) {
        Unmap();REC(Reason)=NoGrant;
        st=STATUS_INSUFFICIENT_RESOURCES;goto done;
    }
    m.pep=(WDFDEVICE)ctx;
    m.lastEdge=EdgeNow();
    *cookie=m.id=++serial;
    InterlockedExchange64(&session,(LONG64)m.id);
    REC(Reason)=NoIssue;
    REC(Phase)=MdReady;
    st=STATUS_SUCCESS;
done:
    UnlockMd();
    return st;
}
static NTSTATUS Down(PVOID ctx,ULONG64 id)
{
    if (!id || KeGetCurrentIrql()!=PASSIVE_LEVEL) return MDSS_SKIP;
    if (!Op8ExitEnter()) return MDSS_SKIP;
    LockMd();
    NTSTATUS st=MDSS_SKIP;
    if (m.id==id && ctx==m.pep) {
        ULONG64 start=KeQueryInterruptTime();
        st=Suspend();
        REC(LastLatencyUs)=(ULONG)((KeQueryInterruptTime()-start)/10);
    }
    UnlockMd();
    Op8ExitLeave();
    return st;
}
static NTSTATUS Up(PVOID ctx,ULONG64 id)
{
    if (!id || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    if (!Op8ExitEnter()) return STATUS_DEVICE_BUSY;
    LockMd();
    NTSTATUS st=STATUS_INVALID_DEVICE_STATE;
    if (m.id==id && ctx==m.pep) {
        BOOLEAN required=m.restore;
        st=Restore();
        if (required && st==STATUS_SUCCESS) REC(Ups)++;
    }
    UnlockMd();
    Op8ExitLeave();
    return st;
}
static NTSTATUS Disconnect(VOID)
{
    NTSTATUS st=Restore();
    if (NT_SUCCESS(st) && !ReturnRates()) st=Fail(LostContext);
    /* Retire only the grants attached to
     * GPU0. An independent PIL client's vote belongs to its own thread. */
    for (ULONG c=0;NT_SUCCESS(st) && c<12;c++) if (m.busClients&(1u<<c)) {
        if (!Op8MediaBandwidth(c,0,0)) st=Fail(NoRail);
        else {
            m.ab[c]=m.ib[c]=0;
            m.busClients&=~(1u<<c);
        }
    }
    if (NT_SUCCESS(st) && m.rotOriginal && m.rotLast!=m.rotOriginal &&
        (!ParentLive() || !Rail() || !Poll(Gdsc,HIGH_BIT|Collapse|Override,HIGH_BIT) ||
         !RotSetting(m.rotLast,m.rotOriginal))) st=Fail(LostContext);
    if (NT_SUCCESS(st) && m.clients && (!ParentLive() || !RestoreAutonomy())) st=Fail(UpTimeout);
    if (NT_SUCCESS(st)) { REC(Phase)=MdIdle;REC(Reason)=Released; }
    /* Removing the PDO ends the grant, even after a failed recovery. */
    Unmap();
    return st;
}
static NTSTATUS Detach(PVOID ctx,ULONG64 id,BOOLEAN gone)
{
    if (!id || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    Op8ExitWakeBus();
    if (!Op8ExitEnter()) return STATUS_DEVICE_BUSY;
    LockMd();
    NTSTATUS st=STATUS_INVALID_DEVICE_STATE;
    if (m.id==id && m.pep==ctx) {
        if (gone) {
            InterlockedExchange64(&session,0);
            REC(Phase)=MdFault;
            REC(Reason)=Released;
            Unmap();
            st=STATUS_SUCCESS;
        } else st=Disconnect();
    }
    UnlockMd();
    Op8ExitLeave();
    return st;
}
VOID Op8MdssStop(WDFDEVICE device)
{
    Op8MdssPerfStop();
    LockMd();
    if (m.id && m.pep==device) (void)Disconnect();
    UnlockMd();
}
static VOID Reference(PVOID ctx) { WdfObjectReference((WDFDEVICE)ctx); }
static VOID Dereference(PVOID ctx) { WdfObjectDereference((WDFDEVICE)ctx); }
NTSTATUS Op8MdssPublish(WDFDEVICE device)
{
    OP8_MDSS_LINK api={0};
    api.header.Size=sizeof(api);
    api.header.Version=1;
    api.header.Context=device;
    api.header.InterfaceReference=Reference;
    api.header.InterfaceDereference=Dereference;
    api.attach=Attach;
    api.detach=Detach;
    api.up=Up;
    api.down=Down;
    WDF_QUERY_INTERFACE_CONFIG cfg;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&cfg,&api.header,&Op8MdssGuid,NULL);
    return WdfDeviceAddQueryInterface(device,&cfg);
}
/* This device actually reached retained D3. */
BOOLEAN Op8MdssQuiet(VOID)
{
    LockMd();
    BOOLEAN ok=m.id && m.restore && !m.broken && REC(Phase)==MdOff &&
        (ULONG)EdgeNow()==(0x100u|PowerDeviceD3) && DisplayReleased();
    UnlockMd();
    return ok;
}
