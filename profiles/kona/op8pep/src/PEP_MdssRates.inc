/* SPDX-License-Identifier: MIT
 *  MDP and ROT clock votes from PoFx.
 * ClockDxe 9c05a3c2 root tables 32c00 / 32e70. MDP and ROT share
 * MMCX but not their RCG. The boot scanout floor is preserved. Never
 * initialize or retune a PLL in use by another display consumer.
 * All functions except MDSS report and transaction run under LockMd.
 */
enum { RateXo=1,RatePll1Div2=0x403,RatePll0Div4=0x107,RatePll0Div3=0x105 };
static ULONG RootSetting(ULONG hz)
{
    switch (hz) {
    case 300000000:return RatePll1Div2;
    case 345000000:return RatePll0Div4;
    case 460000000:return RatePll0Div3;
    default:return 0;
    }
}
static ULONG RootLevel(ULONG cfg)
{
    switch (cfg) {
    case RateXo:return 0;
    case RatePll1Div2:return 128;
    case RatePll0Div4:return 192;
    case RatePll0Div3:return 256;
    default:return MAXULONG;
    }
}
static BOOLEAN RootParent(ULONG cfg)
{
    if (cfg==RateXo) return TRUE;
    if (RootLevel(cfg)==MAXULONG) return FALSE;
    BOOLEAN zero=cfg==RatePll0Div4 || cfg==RatePll0Div3;
    PUCHAR p=zero?m.pll0:m.cc;
    if (!p) return FALSE;
    ULONG mode=Read(p,0);
    /* Lucid MODE, L_VAL and ALPHA_VAL. Do not accept a pending update,
     * a disabled PLL whose LOCK bit lingers, or an unknown programmed rate. */
    if (mode==MAXULONG || (mode&(HIGH_BIT|(1u<<22)|5u))!=(HIGH_BIT|5u)) return FALSE;
    return Read(p,4)==(zero?71u:31u) && Read(p,0x40)==(zero?0xe000u:0x4000u) &&
           (Read(p,0x10)&0x8000u)==0 && Read(p,0)==mode;
}
static BOOLEAN RootLive(ULONG cmd,ULONG cfg)
{
    if (cmd==MdpCmd && cfg==RateXo) return FALSE;
    return RootParent(cfg) && Poll(cmd,HIGH_BIT|1,0) && Poll(cmd+4,ClockMask,cfg) &&
           Poll(cmd==MdpCmd?Mdp:Rot,HIGH_BIT|1,1);
}
static BOOLEAN DomainLive(VOID)
{
    return !Op8FabricFrozen() && Rail() && ParentLive() &&
        Poll(Gdsc,HIGH_BIT|Hardware|Override|Collapse,HIGH_BIT) && Poll(Ahb,HIGH_BIT|1,1);
}
static BOOLEAN Reparent(ULONG cmd,ULONG from,ULONG to)
{
    if (!DomainLive() || !RootLive(cmd,from) || !RootParent(to)) return FALSE;
    if (from==to) return TRUE;
    ULONG raw=Cc(cmd+4);
    if (raw==MAXULONG || (raw&ClockMask)!=from || (raw&0x3000)) return FALSE;
    Write(m.cc,cmd-0x1000+4,(raw&~ClockMask)|to);
    KeStallExecutionProcessor(1);
    if (!Poll(cmd+4,ClockMask,to)) return FALSE;
    ULONG ctrl=Cc(cmd);
    if (ctrl==MAXULONG || (ctrl&(HIGH_BIT|1))) return FALSE;
    Write(m.cc,cmd-0x1000,ctrl|1u);
    return RootLive(cmd,to);
}
static BOOLEAN DisplaySupply(ULONG level)
{
    if (level==MAXULONG) return FALSE;
    if (level && !Op8FabricMediaReady()) return FALSE;
    if (!Op8FabricVote(RailDisplay,0,0,level)) return FALSE;
    m.mmcxLevel=level;
    return TRUE;
}
static BOOLEAN RateBoundary(OP8_OWNED *o,ULONG64 power,ULONG64 demand)
{
    return !o || (o->Registered && Current(power,demand));
}
static ULONG DisplayMdpGoal(ULONG component,ULONG request)
{
    ULONG target=300000000;
    for (ULONG i=0;i<12;i++) {
        if (i==3) continue;
        ULONG rate=i==component?request:m.hz[i];
        if (rate>target) target=rate;
    }
    return RootSetting(target);
}
/* 0 releases this component only. For a shared root an accepted rate is
 * the client's minimum, not a claim about the current effective speed. */
static BOOLEAN ClockVote(OP8_OWNED *o,ULONG c,ULONG requested,ULONG64 power,ULONG64 demand)
{
    BOOLEAN rot=c==3;
    if (c>=12 || c==1 || c==4 || c==5 || !g_Op8Features.DisplayRate ||
        m.broken || m.restore || !m.id || !m.pll0) return FALSE;
    if (!requested && !m.hz[c]) return TRUE;
    if (!(m.clients&(1u<<c)) || !DomainLive() || !RateBoundary(o,power,demand)) return FALSE;
    ULONG cmd=rot?RotCmd:MdpCmd;
    ULONG prior=m.root[rot],other=m.root[!rot];
    if (!prior) {
        prior=Cc(cmd+4)&ClockMask;
        if (prior!=RatePll1Div2 && !(rot && prior==RateXo)) return FALSE;
    }
    if (!other) {
        other=Cc((rot?MdpCmd:RotCmd)+4)&ClockMask;
        if (other!=RatePll1Div2 && !(!rot && other==RateXo)) return FALSE;
    }
    /* Record both boot selectors, even
     * for MDP-only requests. The untouched ROT may already be on XO. */
    if (!m.bootRoot[!rot]) m.bootRoot[!rot]=other;
    if (!m.bootRoot[rot]) m.bootRoot[rot]=prior;
    ULONG original=m.bootRoot[rot];
    ULONG target=rot?(!requested?original:requested==19200000?RateXo:RootSetting(requested)):
        DisplayMdpGoal(c,requested);
    if (!target || !RootLive(cmd,prior) || !RootLive(rot?MdpCmd:RotCmd,other) ||
        !RootParent(target)) return FALSE;
    ULONG nextMask=requested?m.rateMask|(1u<<c):m.rateMask&~(1u<<c);
    ULONG need=nextMask?max(RootLevel(other),RootLevel(target)):0;
    ULONG last=m.mmcxLevel;
    if (RootLevel(target)>RootLevel(prior)) {
        Op8ThermalRecord t;
        Op8IslandThermal(&t);
        if (t.veto || t.sensor.deciC>=650) return FALSE;
    }
    if (need>last && !DisplaySupply(need)) return FALSE;
    if (!RateBoundary(o,power,demand)) {
        if (m.mmcxLevel>last && DomainLive() && RootLive(cmd,prior) &&
            RootLive(rot?MdpCmd:RotCmd,other)) (void)DisplaySupply(last);
        return FALSE;
    }
    if (!Reparent(cmd,prior,target)) {
        /* An uncertain update must retain the higher floor. */
        (void)Fail(BranchTimeout);return FALSE;
    }
    if (!RateBoundary(o,power,demand)) {
        if (!Reparent(cmd,target,prior)) (void)Fail(LostContext);
        else if (m.mmcxLevel>last) (void)DisplaySupply(last);
        return FALSE;
    }
    m.bootRoot[rot]=original;m.root[rot]=target;
    m.rateMask=nextMask;m.hz[c]=requested;
    m.rateCommits++;
    if (need<last && (!DomainLive() || !RootLive(cmd,target) ||
        !RootLive(rot?MdpCmd:RotCmd,other))) {
        (void)Fail(LostContext);return FALSE;
    }
    if (need<last && !DisplaySupply(need)) {
        m.deferredDrops++;
        if (!Op8FabricMediaReady()) {(void)Fail(NoRail);return FALSE;}
        /* The root change is committed. A busy TCS leaves the stronger
         * floor in place. Do not turn it into an unacknowledged rate. */
    }
    return TRUE;
}
static BOOLEAN ReturnRates(VOID)
{
    if (!g_Op8Features.DisplayRate) return TRUE;
    for (ULONG i=0;i<12;i++) if (m.hz[i] && !ClockVote(NULL,i,0,0,0)) return FALSE;
    if (m.rateMask) return FALSE;
    if (m.mmcxLevel && (!DomainLive() || !RootLive(MdpCmd,RatePll1Div2) ||
        !RootLive(RotCmd,m.bootRoot[1]?m.bootRoot[1]:RatePll1Div2) ||
        !DisplaySupply(0))) return FALSE;
    return TRUE;
}
VOID Op8MdssRateStatus(ULONG *out)
{
    LockMd();
    ULONG fields[9]={1,m.rateMask,m.root[0],m.root[1],m.bootRoot[0],m.bootRoot[1],
        m.mmcxLevel,m.rateCommits,m.deferredDrops};
    RtlCopyMemory(out,fields,sizeof(fields));
    RtlCopyMemory(out+9,m.hz,sizeof(m.hz));
    UnlockMd();
}
