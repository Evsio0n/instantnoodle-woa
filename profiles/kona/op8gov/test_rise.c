/* SPDX-License-Identifier: MIT
 *  Run the real demand listener,
 * early EPSS service and worker loop with a virtual clock. Tick and all
 * hardware, kernel services and notification delivery are simulated. */
#include <stdint.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>
#include "../op8pep/inc/Op8CpuDemand.h"
#include "../op8pep/inc/Op8Thermal.h"
#define OP8_EMBED_GOV 1
typedef int BOOLEAN, KSPIN_LOCK, KIRQL, KEVENT, NTSTATUS;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uint64_t ULONG64;
typedef int64_t LONG64,LONGLONG;
typedef uintptr_t ULONG_PTR;
typedef void VOID;
typedef void* PVOID;
typedef struct {LONG64 QuadPart;} LARGE_INTEGER;
#define TRUE 1
#define C_ASSERT(x) _Static_assert(x,#x)
#define FALSE 0
#define MAXULONG UINT32_MAX
#define NSENS 16
#define R_ENABLE 0
#define R_PERF 0x320
#define STATUS_WAIT_0 0
#define STATUS_TIMEOUT 258
#define STATUS_SUCCESS 0
#define UNREFERENCED_PARAMETER(x) (void)(x)
#define KeInitializeSpinLock(x) (*(x)=0)
#define KeInitializeEvent(x,y,z) (*(x)=0)
#define KeReadStateEvent(x) (*(x))
#define KeClearEvent(x) (*(x)=0)
#define KeSetEvent(x,y,z) set_event(x)
#define RtlZeroMemory(x,n) memset(x,0,n)
#define InterlockedExchange64(x,v) (*(x)=(v))
#define InterlockedCompareExchange64(x,v,c) (*(x))
#define InterlockedCompareExchange(x,v,c) (*(x))
#define InterlockedIncrement(x) (++*(x))
#define InterlockedExchange(x,v) (*(x)=(v))
#define min(a,b) ((a)<(b)?(a):(b))
#define KeSetPriorityThread(a,b) ((void)0)
#define WriteValue(...) ((void)0)
#define KeWaitForSingleObject(a,b,c,d,e) take(a)
#define KeReleaseMutex(a,b) release(a)
#define KeWaitForMultipleObjects(a,b,c,d,e,f,g,h) deliver(a,b,g)
#define PsTerminateSystemThread(s) ((void)0)
#define Op8ThermalPark(s) ((void)0)
static unsigned spin,signalled;
static void KeAcquireSpinLock(KSPIN_LOCK *l,KIRQL *saved){assert(!spin&&!*l);*saved=0;spin=1;*l=1;}
static void KeReleaseSpinLock(KSPIN_LOCK *l,KIRQL saved){assert(spin&&*l&&!saved);spin=0;*l=0;}
static void set_event(KEVENT *e){assert(!spin);*e=1;signalled++;}
static KEVENT StopEvent,PowerChanged;
static LONG64 DemandStamp,DemandPacket,floorEpoch;
static ULONG64 now,PrevTime,lastLpi,epoch,jointToken;
static ULONG retryWake,Paused,PauseReasons,OwnerState,EpssOwner,LiveSensors;
static ULONG StableMismatch[3],ActualCap[3],Down[3],jointLow;
static ULONG Epss[3],hw[3],enable[3],writes,reads,sensors;
static int badSensor,resetEpoch,failRead,denyLpi;
static LONG temperature;
static struct {
    ULONG Cur[3],ReadBack[3],Rows[3],Cap[3],Top[3],Floor[3],SensorMask;
    LONG HotDeciC,GuardDeciC,CurDeciC;
    ULONG PeriodMs,Ticks,Tripped,Errors,Mask,CpuCount,StatsWrites;
} S;
static struct {ULONG Enabled,Packets,BadPackets;} Ppm;
static ULONG64 KeQueryInterruptTime(void){return now;}
static ULONG64 KeQueryInterruptTimePrecise(ULONG64 *qpc){*qpc=now;return now;}
static ULONG64 Op8LpiCheckEpoch(void){return epoch;}
static int GovLock,lease;
static void take(int *l){assert(!*l&&!spin);*l=1;}
static void release(int *l){assert(*l&&!spin);*l=0;}
static int Op8LpiAcquire(void){assert(GovLock&&!lease);return lease=!denyLpi;}
static void Op8LpiRelease(void){release(&lease);}
static int ResumeLpi(void){assert(lease);return !resetEpoch;}
static int CpuPark(ULONG a,BOOLEAN b){(void)a;(void)b;assert(0);return 0;}
static LONG SensorDeciC(int c,int n,int tries){
    assert(!spin&&GovLock&&lease&&tries==1);++sensors;
    return c*16+n==badSensor?0x7fffffff:temperature;
}
static ULONG Rd(ULONG d,ULONG reg){
    assert(!spin&&lease&&GovLock&&d<3&&(reg==R_ENABLE||reg==R_PERF));++reads;
    return reg==R_ENABLE?enable[d]:((failRead&&writes)?31:hw[d]);
}
static void SetRow(int d,ULONG row){
    assert(!spin&&lease&&GovLock&&!Paused&&!StopEvent&&row>S.Cur[d]);
    assert(!floorEpoch&&row<=ActualCap[d]&&row<=S.Top[d]);
    ++writes;S.Cur[d]=hw[d]=row;
}
#include "PpmRise.inc"
#include "listener.inc"
static void init(void) {
    memset(&S,0,sizeof(S));memset(&Ppm,0,sizeof(Ppm));
    spin=signalled=writes=reads=sensors=resetEpoch=denyLpi=0;
    badSensor=-1;temperature=S.CurDeciC=378;
    S.Mask=7;S.PeriodMs=40;S.Ticks=1;S.CpuCount=8;
    S.SensorMask=LiveSensors=OP8_TSENS_REQUIRED;
    S.HotDeciC=700;S.GuardDeciC=750;
    lastLpi=epoch=9;OwnerState=2;EpssOwner=1;Ppm.Enabled=1;
    floorEpoch=8;DemandStamp=DemandPacket=0;jointLow=5;
    retryWake=Paused=PauseReasons=StopEvent=PowerChanged=GovLock=lease=failRead=0;
    for(unsigned i=0;i<3;i++){
        StableMismatch[i]=0;Epss[i]=i;enable[i]=1;
        S.Floor[i]=i==0?4:0;
        S.Top[i]=S.Cap[i]=ActualCap[i]=(unsigned[]){16,17,19}[i];
        S.Rows[i]=S.Top[i]+1;S.Cur[i]=hw[i]=S.ReadBack[i]=(unsigned[]){13,2,2}[i];
    }
    now=PrevTime=1000000;
    RiseInit();RiseArm();
}
static void demand(ULONG a,ULONG b,ULONG c){
    unsigned rows[]={a,b,c};
    OnDemand(NULL,(void*)(uintptr_t)now,(void*)(uintptr_t)Op8PackDemand(7,rows));
}
static void service(void){
    take(&GovLock);assert(Op8LpiAcquire());RiseService(1400000);
    Op8LpiRelease();release(&GovLock);
}
static int phase;
static unsigned regular;
static void Tick(void){
    assert(!spin && lease && GovLock); PrevTime=now;S.Ticks++;regular++;
}
static NTSTATUS deliver(unsigned count,PVOID *events,LARGE_INTEGER *timeout){
    assert(!GovLock&&!spin&&!lease&&events[0]==&StopEvent&&events[1]==&PowerChanged);
    assert(count==((Paused||retryWake)?2:3));
    if(count==3)assert(events[2]==&Rise.event);
    switch(phase++){
    case 0:
        assert(timeout->QuadPart==-400000);now+=400000;return STATUS_TIMEOUT;
    case 1:
        assert(regular==1);now+=10000;demand(16,2,2);
        assert(Rise.event);Rise.event=0;now+=500;return 2;
    case 2:
        assert(writes==1&&hw[0]==16&&timeout->QuadPart==-389500);
        now+=120000;demand(16,17,19);assert(Rise.event);Rise.event=0;return 2;
    case 3:
        assert(writes==3&&timeout->QuadPart==-269500);
        now+=269500;return STATUS_TIMEOUT;
    case 4:
        assert(regular==2&&now==1800000);
        Paused=1;RiseReset(TRUE);return 1;
    case 5:
        assert(!timeout);now+=9000000;demand(16,17,19);assert(!Rise.event);
        Paused=0;RiseReset(TRUE);return 1;
    case 6:
        assert(timeout->QuadPart==-400000&&regular==2);
        now+=400000;return STATUS_TIMEOUT;
    case 7:
        assert(regular==3);StopEvent=1;return 0;
    default:assert(0);return 0;
    }
}
#include "governor.inc"
int main(void){
    init();now+=2000;demand(16,17,19);
    assert(signalled==1&&!writes&&!reads&&!sensors);
    for(int i=0;i<1000;++i){now+=10;demand(16,17,19);}
    assert(signalled==1);service();
    assert(writes==3&&sensors==25&&Rise.stats.lastUs[0]==1000&&jointLow==0);
    assert(hw[0]==16&&hw[1]==17&&hw[2]==19);
    init();demand(16,17,19);now+=400;demand(13,2,2);service();assert(!writes);
    init();demand(16,17,19);now+=500;demand(15,10,11);service();
    assert(writes==3&&hw[0]==15&&hw[1]==10&&hw[2]==11);
    init();ActualCap[2]=9;demand(13,2,19);service();assert(writes==1&&hw[2]==9);
    init();demand(13,2,19);failRead=1;service();assert(Rise.stats.mismatches[2]==1);
    init();now+=10;demand(13,2,19);now--;demand(16,17,2);now+=10;service();
    assert(writes==1&&hw[2]==19);
    init();OnDemand(NULL,(void*)(uintptr_t)now,(void*)1);
    assert(!Rise.event && Ppm.BadPackets==1);
    for(int i=0;i<18;++i){
        init();now+=400;demand(16,17,19);
        switch(i){
        case 0:Paused=1;break;case 1:StopEvent=1;break;case 2:++epoch;break;
        case 3:S.Tripped=1;break;case 4:S.Errors=1;break;case 5:LiveSensors=0;break;
        case 6:badSensor=23;break;case 7:temperature=700;break;case 8:temperature=751;break;
        case 9:retryWake=1;break;case 10:OwnerState=4;break;case 11:hw[0]=11;break;
        case 12:enable[0]=0;break;case 13:S.Cap[0]--;break;case 14:now=1400000;break;
        case 15:StableMismatch[0]=4;break;case 16:PauseReasons=1;break;case 17:EpssOwner=0;break;
        }
        service();assert(writes==0);
    }
    init();RiseReset(FALSE);phase=regular=0;Governor(NULL);
    assert(phase==8&&regular==3&&writes==3&&!lease&&!GovLock);
    puts("PASS: callback coalescing, superseded requests, readback, 18 stop cases, thermal deadlines and park/resume");
    return 0;
}
