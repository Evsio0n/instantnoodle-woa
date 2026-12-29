/* SPDX-License-Identifier: MIT
 * Exercise a cleared live state alongside the historical
 * Op8Limited. Only the VCM consumer can recover; trace stays immutable. */
#include <assert.h>
#include <stdio.h>
#include "Op8VcmWindow.h"
#include "Op8RatePolicy.h"
static uint64_t t=1000000;
static Op8Thermal s;
static Op8VcmWindow w;
static unsigned sample(int temp,unsigned flags) {
    t+=400000;
    Op8ReceiveThermal(&s,t,t,Op8PackThermal(OP8_TSENS_REQUIRED,temp,40,flags));
    Op8VcmSample(&w,&s);
    return Op8VcmVeto(&w,&s,t);
}
static void wait_full(void) {
    for(unsigned i=0;i<30;i++)assert(sample(505,0)==Op8Limited);
    assert(sample(505,0)==0&&w.ready);
    assert(s.latched==Op8Limited&&s.reasons==0&&Op8ThermalVeto(&s,t)==Op8Limited);
}
int main(void) {
    assert(Op8VcmVeto(&w,&s,t)==Op8NoSample);
    assert(sample(485,0)==0);
    assert(sample(721,Op8Limited)==Op8Limited);
    assert(sample(508,0)==Op8Limited);
    for(unsigned i=0;i<20;i++)assert(sample(575,0)==Op8Limited);
    assert(sample(620,0)==Op8Limited&&!w.first);
    wait_full();
    assert(Op8VcmVeto(&w,&s,t+1200001)&Op8Late);
    assert(sample(630,0)==0);
    assert(sample(650,0)==Op8Limited);
    wait_full();
    /* Same telemetry and epoch change invalidates evidence. */
    Op8VcmReset(&w);
    assert(Op8VcmVeto(&w,&s,t)==Op8Limited);
    wait_full();
    for(unsigned flag=1;flag<=Op8NoBudget;flag<<=1){
        Op8Thermal changed=s;
        changed.reasons=flag;
        assert(Op8VcmVeto(&w,&changed,t)&flag);
        if(flag!=Op8Limited){
            changed.reasons=0;
            changed.latched|=flag;
            assert(Op8VcmVeto(&w,&changed,t)&flag);
        }
    }
    unsigned cool=0,rate=240;
    unsigned target=Op8CodecTarget(3840,2160,338,s.deciC,Op8VcmVeto(&w,&s,t),0);
    assert(target==338);
    rate=Op8CodecPlan(rate,target,s.deciC,&cool,0);assert(rate==338);
    unsigned veto=sample(600,Op8Limited);
    assert(veto==Op8Limited);
    target=Op8CodecTarget(3840,2160,338,s.deciC,veto,0);
    rate=Op8CodecPlan(rate,target,s.deciC,&cool,1);assert(rate==240);
    wait_full();
    assert(sample(751,0)&Op8Hot);
    for(unsigned i=0;i<100;i++)assert(sample(360,0)&Op8Hot);
    puts("PASS: history, 1.2s ramp, stale sample, 12 veto bits, new limit, hard trip stays latched");
}
