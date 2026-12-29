/* SPDX-License-Identifier: MIT
 *  IN2010 APSS DRV2 v2 retained sets.
 * Only program the DRV2 command store. No writes to the PDC or the
 * trigger register. Windows owns the last-CPU entry through _LPI.
 * Called exclusively at PASSIVE under railLock and an LPI reference.
 */
typedef struct {
    const OP8_RPMH_CMD *cmd;
    ULONG n,slot,wait,mask;
} ROOT_SLOT;
static BOOLEAN RootBcmShape(const OP8_ROOT_PROGRAM *p)
{
    static const ULONG rows[]={0x50000,0x50004,0x5000c,0x50014,
        0x50028,0x50044,0x500a4,0x50088,0x5009c,0x500a0,0x50094,0x50098,0x50074,0x5007c};
    static const UCHAR group[]={0,1,1,1,3,3,3,3,4,4,4,4,5,11};
    _Static_assert(RTL_NUMBER_OF(rows)==RTL_NUMBER_OF(group),"root VCD layout");
    if (p->paths<2 || p->paths>RTL_NUMBER_OF(rows)) return FALSE;
    ULONG at=0,seen=0;
    for (ULONG i=0;i<p->paths;i++,at++) {
        ULONG addr=p->wake[i].Addr,high=p->wake[i].Data,low=p->sleep[i].Data;
        while (at<RTL_NUMBER_OF(rows) && rows[at]!=addr) at++;
        if (at==RTL_NUMBER_OF(rows) || p->sleep[i].Addr!=addr) return FALSE;
        seen|=1u<<at;
        BOOLEAN end=TRUE;
        if (i+1<p->paths) {
            ULONG j=at+1;
            while (j<RTL_NUMBER_OF(rows) && rows[j]!=p->wake[i+1].Addr) j++;
            if (j==RTL_NUMBER_OF(rows)) return FALSE;
            end=group[at]!=group[j];
        }
        if (((low|high)&0x90000000u) || !!(low&0x40000000u)!=end ||
            !!(high&0x40000000u)!=end ||
            (!(high&0x20000000u) && (high&0x0fffffffu)) ||
            (!(low&0x20000000u) && (low&0x0fffffffu)) ||
            ((low&0x20000000u) && !(high&0x20000000u)) ||
            ((low>>14)&0x3fffu)>((high>>14)&0x3fffu) ||
            (low&0x3fffu)>(high&0x3fffu) ||
            (at==7 && (!(low&0x20000000u) || !(low&0x0fffc000u) || !(low&0x3fffu))) ||
            (at==13 && ((low|high)&0x0ffffff7u))) return FALSE;
    }
    /* SN12 joins config VCD 3. It is
     * independent of the display, video and UFS data groups. */
    const ULONG config=(1u<<6)|(1u<<12),shared=3u|(1u<<13),ufs=7u<<3;
    return (seen&config)==config && (!(seen&~(config|(1u<<7))) || (seen&shared)==shared) &&
        (!(seen&ufs) || (seen&ufs)==ufs) &&
        !!(seen&(1u<<8))==!!(seen&(1u<<9)) &&
        (!(seen&(1u<<11)) || (seen&(1u<<10)));
}
static BOOLEAN RootShape(const OP8_ROOT_PROGRAM *p)
{
    static const ULONG addr[]={0x30010,0x30000,0x30080,0x30040,0x30030};
    if (!p || (p->rails!=3 && p->rails!=5) ||
        p->xo.Addr!=XoAddr || p->xo.Data!=XoCorner) return FALSE;
    for (ULONG i=0;i<p->rails;i++) {
        ULONG value=p->arc[i].Data;
        const OP8_RPMH_CMD *low=&p->arcSleep[p->rails-1u-i];
        if (p->arc[i].Addr!=addr[i] || !value || value>=OP8_RAIL_LEVELS ||
            (i<2 && value<5) || (i==3 && value!=4) || (i==4 && value!=6) ||
            low->Addr!=addr[i] || !low->Data || low->Data>value ||
            (i<2 && (value>8 || low->Data<5 || (p->rails!=5 && low->Data!=value))) ||
            (i==2 && (value<2 || value>5 || low->Data!=value)) ||
            (i>=3 && low->Data<2)) return FALSE;
    }
    /* At index 5 and above MX and CX
     * have the same levels. MMCX index 5 requires MX index 7.
     * Pure shape checks are also valid after the idle loan expired. */
    ULONG parent=p->arc[2].Data==5?7u:5u;
    if (p->arc[0].Data<max(parent,p->arc[1].Data) ||
        p->arcSleep[p->rails-1].Data<max(parent,p->arcSleep[p->rails-2].Data))
        return FALSE;
    /* IN2010 local rails must never be
     * programmed below their .mol or with LMX below the LCX level.
     * Keep validation independent of the live Q6 state so a revoked
     * window can always be disarmed. */
    if (p->rails==5) {
        ULONG cx=p->arcSleep[0].Data,mx=p->arcSleep[1].Data;
        if ((cx==6 && mx<4) || (cx==5 && mx<3)) return FALSE;
    }
    BOOLEAN lower=p->arc[0].Data!=p->arcSleep[p->rails-1].Data ||
        p->arc[1].Data!=p->arcSleep[p->rails-2].Data;
    return lower==!!p->arcLoan && RootBcmShape(p);
}
/* A D0 edge may arrive while the four
 * slots are being programmed. Check before every enable. Never
 * require a live loan to unwind a partially installed program. */
static BOOLEAN RootCurrent(const OP8_ROOT_PROGRAM *p)
{
    return Op8MmuEdgesDone() && Op8DspIdleReady() && Op8DspEdgeReady() &&
        (!p->arcLoan || p->arcLoan==Op8TcuArcToken());
}
static BOOLEAN RootIdle(OP8_RSC *r,ULONG slot)
{
    return RscIdle(r,slot) && !Rd(r,RSC_TCS(slot)+TCS_CONTROL);
}
static BOOLEAN RootMatch(OP8_RSC *r,const ROOT_SLOT *s,ULONG wait,ULONG enable)
{
    const ULONG t=RSC_TCS(s->slot);
    if (!RootIdle(r,s->slot) || Rd(r,t+TCS_ENABLE)!=enable || Rd(r,t+TCS_WAIT)!=wait)
        return FALSE;
    for (ULONG j=0;j<s->n;j++) {
        ULONG off=t+TCS_CMD(j);
        ULONG message=(s->wait&(1u<<j))?MSGID_WRITE:0x10008u;
        if (Rd(r,off+CMD_MSGID)!=message || Rd(r,off+CMD_ADDR)!=s->cmd[j].Addr ||
            Rd(r,off+CMD_DATA)!=s->cmd[j].Data) return FALSE;
    }
    KeMemoryBarrier();
    return RootIdle(r,s->slot) && Rd(r,t+TCS_WAIT)==wait && Rd(r,t+TCS_ENABLE)==enable;
}
static BOOLEAN RootSurroundings(OP8_RSC *r)
{
    if (Rd(r,RSC_ID)!=0x20000 || Rd(r,RSC_CONFIG)!=0x800c8104 ||
        !Op8ExitSecondSlot(Rd(r,RSC_TCS(1)+TCS_WAIT)) ||
        Rd(r,RSC_IRQ_STATUS) || !Op8ExitSlot(Rd(r,RSC_IRQ_ENABLE),Rd(r,RSC_TCS(0)+TCS_WAIT)))
        return FALSE;
    for (ULONG i=0;i<8;i++) {
        if (!RootIdle(r,i)) return FALSE;
        if ((i<2 || i==4 || i==7) && Rd(r,RSC_TCS(i)+TCS_ENABLE)) return FALSE;
        if ((i==4 || i==7) && Rd(r,RSC_TCS(i)+TCS_WAIT)) return FALSE;
    }
    return TRUE;
}
static BOOLEAN RootFill(OP8_RSC *r,const ROOT_SLOT *s)
{
    const ULONG t=RSC_TCS(s->slot);
    if (!RootIdle(r,s->slot) || !RscEmptySlot(r,s->slot)) return FALSE;
    for (ULONG j=0;j<s->n;j++) {
        ULONG off=t+TCS_CMD(j);
        if (Rd(r,t+TCS_ENABLE) || Rd(r,t+TCS_WAIT) || !RootIdle(r,s->slot)) return FALSE;
        Wr(r,off+CMD_MSGID,(s->wait&(1u<<j))?MSGID_WRITE:0x10008u);
        Wr(r,off+CMD_ADDR,s->cmd[j].Addr);
        Wr(r,off+CMD_DATA,s->cmd[j].Data);
    }
    KeMemoryBarrier();
    return RootMatch(r,s,0,0);
}
/* Withdraw only an unchanged owned set. A full mismatch is terminal.
 * Wake rows always precede sleep on entry and outlive sleep on return. */
static BOOLEAN RootClear(OP8_RSC *r,ROOT_SLOT *s,ULONG waited,ULONG enabled)
{
    for (ULONG i=4;i;i--) {
        ROOT_SLOT *row=s+i-1;
        ULONG bit=1u<<(i-1),t=RSC_TCS(row->slot);
        if (!(waited&bit)) continue;
        if (!RootSurroundings(r) ||
            !RootMatch(r,row,row->wait,(enabled&bit)?row->mask:0)) return FALSE;
        if ((enabled&bit) && !WrSync(r,t+TCS_ENABLE,0)) return FALSE;
        if (!RootMatch(r,row,row->wait,0) || !WrSync(r,t+TCS_WAIT,0) ||
            !RscEmptySlot(r,row->slot)) return FALSE;
    }
    return Op8ExitWriter(r);
}
ULONG Op8RscRoot(OP8_RSC *r,const OP8_ROOT_PROGRAM *p,ULONG operation)
{
    if (!g_Op8Features.RootSets || !g_Op8Features.ExitFence ||
        g_Op8Features.SleepTcs || g_Op8Features.TcuRetention || KeGetCurrentIrql()!=PASSIVE_LEVEL ||
        !r || !r->Context || !r->AllowWrite || r->Broken || !r->Read || !r->Write ||
        r->Id!=0x20000 || r->Config!=0x800c8104 || r->Tcs!=8 || r->Commands!=16 ||
        (operation!=RootInstall && operation!=RootVerify && operation!=RootRemove) ||
        !RootShape(p)) return OP8_RSC_BAD_REQUEST;
    /* Program the parent in WAKE only.
     * RootVerify/RootRemove reconstruct the identical owned slot. */
    OP8_RPMH_CMD up[6];
    up[0]=p->xo;
    RtlCopyMemory(up+1,p->arc,p->rails*sizeof(*up));
    ROOT_SLOT s[]={{up,p->rails+1,5,0,0},{p->wake,p->paths,6,0,0},
                   {p->arcSleep,p->rails,2,0,0},{p->sleep,p->paths,3,0,0}};
    ULONG waited=0,enabled=0;
    for (ULONG i=0;i<RTL_NUMBER_OF(s);i++) {
        s[i].mask=(1u<<s[i].n)-1;
        if (i==0 || i==2) s[i].wait=s[i].mask;
        else for (ULONG j=0;j<s[i].n;j++)
            if (s[i].cmd[j].Data&0x40000000u) s[i].wait|=1u<<j;
    }
    if (operation!=RootInstall) {
        /* On return the firmware may still be completing a wake set.
         * Wait only for IDLE, never clear a still-running transaction. */
        ULONG n;
        for (n=0;n<1000;n++) {
            BOOLEAN ready=TRUE;
            for (ULONG i=0;i<4;i++) if (!RscIdle(r,s[i].slot)) {ready=FALSE;break;}
            if (ready) break;
            KeStallExecutionProcessor(1);
        }
        if (n==1000 || !RootSurroundings(r)) goto fault;
        for (ULONG i=0;i<4;i++) if (!RootMatch(r,&s[i],s[i].wait,s[i].mask)) goto fault;
        if (operation==RootVerify || RootClear(r,s,15,15)) return OP8_RSC_OK;
        goto fault;
    }
    /* Install only for an unchanged
     * remote interval. Never restrict RootRemove or a partial unwind. */
    if (!Op8ExitWriter(r) || !RootSurroundings(r) || !RootCurrent(p)) return OP8_RSC_BUSY;
    for (ULONG i=0;i<4;i++) if (!RootFill(r,&s[i])) goto cancel;
    for (ULONG i=0;i<4;i++) {
        ULONG t=RSC_TCS(s[i].slot);
        if (!RootSurroundings(r) || !RootMatch(r,&s[i],0,0)) goto cancel;
        if (!WrSync(r,t+TCS_WAIT,s[i].wait)) goto fault;
        waited|=1u<<i;
        if (!RootMatch(r,&s[i],s[i].wait,0)) goto fault;
    }
    for (ULONG i=0;i<4;i++) {
        if (!RootSurroundings(r) || !RootMatch(r,&s[i],s[i].wait,0) ||
            !RootCurrent(p)) goto cancel;
        if (!WrSync(r,RSC_TCS(s[i].slot)+TCS_ENABLE,s[i].mask)) goto fault;
        enabled|=1u<<i;
        if (!RootMatch(r,&s[i],s[i].wait,s[i].mask)) goto fault;
    }
    if (!RootCurrent(p)) goto cancel;
    if (!RootSurroundings(r)) goto fault;
    for (ULONG i=0;i<4;i++) if (!RootMatch(r,&s[i],s[i].wait,s[i].mask)) goto fault;
    return OP8_RSC_OK;
cancel:
    if (RootClear(r,s,waited,enabled)) return OP8_RSC_BUSY;
fault:
    r->Broken=TRUE;
    return OP8_RSC_STUCK;
}
