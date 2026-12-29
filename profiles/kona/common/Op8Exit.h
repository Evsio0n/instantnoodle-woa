/* SPDX-License-Identifier: MIT
 *  IN2010 only. ACPI NVS, little endian.
 * No firmware pointer, physical address or client identifier in the
 * payload. A record describes only the observed boot boundary.
 */
#pragma once
static inline int Op8BranchOn(UINT32 v);
enum {
    EbsMagic=0x31534245u,EbsBytes=128,EbsTag=2,
    EbsBefore=1u,EbsAfter=2u,EbsReturned=4u,EbsAll=7u,
    EbsRscId=0x20000u,EbsRscConfig=0x800c8104u,
    EbsTcsMask=0xffu,EbsTcsActive=3u,EbsOn=0x81u
};
typedef struct {
    UINT32 id,config,enable,irq,idle,occupied,amc,wait;
    UINT32 apps,gpu,pon,parents;
} OP8_EXIT_STATE;
typedef struct {
    /* Version 2 repurposes the reserved
     * word for both exact active WAIT_FOR_CMPL masks, low half first. */
    UINT32 signature,version,bytes,attempt,flags,lease,activeWait,sum;
    OP8_EXIT_STATE before,after;
} OP8_EXIT_RECORD;
typedef char ExitWireSize[(sizeof(OP8_EXIT_RECORD)==EbsBytes)?1:-1];
static inline UINT32 Op8PairBits(UINT32 clock,UINT32 domain)
{
    if (clock==0xffffffffu || domain==0xffffffffu) return 0xffffffffu;
    return (clock&1u)|(Op8BranchOn(clock)?0u:2u)|((domain&7u)<<2)|((domain>>24)&0x80u);
}
static inline UINT32 Op8ParentBits(UINT32 cfg,UINT32 mem,UINT32 dvm,UINT32 ddr)
{
    if (cfg==0xffffffffu || mem==0xffffffffu || dvm==0xffffffffu ||
        ddr==0xffffffffu) return 0xffffffffu;
    return (Op8BranchOn(cfg)&&(cfg&1u)?1u:0u)|(Op8BranchOn(mem)&&(mem&1u)?2u:0u)|
           (Op8BranchOn(dvm)&&(dvm&1u)?4u:0u)|(Op8BranchOn(ddr)&&(ddr&1u)?8u:0u);
}
/* TCS0/1 may retain wait masks after a successful AMC. Never allow
 * an in-flight command or a pre-existing armed sleep/wake slot here. */
static inline int Op8ExitQuiescent(const OP8_EXIT_STATE *s)
{
    return s->id==EbsRscId && s->config==EbsRscConfig &&
           !(s->enable&~EbsTcsActive) && !s->irq && s->idle==EbsTcsMask &&
           !s->occupied && !s->amc && !(s->wait&~EbsTcsActive);
}

/* The separate bitset also covers TCS2..7. */
static inline UINT32 Op8ActiveWaitFlags(UINT32 v)
{
    return ((v&0xffffu)?1u:0u)|((v>>16)?2u:0u);
}

/* IN2010 XBL ClockDxe 9c05a3c2.
 * CBCR reports a running branch for FSM state 0 or 2 only.
 * Neither the GDS status nor a software vote proves that on its own. */
static inline int Op8BranchOn(UINT32 v)
{
    return ((v>>28)|2u)==2u;
}
/* Require HALT as well as a
 * stationary FSM. Transitional encodings must not count as a stop. */
static inline int Op8BranchHalted(UINT32 v) {return ((v>>28)|2u)==10u;}
enum { UcResetWord,UcGdsWord,UcAxiWord,UcAhbWord,UcAggWord,UcWords };
enum { UcMagic=0x31434655u,UcBytes=64,UcVersion=1,UcVotes=(1u<<UcAxiWord)|(1u<<UcAggWord) };
typedef struct {
    UINT32 signature,version,attempt,votes;
    UINT32 before[UcWords],after[UcWords],reserved,sum;
} OP8_UFS_EXIT;
typedef char UfsExitSize[(sizeof(OP8_UFS_EXIT)==UcBytes)?1:-1];
static inline UINT32 Op8UfsWordAddress(UINT32 index)
{
    static const UINT32 words[]={0x177000u,0x177004u,0x177010u,0x177018u,0x1770ccu};
    return index<UcWords?words[index]:0u;
}
static inline int Op8UfsWordOn(UINT32 index,UINT32 v)
{
    if (v==0xffffffffu || index>=UcWords) return 0;
    if (index==UcResetWord) return !(v&1u);
    if (index==UcGdsWord) return (v&0x80000007u)==0x80000000u;
    return (v&3u)==1u && Op8BranchOn(v);
}
static inline int Op8UfsSame(UINT32 i,UINT32 v,UINT32 base)
{
    return Op8UfsWordOn(i,v) && Op8UfsWordOn(i,base) &&
        !((v^base)&(i<UcAxiWord?0xffffffffu:0xdfffffffu));
}

/* PCIe0 and PCIe2 use the same two TBU
 * branches. Only bit 0 requests raised here by Pcie0Hold are transferable.
 * The host bridge GDSCs and the shared SN12 vote stay with the firmware. */
enum { PcAgg,PcDdr,PcWifiGds,PcModemGds,PcOtherGds,PcWords };
enum { PcMagic=0x32425450u,PcBytes=72,PcVersion=2,PcBoth=3 };
typedef struct {
    UINT32 magic,version,attempt,votes,prior[2],before[PcWords],after[PcWords],reserved,sum;
} OP8_PCIE_EXIT;
typedef char PcieExitSize[(sizeof(OP8_PCIE_EXIT)==PcBytes)?1:-1];
static inline UINT32 Op8PcieAddress(UINT32 i)
{
    static const UINT32 pa[]={0x19000cu,0x18d058u,0x16b004u,0x106004u,0x18d004u};
    return i<PcWords?pa[i]:0;
}
static inline int Op8PcieSame(UINT32 i,UINT32 v,UINT32 ref)
{
    if (i>=PcWords || v==0xffffffffu || ref==0xffffffffu) return 0;
    /* Disabled in the IN2010 DT is
     * insufficient if another boot stage powered up PCIe1. */
    if (i==PcOtherGds) return v==ref && (v&0x80000007u)==1u;
    if (i>=PcWifiGds) return v==ref && (v&0x80000007u)==0x80000000u;
    return !(0xdfffffffu&(v^ref)) && (v&3u)==1 && Op8BranchOn(v);
}
static inline int Op8PcieTransfer(const OP8_PCIE_EXIT *p)
{
    for (UINT32 i=0;i<PcWords;i++) {
        if (!Op8PcieSame(i,p->after[i],p->before[i])) return 0;
        if (i<2 && ((p->prior[i]&3u) || !Op8BranchHalted(p->prior[i]) ||
            ((p->prior[i]^p->after[i])&0x0ffffffeu))) return 0;
    }
    return 1;
}

/* Never grant control of an
 * inherited branch reference. Firmware and Windows check the same
 * APSS request, power status, and autonomous mode across EBS. */
enum { XoAddr=0x300a0u,XoLevel=128u,XoCorner=3u,
       TcMagic=0x31554354u,TcVersion=1u,TcBytes=64u,
       TcXo=1u,TcBdsRaised=2u,TcInherited=4u };
typedef struct {
    UINT32 magic,version,attempt,flags;
    UINT32 initial,domain,acquired,before,after;
    UINT32 xoAddr,xoLevel,xoIndex,xoRequest;
    UINT32 preGds,postGds,sum;
} OP8_TCU_EXIT;
typedef char TcuExitSize[(sizeof(OP8_TCU_EXIT)==TcBytes)?1:-1];
static inline int Op8TcuSame(UINT32 a,UINT32 b)
{
    return Op8BranchOn(a) && Op8BranchOn(b) && !((a^b)&0xdfffffffu);
}
static inline int Op8TcuHandoff(const OP8_TCU_EXIT *t)
{
    if (!t->attempt || t->xoAddr!=XoAddr || t->xoLevel!=XoLevel ||
        t->xoIndex!=XoCorner || (t->domain&0x80000007u)!=0x80000000u ||
        t->domain!=t->preGds || t->preGds!=t->postGds ||
        !Op8TcuSame(t->initial|1u,t->acquired) || !Op8TcuSame(t->before,t->acquired) ||
        !Op8TcuSame(t->after,t->before)) return 0;
    return t->flags==(TcXo|((t->initial&1u)?TcInherited:TcBdsRaised));
}
static inline int Op8TcuMayReturn(const OP8_TCU_EXIT *t)
{
    /* Require XBL's initial running, autonomous, locally unrequested
     * state. The driver never sets HW_CTL or borrows a GDSC. */
    return Op8TcuHandoff(t) && t->flags==(TcXo|TcBdsRaised) && (t->initial&3u)==2u;
}
