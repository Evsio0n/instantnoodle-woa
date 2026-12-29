/* SPDX-License-Identifier: MIT */
/* Exercise the production temperature routing
 * and protection decisions without creating a phone workload. */
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
typedef uint32_t ULONG;
typedef uint64_t ULONG64;
typedef int32_t LONG;
typedef unsigned char BOOLEAN;
typedef struct {
    ULONG Mask,CpuCount,Errors,Tripped,StepMs,StepDeciC;
    LONG GuardDeciC,HotDeciC,CoolDeciC;
    ULONG Cap[3],Top[3],Floor[3],CapMin[3];
} GOV_STATS;
#include "ThermalZones.inc"
static const GOV_STATS initial={7,8,0,0,50,15,800,750,700,{16,17,19},{16,17,19},{4,0,0},{16,17,19}};
static OP8_ZONE_POLICY z;
static GOV_STATS s;
static void frame(int sensor,LONG temp,ULONG64 time,BOOLEAN whole){
    ZoneBegin(&z);
    for (int i=0;i<25;i++)ZoneObserve(&z,i/16,i%16,i==sensor?temp:575);
    ZoneApply(&z,&s,time,temp,whole);
}
static void reset(void){s=initial;ZoneReset(&z,0);}

int main(void){
    for(int i=0;i<25;i++) {
        int cpu=(i>=1 && i<=4) || (i>=7 && i<=14);
        int group=!cpu?7:(i<=4?1:(i<13?6:4));
        int hot=cpu?750:700, guard=cpu?800:750,cool=cpu?700:650;
        reset();
        frame(i,hot-1,700000,1);
        assert(!memcmp(s.Cap,s.Top,sizeof s.Cap));
        frame(i,hot,1000000,1);
        for(int d=0;d<3;d++)assert(s.Cap[d]==s.Top[d]-((group>>d)&1));
        frame(i,hot+30,1350000,1);
        for(int d=0;d<3;d++)assert(s.Cap[d]==s.Top[d]-((group>>d)&1));
        frame(i,hot+30,1850000,1);
        for(int d=0;d<3;d++)assert(s.Cap[d]==s.Top[d]-4*((group>>d)&1));
        frame(i,cool,9000000,1);
        for(int d=0;d<3;d++)assert(s.Cap[d]==s.Top[d]-4*((group>>d)&1));
        frame(i,cool-1,10000000,1);
        for(int d=0;d<3;d++)assert(s.Cap[d]==s.Top[d]-3*((group>>d)&1));
        reset();frame(i,guard-1,1000000,1);
        assert(!ZoneHard(&z,&s,guard-1,1));
        frame(i,guard,1600000,1);assert(ZoneHard(&z,&s,guard,1));
        reset();frame(i,750,1000000,0);assert(ZoneHard(&z,&s,750,0));
        for(int d=0;d<3;d++)assert(s.Cap[d]<s.Top[d]);
        reset();frame(i,750,1000000,1);s.Tripped=1;
        ULONG saved[3];memcpy(saved,s.Cap,sizeof saved);frame(i,600,9000000,1);
        assert(!memcmp(saved,s.Cap,sizeof saved));
        for(int k=2;k<65;k++)frame(i,780,8000000ULL*k,1);
        for(int d=0;d<3;d++)assert(s.Cap[d]==s.Floor[d]);
    }
    reset();ZoneBegin(&z);
    for(int i=0;i<25;i++)ZoneObserve(&z,i/16,i%16,550);
    ZoneObserve(&z,0,7,751);ZoneObserve(&z,0,14,789);
    ZoneApply(&z,&s,800000,789,1);
    assert(s.Cap[0]==16&&s.Cap[1]==16&&s.Cap[2]==16);
    ZoneObserve(&z,1,3,751);
    assert(ZoneHard(&z,&s,789,1));
    puts("PASS 25 channels, 75/70/80 CPU, 70/65/75 shared, cadence, release, mixed sensors and guard");
}
