/* SPDX-License-Identifier: GPL-2.0-only */
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef uint32_t ULONG;
typedef uint64_t ULONG64;
typedef int32_t LONG,NTSTATUS;
typedef unsigned char BOOLEAN;
typedef void VOID;
typedef void* PVOID;
typedef uintptr_t ULONG_PTR;
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define TRUE 1
#define FALSE 0
#define PASSIVE_LEVEL 0
#define MAXULONGLONG UINT64_MAX
#define STATUS_SUCCESS 0
#define STATUS_DEVICE_BUSY (-1)
#define STATUS_DEVICE_NOT_READY (-2)
#define STATUS_INVALID_DEVICE_STATE (-3)
#define STATUS_INVALID_PARAMETER (-4)
#define STATUS_DEVICE_HARDWARE_ERROR (-5)
#define Executive 0
#define KernelMode 0
#define RailVideo 2
static int worker, pin, dark, lost, temp=400, failedRate,high,hw=240,veto;
static void *thread=&worker;
static int g_Op8PublishedDevice=1;
static struct {
    ULONG VideoRate;
#ifdef OP8_VCM_BW
    ULONG NativeGpu,EmbeddedGovernor,RpmhVote,SmmuVotes,FabricVotes,MediaBcm,DisplayBcm,SmmuBcm;
    ULONG DmaGuard,ExitFence,TcuRetention,RetainedLpi,SleepTcs,UfsPoFx,RootSets;
#endif
} g_Op8Features={.VideoRate=444};
static struct { ULONG64 serial,lease;void *thread; ULONG loaded,rate,confirmed,opens,closes,declined,thermal,abandoned,quarantined,stopped,width,height,lock; NTSTATUS last;} media;
#include "Op8VcmWindow.h"
static Op8ThermalRecord measured;
static int replay;
static Op8VcmWindow window;
#include "Op8VcmLive.h"
static Op8VcmClearRun clear;
static ULONG Op8VcmThermal(Op8ThermalRecord *t,ULONG *ms){
    *ms=Op8VcmClearMs(&clear,&measured.sensor,measured.now);
    if (replay) *t=measured;
    else {t->veto=veto;t->sensor.deciC=temp;}
    return replay ? Op8VcmCoolReads(&window,&t->sensor,t->now) : 0;
}
static int Op8DisplayDark(void){return dark;}
static int Op8FabricMediaReady(void){return 1;}
static int Op8VcmAlive(void){return pin&&!lost;}
static int Op8VcmHold(int take){if(pin==take)return 0;pin=take;return 1;}
static int VoteRate(int r){if(failedRate==r)return 0;assert(r>=hw);high=r;return 1;}
static int Op8FabricVote(int rail,int cx,int mx,int mmcx){assert(rail==2&&!cx&&!mx&&!mmcx&&hw==240);high=0;return 1;}
static NTSTATUS Quarantine(void){media.quarantined=TRUE;return STATUS_DEVICE_HARDWARE_ERROR;}
static void *KeGetCurrentThread(void){return thread;}
static int KeGetCurrentIrql(void){return PASSIVE_LEVEL;}
static void KeWaitForSingleObject(ULONG *lock,int a,int b,int c,void*d){assert(!*lock&&!a&&!b&&!c&&!d);*lock=1;}
static void KeReleaseMutex(ULONG *lock,int a){assert(!a&&*lock);*lock=0;}
#ifdef OP8_VCM_BW
/* Optional capture and active route tests. */
#include "test_vcm_bcm.inc"
#endif
#define OP8_VIDEO_PLAN_WORDS (4+256*20)
#define RtlCopyMemory memcpy
struct counter { ULONG64 QuadPart; };
static struct counter KeQueryPerformanceCounter(void *x){(void)x;return (struct counter){measured.now};}
#include "../op8pep/src/PEP_VcmRate.inc"
static NTSTATUS request(OP8_VCM_RATE *p,ULONG op){
 p->status=99;p->operation=op;p->actual=hw;
 VcmRequest(NULL,(PVOID)(uintptr_t)OP8_VCM_TAG,p);return p->status;
}
static void tick(OP8_VCM_RATE *p,unsigned expected){
 assert(!request(p,Op8VcPlan));
 assert(p->requested==expected && (unsigned)high>=expected && high>=hw);
 hw=expected;
 assert(!request(p,Op8VcApplied));assert(high==hw);
}
/* Feed the real governor receiver and PEP
 * planner together. Three 40 ms reports per 120 ms client recheck. */
/* Default to no governor acknowledgement. */
static unsigned governorReleased;
static void sample(int deci,unsigned flags) {
    measured.now+=400000;
    Op8ReceiveThermal(&measured.sensor, measured.now, measured.now,
        Op8PackThermal(OP8_TSENS_REQUIRED,deci,40,flags));
    Op8VcmObserveClear(&clear,&measured.sensor);
    Op8VcmSampleOwned(&window,&measured.sensor,governorReleased);
    measured.veto=Op8VcmVeto(&window,&measured.sensor,measured.now);
}
int main(void) {
    OP8_VCM_RATE p={.size=sizeof p,.width=3840,.height=2160};
    replay=1;
    assert(!request(&p,Op8VcOpen));
    sample(720,Op8Limited);tick(&p,240);
    for(unsigned i=0;i<30;i++){sample(i%2?680:450,0);if(i%3==0)tick(&p,240);}
    for(unsigned i=0;i<500;i++){
        sample((int[]){558,680,481,608,632,450}[i%6],0);
        if(i%3==0){tick(&p,444);assert(p.temperatureVeto==0);}
    }
    ULONG r[OP8_VIDEO_PLAN_WORDS];
    Op8VideoPlanCopy(r);assert(r[3]==178);
    for(int i=11;i<178;i++){
        ULONG *x=r+4+20*i;
        assert(x[0]==(ULONG)i+1&&x[6]==0&&x[7]==8&&x[8]==8&&x[9]==0);
        assert(x[10]>=1200&&x[11]==240&&x[14]==444);
    }
    dark=1;sample(450,0);tick(&p,240);
    dark=0;sample(681,Op8Limited);tick(&p,240);assert(p.temperatureVeto==8);
    sample(735,Op8Limited);tick(&p,240);
    sample(751,Op8Hot);tick(&p,240);
    for(unsigned i=0;i<45;i++)sample(340,0);
    tick(&p,240);assert(p.temperatureVeto==12);
    assert(!request(&p,Op8VcDrop));
    puts("PASS live VCM planner, 167 warm plans, 25 TSENS, history retained, actual cap/dark/hard trip all hold");
}
