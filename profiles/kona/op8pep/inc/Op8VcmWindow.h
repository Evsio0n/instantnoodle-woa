/* SPDX-License-Identifier: MIT
 *  IN2010 The normal status retains all
 * history. A resolved soft CPU limit alone may recover for VCM only, after
 * 1.2 s of fresh, full-sensor governor reports below the 62 C ramp threshold.
 * Record every governor report, including those between frame submissions.
 */
#pragma once
#include "Op8Thermal.h"
typedef struct {
    uint64_t first, latest;
    uint32_t ready;
    /* stalled at 240 MHz after the soft veto
     * cleared. Count unique continuous sensor reports, independently of
     * how often the decoder gets a new picture. Never age across park. */
    uint32_t samplesBelowRamp;
    uint64_t belowRampSince;
    /* A past temperature trip may recover
     * only after continuous acknowledgement by the owning governor. */
    uint64_t releasedStamp;
} Op8VcmWindow;

static inline void Op8VcmReset(Op8VcmWindow *w)
{
    w->first=0;w->latest=0;w->ready=0;
    w->samplesBelowRamp=0;w->belowRampSince=0;w->releasedStamp=0;
}

static inline void Op8VcmSampleOwned(Op8VcmWindow *w,const Op8Thermal *s,uint32_t ownerReleased)
{
    uint32_t released=ownerReleased && s->latched==(Op8Hot|Op8Limited);
    if ((w->releasedStamp!=0)!=(released!=0)) Op8VcmReset(w);
    if (!s->samples || s->mask!=OP8_TSENS_REQUIRED || s->reasons ||
        /* a high decoder temperature can
         * require 240 without the CPU ever reporting a limited row.
         * In that case measure normal recovery too, without relaxing vetoes. */
        (s->latched && s->latched!=Op8Limited && !released) || s->deciC<=-300 || s->deciC>=650 ||
        !s->stamp || s->period<10 || s->period>500) {
        Op8VcmReset(w);
        return;
    }
    if (w->latest && (s->stamp<=w->latest || Op8AgeFault(s->stamp,w->latest,s->period)))
        Op8VcmReset(w);
    if (!w->ready && s->deciC>=620) {
        Op8VcmReset(w);
        return;
    }
    if (s->deciC>=620) {
        w->samplesBelowRamp=0;w->belowRampSince=0;
    } else {
        if (!w->belowRampSince) w->belowRampSince=s->stamp;
        if (w->samplesBelowRamp<UINT32_MAX) ++w->samplesBelowRamp;
    }
    if (!w->first) w->first=s->stamp;
    w->latest=s->stamp;
    w->releasedStamp=released?s->stamp:0;
    if (s->stamp-w->first>=UINT64_C(12000000)) w->ready=1;
}

static inline void Op8VcmSample(Op8VcmWindow *w,const Op8Thermal *s)
{
    Op8VcmSampleOwned(w,s,0);
}
static inline uint32_t Op8VcmRecoveredTrip(const Op8VcmWindow *w,const Op8Thermal *s)
{
    return s->latched==(Op8Hot|Op8Limited) && s->stamp && w->releasedStamp==s->stamp &&
        w->ready && w->latest==s->stamp && s->samples && !s->reasons;
}

static inline uint32_t Op8VcmVeto(const Op8VcmWindow *w,const Op8Thermal *s,uint64_t now)
{
    uint32_t veto=Op8ThermalVeto(s,now);
    if (veto==s->latched && (veto==Op8Limited || Op8VcmRecoveredTrip(w,s)) && !s->reasons &&
        s->mask==OP8_TSENS_REQUIRED && s->deciC > -300 && s->deciC<650 &&
        w->ready && w->latest==s->stamp && w->first && w->latest>=w->first &&
        w->latest-w->first>=UINT64_C(12000000)) return 0;
    return veto;
}

/* Only grant credit for already measured
 * recovery. All checks use the same locked snapshot as the thermal veto. */
static inline uint32_t Op8VcmCoolReads(const Op8VcmWindow *w,const Op8Thermal *s,uint64_t now)
{
    if (Op8VcmVeto(w,s,now) || s->reasons ||
        s->mask!=OP8_TSENS_REQUIRED || !s->samples || !w->ready || w->latest!=s->stamp ||
        s->deciC<=-300 || s->deciC>=620 || !w->belowRampSince || s->stamp<w->belowRampSince ||
        s->stamp-w->belowRampSince<UINT64_C(12000000)) return 0;
    return w->samplesBelowRamp;
}
