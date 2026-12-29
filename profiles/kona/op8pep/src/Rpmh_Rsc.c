/* SPDX-License-Identifier: MIT */
/*
 * Sends votes through one TCS (trigger command set) of the application processor's RSC.
 *
 * A TCS holds up to 16 commands. Software fills them in, enables them and triggers the set; the hardware sends them to
 * the RPMh and sets the TCS's interrupt status when every command has been answered. op8pep polls that status instead
 * of taking the interrupt. The status is only recorded while the TCS's interrupt is enabled in the RSC, so it is
 * enabled here; Windows has no handler for the line and leaves it off in the interrupt controller.
 *
 * The status bits of the single commands are not enough to see the end: they keep the result of the previous transfer.
 *
 * Only the active TCS below is used. op8adsp and op8slpi send their start-up votes through TCS 2.
 */
#include "op8pep.h"
#include "Op8Rpmh.h"
#include "Op8Fabric.h"

/* DRV registers */
#define RSC_ID     0x000u
#define RSC_CONFIG 0x00cu /* commands per TCS 31:27, TCSs of DRV n at bit 6 * n */
/* TCS registers shared by all sets */
#define RSC_IRQ_ENABLE 0xd00u
#define RSC_IRQ_STATUS 0xd04u
#define RSC_IRQ_CLEAR  0xd08u
/* One TCS, version 2 layout (version 3 moved these and has 24-byte commands) */
#define RSC_TCS(t)    (0xd00u + 0x2a0u * (t))
#define TCS_WAIT      0x10u
#define TCS_CONTROL   0x14u
#define TCS_STATUS    0x18u /* bit 0 = idle */
#define TCS_ENABLE    0x1cu
#define TCS_CMD(n)    (0x30u + 20u * (n))
#define CMD_MSGID     0x0u
#define CMD_ADDR      0x4u
#define CMD_DATA      0x8u
#define CMD_STATUS    0xcu
#define TCS_AMC_MODE  0x00010000u
#define TCS_AMC_START 0x01000000u
#define MSGID_WRITE   0x00010108u /* write, response required, 8 bytes */
#define CMD_COMPLETE  0x00010000u
#define CMD_ISSUED    0x00000100u

#define RSC_STEP_US  10u
#define RSC_LIMIT_US 100000u

static ULONG Rd(OP8_RSC *r, ULONG off)
{
    return r->Read(r->Context, off);
}

static VOID Wr(OP8_RSC *r, ULONG off, ULONG v)
{
    r->Write(r->Context, off, v);
}

/* Write and wait until the register shows the value, as Linux does for the control and enable registers. */
static BOOLEAN WrSync(OP8_RSC *r, ULONG off, ULONG v)
{
    ULONG i;
    Wr(r, off, v);
    for (i = 0; i < 100; i++) {
        if (Rd(r, off) == v)
            return TRUE;
        r->Wait(r->Context, 1);
    }
    return FALSE;
}

/* Reads only. The caller fills in the callbacks and AllowWrite. */
ULONG Op8RscInit(OP8_RSC *Rsc)
{
    Rsc->Broken = FALSE;
    Rsc->LastUs = 0;
    Rsc->Id = Rd(Rsc, RSC_ID);
    Rsc->Config = Rd(Rsc, RSC_CONFIG);
    Rsc->Tcs = Rsc->Config >> (6 * OP8_RSC_DRV) & 0x3fu;
    Rsc->Commands = Rsc->Config >> 27 & 0x1fu;
    if ((Rsc->Id >> 16 & 0xffu) != 2 || Rsc->Tcs < OP8_RSC_TCS_COUNT || Rsc->Commands < OP8_RSC_CMDS) {
        Rsc->Broken = TRUE;
        return OP8_RSC_WRONG_HW;
    }
    return OP8_RSC_OK;
}

/* Clear the trigger first, then the mode: the order the hardware asks for. */
static BOOLEAN RscUntrigger(OP8_RSC *r, ULONG control)
{
    ULONG v = Rd(r, control) & ~TCS_AMC_START;
    return WrSync(r, control, v) && WrSync(r, control, v & ~TCS_AMC_MODE);
}

/* Limit the APSS borrow to TCS0 and its
 * IRQ bit. An IRQ from another set, or any replaced payload, invalidates
 * the transaction. Never trigger or dismantle someone else's batch. */
static BOOLEAN OwnedSet(OP8_RSC *r,const OP8_RPMH_CMD *list,ULONG count,
                        ULONG wait,ULONG ctl,ULONG enabled,ULONG irq)
{
    ULONG base=RSC_TCS(OP8_RSC_TCS_ACTIVE);
    if (Rd(r,RSC_IRQ_ENABLE)!=irq || Rd(r,base+TCS_CONTROL)!=ctl ||
        Rd(r,base+TCS_WAIT)!=wait || Rd(r,base+TCS_ENABLE)!=enabled) return FALSE;
    for (ULONG i=0;i<count;i++) {
        ULONG off=base+TCS_CMD(i);
        ULONG msg=(wait&(1u<<i))?MSGID_WRITE:0x10008u;
        if (Rd(r,off+CMD_MSGID)!=msg || Rd(r,off+CMD_ADDR)!=list[i].Addr ||
            Rd(r,off+CMD_DATA)!=list[i].Data) return FALSE;
    }
    KeMemoryBarrier();
    return Rd(r,base+TCS_ENABLE)==enabled;
}
static BOOLEAN ReturnActive(OP8_RSC *r,ULONG wait,ULONG previous,ULONG irq)
{
    const ULONG t=RSC_TCS(0);
    ULONG status=Rd(r,t+TCS_STATUS);
    if (status==MAXULONG || !(status&1) || Rd(r,RSC_IRQ_STATUS) ||
        Rd(r,t+TCS_ENABLE) || Rd(r,t+TCS_CONTROL) ||
        Rd(r,t+TCS_WAIT)!=wait || Rd(r,RSC_IRQ_ENABLE)!=(irq|1u)) return FALSE;
    if (wait!=previous && !WrSync(r,t+TCS_WAIT,previous)) return FALSE;
    if (!(irq&1u) && (Rd(r,RSC_IRQ_ENABLE)!=(irq|1u) || !WrSync(r,RSC_IRQ_ENABLE,irq)))
        return FALSE;
    KeMemoryBarrier();
    return Op8ExitWriter(r);
}

/* Sends the commands in order and waits until all have taken effect. One caller at a time. */
static ULONG SendHeld(OP8_RSC *Rsc, const OP8_RPMH_CMD *Cmd, ULONG Count,BOOLEAN scan)
{
    const ULONG t = RSC_TCS(OP8_RSC_TCS_ACTIVE), bit = 1u << OP8_RSC_TCS_ACTIVE;
    ULONG i, j, us, mask;
    if (!Rsc || !Cmd || !Count || Count > OP8_RSC_CMDS)
        return OP8_RSC_BAD_REQUEST;
    for (i = 0; i < Count; i++)
        for (j = 0; j < i; j++)
            if (Cmd[i].Addr == Cmd[j].Addr) /* the hardware does not allow two requests for one resource at a time */
                return OP8_RSC_BAD_REQUEST;
    if (Rsc->Broken)
        return OP8_RSC_WRONG_HW;
    if (!Rsc->AllowWrite)
        return OP8_RSC_READ_ONLY;
    /* Do not untrigger a foreign transaction. */
    ULONG state=Rd(Rsc,t+TCS_STATUS);
    if (state==MAXULONG || !(state&1) || Rd(Rsc,t+TCS_ENABLE) ||
        (Rd(Rsc,t+TCS_CONTROL)&(TCS_AMC_START|TCS_AMC_MODE)))
        return OP8_RSC_BUSY;

    BOOLEAN strict=!!g_Op8Features.ExitFence;
    ULONG oldIrq=0,oldWait=0;
    if (strict) {
        oldIrq=Rd(Rsc,RSC_IRQ_ENABLE);oldWait=Rd(Rsc,t+TCS_WAIT);
        if (!Op8ExitSlot(oldIrq,oldWait) || Rd(Rsc,RSC_IRQ_STATUS) ||
            Rd(Rsc,t+TCS_CONTROL) || Rd(Rsc,t+TCS_ENABLE)) return OP8_RSC_BUSY;
    }
    mask = (1u << Count) - 1;
    /* MC0, SH0, MM0+MM1 and ACV have four
     * different VCDs. The first of the paired MM commands must not
     * wait on a response before its own VCD commit can be issued. */
    /* MM2 alone for ROTATOR, MM2+MM3
     * for VIDEO and MM0+MM1 for the panel. Wait only on commit. */
    ULONG waitMask=mask;
    if (scan) for (i=0;i<Count;i++)
        /* A resume batch contains both
         * ARC and grouped BCM commands. ARC never has a COMMIT bit. */
        if ((Cmd[i].Addr>>16)==OP8_RPMH_BCM && !(Cmd[i].Data&0x40000000u))
            waitMask&=~(1u<<i);
    if (strict) {
        /* A pre-existing interrupt is never ours to clear. */
        if (Rd(Rsc,RSC_IRQ_ENABLE)!=oldIrq || Rd(Rsc,RSC_IRQ_STATUS)) return OP8_RSC_BUSY;
        if (!(oldIrq&bit) && !WrSync(Rsc,RSC_IRQ_ENABLE,oldIrq|bit)) goto stuck;
    } else {
        if (!RscUntrigger(Rsc, t + TCS_CONTROL))
            goto stuck;
        Wr(Rsc, RSC_IRQ_CLEAR, bit);
        if (!(Rd(Rsc, RSC_IRQ_ENABLE) & bit) && !WrSync(Rsc, RSC_IRQ_ENABLE, Rd(Rsc, RSC_IRQ_ENABLE) | bit))
            goto stuck;
    }
    if (Rd(Rsc, RSC_IRQ_STATUS) & bit)
        goto stuck;
    for (i = 0; i < Count; i++) {
        ULONG msg=MSGID_WRITE;
        if (!(waitMask&(1u<<i))) msg&=~(1u<<8);
        Wr(Rsc, t + TCS_CMD(i) + CMD_MSGID, msg);
        Wr(Rsc, t + TCS_CMD(i) + CMD_ADDR, Cmd[i].Addr);
        Wr(Rsc, t + TCS_CMD(i) + CMD_DATA, Cmd[i].Data);
    }
    /* Each command waits for the one before it. */
    /* For the display group verify the staged
     * addresses and data before enabling the TCS. */
    if (scan || strict) for (i=0;i<Count;i++) {
        if (Rd(Rsc,t+TCS_CMD(i)+CMD_ADDR)!=Cmd[i].Addr ||
            Rd(Rsc,t+TCS_CMD(i)+CMD_DATA)!=Cmd[i].Data ||
            Rd(Rsc,t+TCS_CMD(i)+CMD_MSGID)!=((waitMask&(1u<<i))?MSGID_WRITE:0x10008u)) goto stuck;
    }
    if (strict && (Rd(Rsc,RSC_IRQ_STATUS) || Rd(Rsc,t+TCS_ENABLE) ||
                   Rd(Rsc,t+TCS_CONTROL) || Rd(Rsc,t+TCS_WAIT)!=oldWait)) goto stuck;
    if (!WrSync(Rsc, t + TCS_WAIT, waitMask) || !WrSync(Rsc, t + TCS_ENABLE, mask) ||
        !WrSync(Rsc, t + TCS_CONTROL, TCS_AMC_MODE)) {
        /* Nothing was triggered; take the commands out again. */
        /* Uncertain ownership takes precedence
         * over cleanup. Never disarm a mismatched slot. */
        if (!strict) WrSync(Rsc, t + TCS_ENABLE, 0);
        goto stuck;
    }
    if (strict && (!OwnedSet(Rsc,Cmd,Count,waitMask,TCS_AMC_MODE,mask,oldIrq|bit) ||
                   Rd(Rsc,RSC_IRQ_STATUS))) goto stuck;
    Wr(Rsc, t + TCS_CONTROL, TCS_AMC_MODE | TCS_AMC_START);

    for (us=0;;us+=RSC_STEP_US) {
        ULONG irq=Rd(Rsc,RSC_IRQ_STATUS);
        if (irq==MAXULONG) goto stuck;
        if (irq&bit) break;
        if (us >= RSC_LIMIT_US) {
            Rsc->Broken = TRUE; /* the set may still run: leave it alone */
            return OP8_RSC_TIMEOUT;
        }
        Rsc->Wait(Rsc->Context, RSC_STEP_US);
    }
    Rsc->LastUs = us;
    /* Match the Linux rpmh-rsc completion rule
     * to the actual MSGID. The VCD4 prefix was sent without RESP_REQ,
     * so require ISSUED there, plus completion on the paired VCD commit.
     * Keep every other route's original checks. Never clear an uncertain TCS. */
    BOOLEAN video=scan && Count==5 && Cmd[0].Addr==0x50000 && Cmd[1].Addr==0x50004 &&
        Cmd[2].Addr==0x50094 && Cmd[3].Addr==0x50098 && Cmd[4].Addr==0x5007c &&
        waitMask==0x1bu;
#if defined(OP8_VCM_BW) && OP8_VCM_BW == 2
    if (video) Rsc->videoWait=waitMask;
#endif
    for (i = 0; i < Count; i++) {
        ULONG status=Rd(Rsc,t+TCS_CMD(i)+CMD_STATUS);
#if defined(OP8_VCM_BW) && OP8_VCM_BW == 2
        if (video) Rsc->videoStatus[i]=status;
#endif
        ULONG required=video?(CMD_ISSUED|((waitMask&(1u<<i))?CMD_COMPLETE:0u)):CMD_COMPLETE;
        if (status==MAXULONG || (status&required)!=required) {
            Rsc->Broken = TRUE;
            return OP8_RSC_INCOMPLETE;
        }
    }
    if (strict) {
        ULONG control=Rd(Rsc,t+TCS_CONTROL);
        if ((control&~TCS_AMC_START)!=TCS_AMC_MODE ||
            !OwnedSet(Rsc,Cmd,Count,waitMask,control,mask,oldIrq|bit) ||
            Rd(Rsc,RSC_IRQ_STATUS)!=bit) goto stuck;
    }
    if (!RscUntrigger(Rsc, t + TCS_CONTROL) || !WrSync(Rsc, t + TCS_ENABLE, 0))
        Rsc->Broken = TRUE; /* this vote arrived; the next one could not be sent */
    if (strict && (Rsc->Broken || Rd(Rsc,RSC_IRQ_STATUS)!=bit ||
        !OwnedSet(Rsc,Cmd,Count,waitMask,0,0,oldIrq|bit))) goto stuck;
    Wr(Rsc, RSC_IRQ_CLEAR, bit);
    if (Rsc->Broken) goto stuck;
    for (i=0;i<100;i++) {
        if (!(Rd(Rsc,RSC_IRQ_STATUS)&bit)) {
            if (strict && !ReturnActive(Rsc,waitMask,oldWait,oldIrq)) goto stuck;
            return OP8_RSC_OK;
        }
        Rsc->Wait(Rsc->Context,1);
    }
    goto stuck;
stuck:
    Rsc->Broken = TRUE;
    return OP8_RSC_STUCK;
}

/* Cover the complete active sequence,
 * including all reads, untrigger, command writes and completion. */
static ULONG SendSet(OP8_RSC *r,const OP8_RPMH_CMD *cmd,ULONG count,BOOLEAN scan)
{
    if (!Op8ExitRailEnter()) return OP8_RSC_BUSY;
    ULONG result=Op8ExitWriter(r)?SendHeld(r,cmd,count,scan):OP8_RSC_BUSY;
    Op8ExitLeave();
    return result;
}
ULONG Op8RscSend(OP8_RSC *Rsc,const OP8_RPMH_CMD *Cmd,ULONG Count)
{
    return SendSet(Rsc,Cmd,Count,FALSE);
}
/* Only the complete board-specific display group. */
ULONG Op8RscScan(OP8_RSC *r,const OP8_RPMH_CMD *cmd,ULONG count)
{
    if (!cmd || (count!=4 && count!=5) || cmd[0].Addr!=0x50000 ||
        cmd[1].Addr!=0x50004 || cmd[count-1].Addr!=0x5007c) return OP8_RSC_BAD_REQUEST;
    /* The GPU TCU is not a
     * rotator. SH0 must leave its VCD open until the SH2 row. */
    BOOLEAN tcu=count==4 && cmd[2].Addr==0x5000c;
    if (count==4) {
        if (!tcu && cmd[2].Addr!=0x50094) return OP8_RSC_BAD_REQUEST;
    } else if (!((cmd[2].Addr==0x5009c && cmd[3].Addr==0x500a0) ||
                 (cmd[2].Addr==0x50094 && cmd[3].Addr==0x50098)))
        return OP8_RSC_BAD_REQUEST;
    for (ULONG k=0;k<count;k++) {
        ULONG word=cmd[k].Data;
        BOOLEAN commit=tcu?k!=1:(count==4 || k!=2);
        if ((word&0x90000000u) || !!(word&0x40000000u)!=commit ||
            (!(word&0x20000000u) && (word&0x0fffffffu)) ||
            (k==count-1 && (word&0x0fffffffu)&~8u)) return OP8_RSC_BAD_REQUEST;
    }
    return SendSet(r,cmd,count,TRUE);
}
/* A single ordered ACTIVE set for retained
 * wake. This is a strict subset of the validated cmd-db rows, never a
 * replay of a previous TCS payload. Only the last row in a VCD commits.
 * LMX and LCX are a pair. MC0, SH0, SH2 and ACV travel together.
 * SH2 is present only for an owned GPU page-walk vote. */
ULONG Op8RscWakeSet(OP8_RSC *r,const OP8_RPMH_CMD *p,ULONG n)
{
    static const ULONG address[]={0x30010,0x30000,0x30080,0x30040,0x30030,
        0x50000,0x50004,0x5000c,0x500a4,0x50088,0x5009c,0x500a0,0x50094,0x50098,0x50074,0x5007c};
    static const UCHAR group[]={255,255,255,255,255,0,1,1,3,3,4,4,4,4,5,11};
    const ULONG required=7u|(1u<<8)|(1u<<14);
    /* A firmware floor can completely
     * satisfy MMU1. No new SH2 vote if Windows never sent one. */
    const ULONG walk=(1u<<5)|(1u<<6)|(1u<<15);
    _Static_assert(RTL_NUMBER_OF(address)==RTL_NUMBER_OF(group), "IN2010 DRV2 wake layout");
    _Static_assert(RTL_NUMBER_OF(address)<=OP8_RSC_CMDS, "IN2010 DRV2 wake layout");
    if (!p || n<5 || n>RTL_NUMBER_OF(address)) return OP8_RSC_BAD_REQUEST;
    ULONG k=0,seen=0;
    for (ULONG j=0;j<n;j++,k++) {
        while (k<RTL_NUMBER_OF(address) && p[j].Addr!=address[k]) k++;
        if (k==RTL_NUMBER_OF(address)) return OP8_RSC_BAD_REQUEST;
        seen|=1u<<k;
        ULONG data=p[j].Data;
        if (k<5) {
            if (!data || data>=OP8_RAIL_LEVELS || (k==3 && data!=4) || (k==4 && data!=6))
                return OP8_RSC_BAD_REQUEST;
            continue;
        }
        BOOLEAN last=TRUE;
        if (j+1<n) {
            ULONG next=k+1;
            while (next<RTL_NUMBER_OF(address) && address[next]!=p[j+1].Addr) next++;
            if (next==RTL_NUMBER_OF(address)) return OP8_RSC_BAD_REQUEST;
            last=group[k]!=group[next];
        }
        if ((data&0x90000000u) || !!(data&0x40000000u)!=last ||
            (!(data&0x20000000u) && (data&0x0fffffffu)) ||
            (k==15 && (data&0x0fffffffu&~8u)) ||
            (k==9 && (!(data&0x3fffu) || !(data&0x0fffc000u))) ||
            ((k==8 || k==14) && !(data&0x20000000u))) return OP8_RSC_BAD_REQUEST;
    }
    if ((seen&required)!=required || !!(seen&8)!=!!(seen&16) ||
        ((seen&~(required|24u|(1u<<9))) && (seen&walk)!=walk) ||
        !!(seen&(1u<<10))!=!!(seen&(1u<<11)) ||
        ((seen&(1u<<13)) && !(seen&(1u<<12)))) return OP8_RSC_BAD_REQUEST;
    return SendSet(r,p,n,TRUE);
}
/* UFS bulk and configuration paths.
 * End VCDs 0, 1, 3, 5 and 11 exactly once. No generic BCM submission. */
/* One VCD 3 commit. SN12 is never
 * voted off, even with both radios in D3. */
ULONG Op8RscRadio(OP8_RSC *r,ULONG data)
{
    if (!g_Op8Features.UfsBranch || (data&0xf0000000u)!=0x60000000u ||
        !(data&0x0fffc000u) || !(data&0x3fffu)) return OP8_RSC_BAD_REQUEST;
    OP8_RPMH_CMD cmd={0x50088u,data};
    return SendSet(r,&cmd,1,TRUE);
}
ULONG Op8RscStorage(OP8_RSC *r,const OP8_RPMH_CMD *p,ULONG n)
{
    /* SN12 is optional in VCD 3.
     * With PCIe present SN11 must not commit or wait on its own. */
    static const ULONG route[]={0x50000,0x50004,0x50014,0x50028,0x50044,
        0x500a4,0x50088,0x50074,0x5007c};
    if (!g_Op8Features.ExitFence || !p || (n!=8 && n!=9) ||
        (n==9 && (!g_Op8Features.UfsBranch || !g_Op8Features.RootSets))) return OP8_RSC_BAD_REQUEST;
    for (ULONG i=0;i<n;i++) {
        ULONG k=(n==8 && i>=6)?i+1:i;
        ULONG v=p[i].Data;
        BOOLEAN commit=!i || i==2 || i>=n-3;
        if (p[i].Addr!=route[k] || (v&0x90000000u) || !!(v&0x40000000u)!=commit ||
            (!(v&0x20000000u) && (v&0x0fffffffu)) || (k==8 && (v&0x0fffffffu&~8u)) ||
            (k==6 && (!(v&0x0fffc000u) || !(v&0x3fffu))) ||
            ((k==5 || k==6 || k==7) && !(v&0x20000000u))) return OP8_RSC_BAD_REQUEST;
    }
    return SendSet(r,p,n,TRUE);
}
#include "Rpmh_Retention.inc"
#include "Rpmh_RootSlots.inc"

VOID Op8RscSnapshot(OP8_RSC *Rsc, ULONG Tcs, ULONG *Out)
{
    const ULONG t = RSC_TCS(Tcs);
    ULONG i;
    Out[0] = Rd(Rsc, t + TCS_WAIT);
    Out[1] = Rd(Rsc, t + TCS_CONTROL);
    Out[2] = Rd(Rsc, t + TCS_STATUS);
    Out[3] = Rd(Rsc, t + TCS_ENABLE);
    for (i = 0; i < OP8_RSC_CMDS; i++) {
        Out[4 + 3 * i] = Rd(Rsc, t + TCS_CMD(i) + CMD_ADDR);
        Out[5 + 3 * i] = Rd(Rsc, t + TCS_CMD(i) + CMD_DATA);
        Out[6 + 3 * i] = Rd(Rsc, t + TCS_CMD(i) + CMD_STATUS);
    }
}
