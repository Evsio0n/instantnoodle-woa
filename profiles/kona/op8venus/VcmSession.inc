/* SPDX-License-Identifier: GPL-2.0-only
 *  Run only on the one serving thread
 * between VCM activation and VCM teardown. Use the existing verified D0 grant.
 * No can set a frequency. Preserve baseline decoding on an older PEP.
 */
#include "Op8VcmRate.h"
static ULONG liveClock[4];
#include "VideoRate.inc"
static OP8_VCM_RATE vreq;
static ULONG rateStep,rateChanges,rateHigh,slewChecks;
static VOID RateObserve(ULONG step)
{
    rateStep=step;
    ULONG words[19]={2,step,vreq.width,vreq.height,sessionPower.rate,vreq.requested,
        (ULONG)vreq.status,vreq.temperatureVeto,(ULONG)vreq.deciC,rateChanges,rateHigh,
        sessionPower.uncertain,slewChecks,!!vreq.lease,sessionPower.restored,
        liveClock[0],liveClock[1],liveClock[2],liveClock[3]};
    Op8PublishClock(words,sizeof(words));
}
static BOOLEAN NotifyRate(ULONG operation)
{
    if(!sessionPower.bus)return FALSE;
    vreq.actual=sessionPower.rate;
    vreq.operation=operation;
    vreq.status=STATUS_DEVICE_NOT_READY;
    ExNotifyCallback(sessionPower.bus,(PVOID)(ULONG_PTR)OP8_VCM_TAG,&vreq);
    return vreq.status==STATUS_SUCCESS;
}
static BOOLEAN VcmOwned(CTX *c)
{
    return c && c->v && c->r && c->r->GateOk && c->v->Powered && c->v->Active &&
        c->r->CbFound && c->r->CbUsage==VIDEO_USAGE && NT_SUCCESS(c->r->Activate) &&
        NT_SUCCESS(c->r->PowerOn) && (c->r->Flags&F_VCM_OK) && (c->r->Flags&F_QUEUE_STAGED) &&
        (c->r->Flags2&F2_BUF_ARENA) && !(c->r->FsrActive & 0x400001feu);
}
static VOID OpenRate(CTX *c)
{
    RtlZeroMemory(&sessionPower,sizeof(sessionPower));
    RtlZeroMemory(&vreq,sizeof(vreq));
    vreq.width=c->codedWidth;vreq.height=c->codedHeight;vreq.size=sizeof(vreq);
    vreq.status=STATUS_NOT_SUPPORTED;
    rateChanges=rateHigh=slewChecks=0;
    RtlZeroMemory(liveClock,sizeof(liveClock));
    if(!VcmOwned(c)){RateObserve(1);return;}
    UNICODE_STRING name;OBJECT_ATTRIBUTES attr;
    RtlInitUnicodeString(&name,OP8_VCM_CHANNEL);
    InitializeObjectAttributes(&attr,&name,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,NULL,NULL);
    vreq.status=ExCreateCallback(&sessionPower.bus,&attr,FALSE,FALSE);
    if(!NT_SUCCESS(vreq.status)){sessionPower.bus=NULL;RateObserve(2);return;}
    sessionPower.rate=240;
    if(!MvsSlew(240)){
        sessionPower.rate=0;vreq.status=STATUS_DEVICE_NOT_READY;RateObserve(3);
    }else if(NotifyRate(Op8VcOpen) && vreq.lease && vreq.requested==240){
        rateHigh=240;RateObserve(5);return;
    }else RateObserve(4);
    if(vreq.lease) (void)NotifyRate(Op8VcLost);
    ObDereferenceObject(sessionPower.bus);sessionPower.bus=NULL;
}
BOOLEAN Op8RateNext(CTX *c)
{
    if(!sessionPower.bus)return TRUE;
    if(sessionPower.uncertain || !VcmOwned(c))return FALSE;
    ULONG64 now=KeQueryInterruptTime();
    if(now<sessionPower.checkAt)return NotifyRate(Op8VcCheck);
    if(!NotifyRate(Op8VcPlan)){RateObserve(6);return FALSE;}
    ULONG next=vreq.requested,prior=sessionPower.rate;
    if(!MvsRate(next)){RateObserve(7);return FALSE;}
    if(prior!=next || !slewChecks){
        if(!MvsSlew(next)){RateObserve(8);return FALSE;}
        if(!NotifyRate(Op8VcApplied)){RateObserve(9);return FALSE;}
        if(next!=prior)rateChanges++;
        if(rateHigh<next)rateHigh=next;
    }
    slewChecks++;
    if(slewChecks==1 || next!=prior || (slewChecks%50)==0)RateObserve(10);
    sessionPower.checkAt=now+1000000ULL;
    return TRUE;
}
/* Teardown only after the decoder stopped DMA, while its qcsmmu power
 * reference and CB are still live. Do not release a vote on uncertainty. */
static BOOLEAN CloseRate(CTX *c,BOOLEAN leak)
{
    if(!sessionPower.bus)return TRUE;
    VD4_RESULT *r=c->r;
    BOOLEAN safe=!leak && !sessionPower.uncertain && VcmOwned(c) &&
        (!(r->Flags&F_LOADED) || ((r->Flags&(F_AUTHED|F_REGS_RESTORED|F_UNLOADED))==
        (F_AUTHED|F_REGS_RESTORED|F_UNLOADED) && r->PilUnload==STATUS_SUCCESS));
    if(safe && sessionPower.rate!=240)
        safe=NotifyRate(Op8VcCheck) && MvsSlew(240);
    if(safe){
        sessionPower.restored=1;
        safe=NotifyRate(Op8VcDrop);
    }
    if(!safe)(void)NotifyRate(Op8VcLost);
    RateObserve(safe?11:12);
    ObDereferenceObject(sessionPower.bus);sessionPower.bus=NULL;
    return safe;
}
