/* SPDX-License-Identifier: MIT
 *  fix VP9 veto 8 without changing op8gov.
 * reports Hot=700, Cool=650, Guard=750 deciC. A CPU re-entry
 * criterion must not become an independent video trip on a clean grant.
 * Preserve for any true trip or non-thermal fault. No voltage, CPU
 * limits, thermal packets, monitors or thermal stop conditions are changed.
 */
#pragma once
#include "Op8Thermal.h"
typedef struct {
    uint64_t first,last;
    uint32_t samples,resets;
} Op8VcmClearRun;
enum { VcmBoardSoftEdge=700,VcmStableMs=1200 };
static inline int Op8VcmLiveGrant(const Op8Thermal *s) {
    return s->samples && s->mask==OP8_TSENS_REQUIRED && s->stamp &&
        s->period>=10 && s->period<=500 && !s->reasons &&
        !(s->latched & ~Op8Limited) && s->deciC > -300 && s->deciC<VcmBoardSoftEdge;
}
static inline void Op8VcmObserveClear(Op8VcmClearRun *w,const Op8Thermal *s) {
    int clean=Op8VcmLiveGrant(s);
    if(!clean || (w->last && (s->stamp<=w->last || Op8AgeFault(s->stamp,w->last,s->period)))) {
        w->first=w->last=0;w->samples=0;w->resets++;
    }
    if(!clean)return;
    if(!w->first)w->first=s->stamp;
    w->last=s->stamp;
    if(w->samples!=UINT32_MAX)w->samples++;
}
static inline unsigned Op8VcmClearMs(const Op8VcmClearRun *w,const Op8Thermal *s,uint64_t now) {
    if(!Op8VcmLiveGrant(s) || !w->first || w->last!=s->stamp || w->last<w->first ||
       Op8AgeFault(now,s->stamp,s->period) || w->samples<12)return 0;
    uint64_t ms=(w->last-w->first)/10000u;
    return ms>UINT32_MAX?UINT32_MAX:(unsigned)ms;
}
static inline unsigned Op8VcmCanResume(const Op8ThermalRecord *p,unsigned clearMs,
                                       unsigned width,unsigned height,unsigned cap,int dark) {
    return cap==444 && width>=3840 && height>=2160 && width<=4096 && height<=2304 &&
           !dark && clearMs>=VcmStableMs && !(p->veto & ~Op8Limited) &&
           Op8VcmLiveGrant(&p->sensor) && !Op8AgeFault(p->now,p->sensor.stamp,p->sensor.period);
}
