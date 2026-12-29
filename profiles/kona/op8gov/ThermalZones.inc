/* SPDX-License-Identifier: MIT
 *  compare with the IN2010 Android thermal maps.
 * 19821/kona-thermal-overlay.dtsi lines 130-300: TSENS0 7..12 cool
 * the CPU4 policy and 13..14 the CPU7 policy. kona-thermal.dtsi also
 * routes 7..14 to cpu7_notify. Only the sensor grouping is shared
 * with the platform. The cap mechanism uses the Windows EPSS tables.
 * CPU0..3 use 1..4. CPUSS, GPU, memory and all other sensors are shared.
 * Use the existing thresholds and maximum across all sensors for the
 * firmware guard, sensor-loss path and every non-CPU thermal client.
 */
#pragma once
typedef struct {
    LONG local[3], shared;
    ULONG64 down[3], up[3];
} OP8_ZONE_POLICY;

static void ZoneReset(OP8_ZONE_POLICY *z, ULONG64 now)
{
    for (unsigned d=0; d<3; ++d) z->up[d]=z->down[d]=now;
}
static void ZoneBegin(OP8_ZONE_POLICY *z)
{
    z->shared=z->local[0]=z->local[1]=z->local[2]=-1000;
}
static void ZoneObserve(OP8_ZONE_POLICY *z, int ctl, int n, LONG temp)
{
    if (temp<=-300 || temp>=1500) return;
    if (!ctl && n>=1 && n<=4) {
        if (temp>z->local[0]) z->local[0]=temp;
    } else if (!ctl && n>=7 && n<=14) {
        if (n<=12 && temp>z->local[1]) z->local[1]=temp;
        if (temp>z->local[2]) z->local[2]=temp;
    } else if (temp>z->shared) z->shared=temp;
}

/* the higher Android CPU trip.
 * 19821 cpu-1-0..7-step use 75 C with 5 C hysteresis. Apply that window
 * as the first CPU action, retaining the Windows PERF limit mechanism.
 * The Android 85 C cooling layer is not a safe replacement for the
 * existing 80 C maximum guard. Keep all non-CPU thresholds unchanged. */
static LONG SharedHot(const GOV_STATS *s) { return s->HotDeciC<700?s->HotDeciC:700; }
static LONG SharedCool(const GOV_STATS *s) { return s->CoolDeciC<650?s->CoolDeciC:650; }
static LONG SharedGuard(const GOV_STATS *s) { return s->GuardDeciC<750?s->GuardDeciC:750; }

static BOOLEAN ZoneFallback(const OP8_ZONE_POLICY *z,const GOV_STATS *s,LONG hot,BOOLEAN whole)
{
    if (!whole || s->Errors || s->Mask!=7 || s->CpuCount!=8 || z->shared<=-300) return 1;
    LONG seen=z->shared;
    for (unsigned d=0;d<3;d++) {
        if(z->local[d]<=-300)return 1;
        if(z->local[d]>seen)seen=z->local[d];
    }
    return seen!=hot;
}
static BOOLEAN ZoneHard(const OP8_ZONE_POLICY *z,const GOV_STATS *s,LONG hot,BOOLEAN whole)
{
    return hot>=s->GuardDeciC || z->shared>=SharedGuard(s) ||
        (hot>=SharedGuard(s) && ZoneFallback(z,s,hot,whole));
}

static void ZoneApply(OP8_ZONE_POLICY *z, GOV_STATS *s, ULONG64 t, LONG hot, BOOLEAN whole)
{
    BOOLEAN fallback=ZoneFallback(z,s,hot,whole);
    LONG common=fallback?hot:z->shared;
    BOOLEAN spread=fallback || s->Tripped || hot>=s->GuardDeciC;
    for (unsigned i=0;i<3;i++)
        if(z->local[i]>=s->HotDeciC && s->Cap[i]<=s->Floor[i])spread=1;
    for (int d=0; d<3; ++d) {
        LONG v=spread?hot:z->local[d];
        LONG excess=v-s->HotDeciC;
        if (common-SharedHot(s)>excess)excess=common-SharedHot(s);
        if (excess>=0) {
            if (t-z->down[d] < (ULONG64)s->StepMs*10000) continue;
            ULONG step=1+(ULONG)excess/s->StepDeciC;
            z->down[d]=t;
            ULONG next=s->Cap[d]>s->Floor[d]+step?s->Cap[d]-step:s->Floor[d];
            s->Cap[d]=next;
            if (next<s->CapMin[d]) s->CapMin[d]=next;
        } else if (!fallback && !s->Tripped && common<SharedCool(s) && hot<s->HotDeciC &&
                   v<s->CoolDeciC && t-z->up[d]>=5000000) {
            /* Do not restore a cooler domain while
             * any monitored region is still calling for more cooling. */
            z->up[d]=t;
            if (s->Cap[d]<s->Top[d]) ++s->Cap[d];
        }
    }
}
