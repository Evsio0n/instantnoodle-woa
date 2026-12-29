/* SPDX-License-Identifier: MIT
 *  IN2010 apps_rsc DRV2 per r10-board.dts.
 * Driver owns two reserved, idle command sets only while a separate
 * platform coordinator fences PDC and other RSC writers. No AMC trigger.
 * A vote for a pinned consumer is also a sleep minimum.
 */
enum { SleepSlot=2, WakeSlot=5, ArcCount=3, TcuCount=5 };

static BOOLEAN RscIdle(OP8_RSC *r,ULONG n)
{
    ULONG base=RSC_TCS(n),state=Rd(r,base+TCS_STATUS),ctrl=Rd(r,base+TCS_CONTROL);
    return state!=MAXULONG && (state&1u) && !(ctrl&(TCS_AMC_MODE|TCS_AMC_START));
}
static BOOLEAN RscMatchSlot(OP8_RSC *r,ULONG slot,const OP8_RPMH_CMD *p,ULONG count,ULONG enable)
{
    ULONG mask=(1u<<count)-1;
    ULONG base=RSC_TCS(slot);
    if (!RscIdle(r,slot) || Rd(r,base+TCS_ENABLE)!=enable ||
        Rd(r,base+TCS_WAIT)!=mask) return FALSE;
    for (ULONG i=0;i<count;i++) {
        ULONG off=base+TCS_CMD(i);
        if (Rd(r,off+CMD_MSGID)!=MSGID_WRITE || Rd(r,off+CMD_ADDR)!=p[i].Addr ||
            Rd(r,off+CMD_DATA)!=p[i].Data) return FALSE;
    }
    return TRUE;
}
static BOOLEAN RscEmptySlot(OP8_RSC *r,ULONG slot)
{
    ULONG base=RSC_TCS(slot);
    return RscIdle(r,slot) && !Rd(r,base+TCS_ENABLE) && !Rd(r,base+TCS_WAIT);
}
static BOOLEAN RscSetSlot(OP8_RSC *r,ULONG slot,const OP8_RPMH_CMD *p,ULONG count)
{
    ULONG mask=(1u<<count)-1;
    ULONG base=RSC_TCS(slot);
    if (!RscEmptySlot(r,slot)) return FALSE;
    for (ULONG i=0;i<count;i++) {
        ULONG off=base+TCS_CMD(i);
        if (!WrSync(r,off+CMD_MSGID,MSGID_WRITE) || !WrSync(r,off+CMD_ADDR,p[i].Addr) ||
            !WrSync(r,off+CMD_DATA,p[i].Data)) return FALSE;
    }
    return WrSync(r,base+TCS_WAIT,mask) && RscMatchSlot(r,slot,p,count,0);
}
static BOOLEAN RscArmSlot(OP8_RSC *r,ULONG slot,const OP8_RPMH_CMD *p,ULONG count)
{
    ULONG mask=(1u<<count)-1;
    return RscMatchSlot(r,slot,p,count,0) && WrSync(r,RSC_TCS(slot)+TCS_ENABLE,mask) &&
        RscMatchSlot(r,slot,p,count,mask);
}
static BOOLEAN RscRemoveSlot(OP8_RSC *r,ULONG slot,const OP8_RPMH_CMD *p,ULONG count)
{
    ULONG mask=(1u<<count)-1;
    ULONG base=RSC_TCS(slot);
    return RscMatchSlot(r,slot,p,count,mask) && WrSync(r,base+TCS_ENABLE,0) &&
        RscMatchSlot(r,slot,p,count,0) && WrSync(r,base+TCS_WAIT,0) && RscEmptySlot(r,slot);
}
/* An idle bit by itself is not an assignment. The caller supplies the
 * assignment, active vote snapshot and the PDC exclusion for both phases.
 * Do not take over enabled slots, even if their requests look identical. */
ULONG Op8RscRetention(OP8_RSC *r,const OP8_RSC_PAIR *pair,BOOLEAN arm)
{
    if (!r || !pair || arm>1 || !r->Context || !r->AllowWrite || r->Broken ||
        r->Id!=0x20000 || r->Config!=0x800c8104 || r->Tcs!=8 || r->Commands!=16 ||
        Rd(r,RSC_ID)!=r->Id || Rd(r,RSC_CONFIG)!=r->Config) return OP8_RSC_WRONG_HW;
    /* Two lists only, no caller-selected
     * register address. Additional VCDs 3 and 5 each require COMMIT. */
    ULONG count=pair->count;
    if (count!=ArcCount && count!=TcuCount) return OP8_RSC_BAD_REQUEST;
    ULONG mask=(1u<<count)-1;
    const OP8_RPMH_CMD *wake=pair->wake,*sleep=pair->sleep;
    if (wake[1].Addr!=0x30000 || wake[2].Addr!=0x30080 || wake[0].Addr!=0x30010 ||
        wake[0].Addr==wake[1].Addr || wake[0].Addr==wake[2].Addr ||
        (wake[0].Addr>>16)!=OP8_RPMH_ARC) return OP8_RSC_BAD_REQUEST;
    for (ULONG i=0;i<ArcCount;i++) {
        ULONG j=count-1-i;
        if (sleep[j].Addr!=wake[i].Addr || !sleep[j].Data ||
            sleep[j].Data>wake[i].Data || wake[i].Data>=OP8_RAIL_LEVELS)
            return OP8_RSC_BAD_REQUEST;
    }
    for (ULONG i=ArcCount;i<count;i++) {
        ULONG j=count-1-i;
        ULONG high=wake[i].Data,low=sleep[j].Data;
        if (wake[i].Addr!=(i==3?0x500a4u:0x50074u) || sleep[j].Addr!=wake[i].Addr ||
            (high&0xf0000000u)!=0x60000000u || (low&0xd0000000u)!=0x40000000u ||
            (!(low&0x20000000u) && (low&0x0fffffffu)) ||
            (high&0x3fffu)<(low&0x3fffu) || ((high>>14)&0x3fffu)<((low>>14)&0x3fffu))
            return OP8_RSC_BAD_REQUEST;
    }
    if (arm) {
        for (ULONG i=0;i<OP8_RSC_TCS_COUNT;i++) {
            if (!RscIdle(r,i) || Rd(r,RSC_TCS(i)+TCS_ENABLE)) return OP8_RSC_BUSY;
        }
        ULONG irq=(1u<<WakeSlot)|(1u<<SleepSlot);
        if ((Rd(r,RSC_IRQ_STATUS)&irq) || (Rd(r,RSC_IRQ_ENABLE)&irq) ||
            !RscEmptySlot(r,WakeSlot) || !RscEmptySlot(r,SleepSlot)) return OP8_RSC_BUSY;
        /* Enable wake first. PDC remains fenced through both verifications. */
        if (RscSetSlot(r,WakeSlot,wake,count) && RscSetSlot(r,SleepSlot,sleep,count) &&
            RscArmSlot(r,WakeSlot,wake,count) && RscArmSlot(r,SleepSlot,sleep,count) &&
            RscMatchSlot(r,WakeSlot,wake,count,mask)) return OP8_RSC_OK;
    } else {
        if (RscMatchSlot(r,WakeSlot,wake,count,mask) && RscRemoveSlot(r,SleepSlot,sleep,count) &&
            RscRemoveSlot(r,WakeSlot,wake,count)) return OP8_RSC_OK;
    }
    /* A partial write or a changed armed set invalidates ownership. Do
     * not clear foreign bits or reissue commands on a guessed snapshot. */
    r->Broken=TRUE;
    return OP8_RSC_STUCK;
}
