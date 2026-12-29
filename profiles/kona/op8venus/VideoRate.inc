/* Compiled into the IN2010 kernel decoder.
 * Exactly one thread owns a decoder from before the first clock access
 * until after its VCM associations are released. No policy input from
 * user mode, no changes to PAS authentication, no live divider writes.
 */
#include "Op8VideoPower.h"
typedef struct {ULONG mhz,l,alpha;} OP8_MVS_RATE;
static const OP8_MVS_RATE mvsLevels[]={
    {240,37,0x8000},{338,52,0xd000},{366,57,0x3000},{444,69,0x6000}
};
static struct {
    PCALLBACK_OBJECT bus;
    OP8_VIDEO_POWER msg;
    ULONG rate,uncertain,authTried,restored;
    ULONG64 checkAt;
} sessionPower;
enum { MvsPll=0x42c,MvsL=0x430,MvsFracCtl=0x43c,MvsAlpha=0x46c,
       MvsCmd=0xb94,MvsCfg=0xb98,MvsCoreDiv=0xc54,MvsCodecDiv=0xd54,
       MvsUpdate=1u<<22,MvsBypass=1u<<23 };
static const OP8_MVS_RATE *MvsRate(ULONG mhz)
{
    for (ULONG k=0;k<RTL_NUMBER_OF(mvsLevels);k++)
        if (mvsLevels[k].mhz==mhz) return &mvsLevels[k];
    return NULL;
}
/* VCM live clients share the checked hardware
 * primitives only. The V1 firmware handoff client remains independent. */
#ifndef OP8_VCM_RATE_V2
static BOOLEAN VideoCall(ULONG operation)
{
    OP8_VIDEO_POWER *p=&sessionPower.msg;
    if (!sessionPower.bus) return FALSE;
    p->operation=operation;p->status=STATUS_DEVICE_NOT_READY;
    ExNotifyCallback(sessionPower.bus,(PVOID)(ULONG_PTR)OP8_VIDEO_TAG,p);
    return p->status==STATUS_SUCCESS;
}
static BOOLEAN VideoBegin(ULONG width,ULONG height)
{
    UNICODE_STRING name;OBJECT_ATTRIBUTES attr;
    RtlZeroMemory(&sessionPower,sizeof(sessionPower));
    RtlInitUnicodeString(&name,OP8_VIDEO_CHANNEL);
    InitializeObjectAttributes(&attr,&name,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,NULL,NULL);
    if (ExCreateCallback(&sessionPower.bus,&attr,FALSE,FALSE)!=STATUS_SUCCESS) return FALSE;
    OP8_VIDEO_POWER *p=&sessionPower.msg;
    p->size=sizeof(*p);p->width=width;p->height=height;
    if (!VideoCall(VcAcquire) || !p->lease || p->rate!=240) {
        ObDereferenceObject(sessionPower.bus);sessionPower.bus=NULL;
        return FALSE;
    }
    sessionPower.rate=240;
    return TRUE;
}
#endif
/* KD, SM8250 VideoCC and IN2010 DT.
 * The separate GCC_VIDEO_XO branch is not the source for video_pll0.
 * Validate its local VideoCC XO and bus gates on every V2 poll instead.
 * Do not enable, disable or reset any branch here. */
static BOOLEAN MvsParents(PUCHAR gcc)
{
#ifdef OP8_VCM_RATE_V2
    ULONG ahb=RegRead(gcc,4),axi=RegRead(gcc,0x24);
    return !(ahb&(CBCR_CLK_OFF|CBCR_ARES)) && !(axi&(CBCR_CLK_OFF|CBCR_ARES));
#else
    return !(RegRead(gcc,4)&CBCR_CLK_OFF) &&
        !(RegRead(gcc,0x24)&(CBCR_CLK_OFF|CBCR_ARES)) && !(RegRead(gcc,0x3c)&CBCR_CLK_OFF);
#endif
}
#ifdef OP8_VCM_RATE_V2
static BOOLEAN MvsLocalLive(PUCHAR cc)
{
    if (RegRead(cc,0xe58)&(CBCR_CLK_OFF|CBCR_ARES)) return FALSE;
    return (RegRead(cc,0xeec)&(CBCR_CLK_OFF|CBCR_ARES|1u))==1u;
}
#endif
static BOOLEAN MvsClockLive(PUCHAR gcc,PUCHAR cc,const OP8_MVS_RATE *r)
{
#ifdef OP8_VCM_RATE_V2
    if (!r || !MvsParents(gcc) || !MvsLocalLive(cc)) return FALSE;
#else
    if (!r || !MvsParents(gcc) || (RegRead(cc,0xe58)&CBCR_CLK_OFF) ||
        (RegRead(cc,0xeec)&CBCR_CLK_OFF)) return FALSE;
#endif
    const ULONG cb[]={0xc34,0xd34},gs[]={0xbf8,0xd18};
    for (ULONG k=0;k<2;k++) {
        ULONG v=RegRead(cc,gs[k]);
        if ((v&(GDSC_PWR_ON|5u))!=GDSC_PWR_ON ||
            (RegRead(cc,cb[k])&(CBCR_CLK_OFF|CBCR_ARES))) return FALSE;
    }
    if ((RegRead(cc,MvsCmd)&0x80000001u) ||
        (RegRead(cc,MvsCfg)&0x371fu)!=0x101 ||
        (RegRead(cc,MvsCoreDiv)&3)!=1 || (RegRead(cc,MvsCodecDiv)&3)!=2) return FALSE;
    ULONG mode=RegRead(cc,MvsPll);
#ifdef OP8_VCM_RATE_V2
    /* Only cache readings made with live parent and
     * branch checks above; expose them without polling gated registers. */
    liveClock[0]=mode;
    liveClock[1]=RegRead(cc,MvsL);
    liveClock[2]=RegRead(cc,MvsAlpha);
    liveClock[3]=RegRead(cc,MvsFracCtl);
    return (mode&(0x80000005u|MvsUpdate|MvsBypass|(1u<<29)))==0x80000005u &&
        liveClock[1]==r->l && liveClock[2]==r->alpha && !(liveClock[3]&0x8000);
#else
    return (mode&(0x80000005u|MvsUpdate|MvsBypass))==0x80000005u &&
        RegRead(cc,MvsL)==r->l && RegRead(cc,MvsAlpha)==r->alpha &&
        !(RegRead(cc,MvsFracCtl)&0x8000);
#endif
}
static BOOLEAN MvsPoll(PUCHAR gcc,PUCHAR cc,ULONG mask,ULONG wanted)
{
    for (ULONG i=0;i<200;i++) {
        if (!MvsParents(gcc)) return FALSE;
#ifdef OP8_VCM_RATE_V2
        if (!MvsLocalLive(cc)) return FALSE;
#endif
        ULONG v=RegRead(cc,MvsPll);
        if (v==MAXULONG) return FALSE;
        if ((v&mask)==wanted) return TRUE;
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}
static void MvsWrite(PUCHAR page,ULONG reg,ULONG value)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(page+reg),value);
    KeMemoryBarrier();
}
/* ClockDxe 9c05a3c2, source record 0x34ef8 and Lucid update at
 * 0x13de4. Only use an already-locked PLL of the expected type, with
 * its currently owned L and alpha. Never disable PLL0 or change mode. */
static BOOLEAN MvsSlew(ULONG next)
{
    const OP8_MVS_RATE *from=MvsRate(sessionPower.rate),*to=MvsRate(next);
    if (!from || !to || sessionPower.uncertain) return FALSE;
    PUCHAR gcc=MapPage(GCC_VIDEO_PAGE),cc=NULL;
    BOOLEAN ok=FALSE;
    if (!gcc || !MvsParents(gcc)) goto out;
    cc=MapPage(VIDEOCC_BASE);
    if (!cc || !MvsClockLive(gcc,cc,from)) goto out;
    if (next==sessionPower.rate) {ok=TRUE;goto out;}
    sessionPower.uncertain=1;
    MvsWrite(cc,MvsL,to->l);
    MvsWrite(cc,MvsAlpha,to->alpha);
    if (RegRead(cc,MvsL)!=to->l || RegRead(cc,MvsAlpha)!=to->alpha) goto out;
    ULONG mode=RegRead(cc,MvsPll);
    if ((mode&(0x80000005u|MvsBypass|MvsUpdate))!=0x80000005u) goto out;
    MvsWrite(cc,MvsPll,mode|MvsUpdate);
    /* Linux clk-alpha-pll, dynamic latch on the
     * non-bypass path. Wait two XO cycles before polling, then wait for
     * UPDATE and ACK_LATCH to fall and allow 10 us for stabilization. */
    KeStallExecutionProcessor(1);
    if (!MvsPoll(gcc,cc,MvsUpdate,0) || !MvsPoll(gcc,cc,1u<<29,0))goto out;
    KeStallExecutionProcessor(10);
    if (!MvsPoll(gcc,cc,0x80000000u,0x80000000u) || !MvsClockLive(gcc,cc,to)) goto out;
    sessionPower.rate=next;sessionPower.uncertain=0;ok=TRUE;
out:
    if (cc) MmUnmapIoSpace(cc,PAGE_SIZE);
    if (gcc) MmUnmapIoSpace(gcc,PAGE_SIZE);
    return ok;
}
/* Check baseline with VCM active,
 * before LOAD. The same-rate call is read-only. */
#ifndef OP8_VCM_RATE_V2
static BOOLEAN VideoBeforeLoad(VOID)
{
    return sessionPower.rate==240 && VideoCall(VcCheck) && MvsSlew(240);
}
static BOOLEAN VideoBeforeAuth(VOID)
{
    if (!VideoCall(VcLoaded)) return FALSE;
    ULONG goal=sessionPower.msg.rate;
    if (!VideoCall(VcFrame)) return FALSE;
    if (MvsSlew(goal)) return VideoCall(VcConfirmed);
    if (sessionPower.uncertain) return FALSE;
    /* No PLL write yet. Keep the session at the boot rate only after
     * confirmation of the actual baseline and a matching PEP downvote. */
    if (!MvsSlew(240)) return FALSE;
    sessionPower.msg.rate=240;
    return VideoCall(VcBaseline) && VideoCall(VcConfirmed);
}
static BOOLEAN VideoCanSubmit(VOID)
{
    ULONG64 now=KeQueryInterruptTime();
    /* Even between temperature reads,
     * validate that the original MMU0 session still owns D0. */
    if (now<sessionPower.checkAt) return VideoCall(VcCheck);
    if (!VideoCall(VcFrame)) return FALSE;
    sessionPower.checkAt=now+1000000ULL;
    return TRUE;
}
/* Only the board's single native
 * decoder can apply this policy. Restore before closing PIL and before
 * VCM releases power. Never touch VIDEO_CC from VideoFinish. */
static void VideoReturnClock(const VD4_RESULT *r)
{
    if (!(r->Flags&F_LOADED)) return;
    ULONG complete=F_AUTHED|F_UNLOADED|F_REGS_RESTORED;
    if (sessionPower.uncertain || !sessionPower.authTried ||
        (r->Flags&complete)!=complete || r->PilUnload!=STATUS_SUCCESS ||
        !VideoCall(VcCheck) || !MvsSlew(240)) {
        sessionPower.uncertain=TRUE;
        return;
    }
    sessionPower.restored=TRUE;
}
static BOOLEAN VideoDetached(const VD4_RESULT *r)
{
    /* VcmTeardown records attempted operations. All attempted steps
     * must have returned success, including partial setup unwind. */
    ULONG b=r->VcmTeardown;
    if ((r->Flags&F_VCM_OK) && (b&0xff)!=0xff) return FALSE;
    if ((r->Flags2&F2_BUF_ARENA) && (b&0xff00)!=0xff00) return FALSE;
    return (!(b&0x2)    || r->Unback==STATUS_SUCCESS) &&
           (!(b&0x8)    || r->Unreserve==STATUS_SUCCESS) &&
           (!(b&0x10)   || r->Deactivate==STATUS_SUCCESS) &&
           (!(b&0x20)   || r->Deassoc==STATUS_SUCCESS) &&
           (!(b&0x40)   || r->Free==STATUS_SUCCESS) &&
           (!(b&0x80)   || r->PowerOff==STATUS_SUCCESS) &&
           (!(b&0x200)  || r->BufUnback==STATUS_SUCCESS) &&
           (!(b&0x800)  || r->BufUnreserve==STATUS_SUCCESS) &&
           (!(b&0x2000) || r->PicUnback==STATUS_SUCCESS) &&
           (!(b&0x8000) || r->PicUnreserve==STATUS_SUCCESS);
}
static BOOLEAN VideoFinish(const VD4_RESULT *r)
{
    if (!sessionPower.bus) return FALSE;
    BOOLEAN safe=!sessionPower.uncertain && !r->Leaked && sessionPower.rate==240 &&
        (!(r->Flags&F_LOADED) || sessionPower.restored) &&
        (!NT_SUCCESS(r->PilOpen) || r->PilClose==STATUS_SUCCESS) && VideoDetached(r);
    if (safe) {
        sessionPower.msg.rate=240;
        safe=VideoCall(VcRelease);
    }
    if (!safe) (void)VideoCall(VcQuarantine);
    ObDereferenceObject(sessionPower.bus);sessionPower.bus=NULL;
    return safe;
}
#endif
