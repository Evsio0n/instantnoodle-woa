/* 2026-12-14: Serialized GPU0 worker, one context per D0 epoch. */
#pragma once
#include <stdint.h>
#include "Op8Demand.h"

typedef struct { const char *name; unsigned unit,count; const uint64_t *value; } DisplaySet;
typedef struct { unsigned idle,sets; DisplaySet set[6]; } DisplayComponent;
typedef struct { unsigned set,index; } DisplayChange;
typedef struct { unsigned valid,index[6]; } DisplayPerf;
enum DisplayResource {
    DspMmcxHz, DspMdssGdsc,
    DspBandwidth, DspInstant=DspBandwidth+12,
    DspPort0Min=DspInstant+12, DspPort1Min, DspRegMin, DspAhb, DspHfAxi, DspSfAxi, DspMdpHz, DspVsyncHz, DspCount
};
enum { DspScanMask=0xfc1, DspMdpMask=0xfc5 };
typedef struct {
    uint64_t value[DspCount];
    unsigned power,clock,scan;
} DisplayPlan;
typedef struct {
    void *context;
    int (*admit)(void *,uint64_t,uint64_t,unsigned,const DisplayPlan *);
    int (*read)(void *,uint64_t,unsigned,uint64_t *);
    int (*replace)(void *,uint64_t,unsigned,uint64_t,uint64_t);
} DisplayOwner;
typedef struct {
    uint64_t epoch;
    DisplayPerf perf[12];
    DisplayPlan held;
    DisplayOwner owner;
    unsigned busy,fault;
} DisplayState;
const DisplayComponent *Op8DisplaySchema(unsigned c);
int Op8DisplayCapture(DisplayPerf *,unsigned,const DisplayChange *,unsigned);
int Op8DisplayValue(const DisplayPerf *,unsigned,unsigned,uint64_t *);
int Op8DisplayPlan(const DisplayState *,uint32_t,DisplayPlan *);
int Op8DisplaySync(DisplayState *,uint64_t,uint64_t,unsigned);

/* 2026-12-14: Observation only, no shared MDP votes. */
enum DisplayGap { DspRotDisabled=1,DspVideoOwner=2,DspNoBlock=4,DspRateMismatch=8,DspIncomplete=16 };
typedef struct { unsigned power,clock,gaps; uint64_t hz,axi,llc; } DisplayEngine;
int Op8DisplayEngine(const DisplayState *,uint32_t,unsigned,DisplayEngine *);
