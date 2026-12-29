/* SPDX-License-Identifier: MIT */
#include "Op8VcmLive.h"
#include "Op8VcmWindow.h"
#include "Op8RatePolicy.h"
#include <stdio.h>
#include <assert.h>
static Op8VcmWindow w;
static Op8VcmClearRun run;
static Op8ThermalRecord r;
static uint64_t now=1000000;
static unsigned ms;
static int step(unsigned flags,int heat){
    now+=400000;r.now=now;
    Op8ReceiveThermal(&r.sensor,now,now,Op8PackThermal(OP8_TSENS_REQUIRED,heat,40,flags));
    Op8VcmSampleOwned(&w,&r.sensor,0);
    Op8VcmObserveClear(&run,&r.sensor);
    r.veto=Op8VcmVeto(&w,&r.sensor,now);
    ms=Op8VcmClearMs(&run,&r.sensor,now);
    return Op8VcmCanResume(&r,ms,3840,2160,444,0);
}
int main(void) {
    assert(!step(Op8Limited,714));
    for(int i=0;i<30;i++)assert(!step(0,450));
    assert(step(0,450));assert(ms==1200);
    int original=0,changed=0;
    for(int j=0;j<500;j++){
        int heat=(int[]){680,450,554,558,608,632}[j%6];
        int live=step(0,heat);
        assert(!r.sensor.reasons && r.sensor.latched==8);
        original+=Op8CodecTarget(3840,2160,444,heat,r.veto,0)==240;
        changed+=!live;
        assert(!Op8VcmCanResume(&r,ms,3840,2160,444,1));
        assert(!Op8VcmCanResume(&r,ms,1920,1080,444,0));
    }
    printf("interleaved clean samples (20 s), legacy low %d, corrected low %d\n",original,changed);
    assert(original==500 && !changed);
    for(unsigned i=1;i<=Op8NoBudget;i*=2){
        Op8ThermalRecord alt=r;alt.sensor.reasons=i;
        assert(!Op8VcmCanResume(&alt,ms,3840,2160,444,0));
        if(i!=8) {
            alt=r;alt.veto|=i;assert(!Op8VcmCanResume(&alt,ms,3840,2160,444,0));
            alt=r;alt.sensor.latched|=i;assert(!Op8VcmCanResume(&alt,ms,3840,2160,444,0));
        }
    }
    assert(!step(Op8Limited,510) && ms==0);
    assert(!step(0,710));assert(!step(0,520));
    for(int i=0;i<30;i++)step(0,530);
    assert(ms==1200);
    r.now+=1200001;
    assert(!Op8VcmCanResume(&r,ms,3840,2160,444,0));
    r.sensor.mask=0;assert(!step(Op8Hot,751));
    for(int i=0;i<40;i++)assert(!step(0,450));
    puts("PASS live limit, 1.2 s release, packet veto, age, real trip, screen state and non-UHD");
}
