/* SPDX-License-Identifier: MIT
 *  small benefit from thread placement.
 * Service an upward PPM request on the existing EPSS worker without waiting
 * for the next utilization sample. No new owner, timer, rail or frequency.
 * Rise.lock serializes callback packets only. No MMIO or waits under it.
 */
typedef struct {
    ULONG version, periods, wakes, rejected, applied[3], mismatches[3];
    ULONG peakUs[3], lastUs[3];
    ULONG64 sumUs[3];
} OP8_RISE_STATS;
C_ASSERT(sizeof(OP8_RISE_STATS)==88);
static struct {
    KSPIN_LOCK lock;
    KEVENT event;
    ULONG armed, pending, previous[3], ceiling[3];
    ULONG64 stamp[3],signalledAt[3];
    OP8_RISE_STATS stats;
} Rise;

static VOID RiseInit(VOID)
{
    RtlZeroMemory(&Rise,sizeof(Rise));
    KeInitializeSpinLock(&Rise.lock);
    KeInitializeEvent(&Rise.event,SynchronizationEvent,FALSE);
    Rise.stats.version=1;
}

static ULONG64 ReadDemand(ULONG64 *stamp)
{
    KIRQL irql;
    KeAcquireSpinLock(&Rise.lock,&irql);
    *stamp=(ULONG64)DemandStamp;
    ULONG64 p=(ULONG64)DemandPacket;
    KeReleaseSpinLock(&Rise.lock,irql);
    return p;
}

static VOID StoreDemand(ULONG64 packet,ULONG64 stamp)
{
    BOOLEAN notify=FALSE;
    KIRQL irql;
    if (!stamp || stamp>KeQueryInterruptTime()) return;
    KeAcquireSpinLock(&Rise.lock,&irql);
    if (stamp>=(ULONG64)DemandStamp) {
        ULONG64 previous=(ULONG64)DemandPacket;
        InterlockedExchange64(&DemandPacket,(LONG64)packet);
        InterlockedExchange64(&DemandStamp,(LONG64)stamp);
        /* Repeated perf checks refresh the ordinary row lease only.
         * A domain may trigger at most one early wake per sampling period. */
        if (packet!=previous && Rise.armed && !Paused) {
            for (unsigned i=0;i<3;i++) {
                ULONG bit=1u<<i;
                if (!(Rise.armed&bit)) continue;
                unsigned row=Op8DemandRow(packet,stamp,stamp,i,S.Rows[i]);
                unsigned old=Op8DemandRow(previous,stamp,stamp,i,S.Rows[i]);
                if (row==32 || row<=Rise.previous[i] || (old!=32 && row<=old)) continue;
                if (Rise.ceiling[i]<=Rise.previous[i]) continue;
                if (!Rise.pending) notify=TRUE;
                Rise.pending|=bit;
                Rise.armed&=~bit;
                Rise.stamp[i]=stamp;
                /* Use the precise clock for delays,
                 * preserve interrupt-tick units for all existing leases. */
                ULONG64 qpc;
                Rise.signalledAt[i]=KeQueryInterruptTimePrecise(&qpc);
            }
        }
    }
    KeReleaseSpinLock(&Rise.lock,irql);
    if (notify) KeSetEvent(&Rise.event,IO_NO_INCREMENT,FALSE);
}

/* GovLock held. Discard pending hints across an idle or power transition.
 * Never turn an event into fresh telemetry. */
static VOID RiseReset(BOOLEAN discard)
{
    KIRQL irql;
    KeAcquireSpinLock(&Rise.lock,&irql);
    Rise.armed=Rise.pending=0;
    if (discard) {
        InterlockedExchange64(&DemandStamp,0);
        InterlockedExchange64(&DemandPacket,0);
    }
    KeReleaseSpinLock(&Rise.lock,irql);
    KeClearEvent(&Rise.event);
}

static BOOLEAN RiseEligible(VOID)
{
    return Ppm.Enabled && OwnerState==2 && EpssOwner && S.Mask==7 &&
        S.CpuCount==8 && S.Ticks && !S.Tripped && !S.Errors &&
        LiveSensors==OP8_TSENS_REQUIRED && S.CurDeciC<S.HotDeciC &&
        !Paused && !PauseReasons && !retryWake && !KeReadStateEvent(&StopEvent) &&
        lastLpi==Op8LpiCheckEpoch();
}

static VOID RiseArm(VOID)
{
    if (!RiseEligible()) return;
    KIRQL irql;
    KeAcquireSpinLock(&Rise.lock,&irql);
    for (unsigned i=0;i<3;i++) {
        Rise.previous[i]=S.Cur[i];
        Rise.ceiling[i]=ActualCap[i];
        if (S.Cur[i]<ActualCap[i] && S.ReadBack[i]==S.Cur[i] &&
            S.Cap[i]==S.Top[i] && !StableMismatch[i]) Rise.armed|=1u<<i;
    }
    KeReleaseSpinLock(&Rise.lock,irql);
    ++Rise.stats.periods;
}

/* Passive worker with GovLock and LPI admission held. Re-read all live
 * thermal inputs. An invalid, hot or late sample leaves control to Tick.
 * No sampling statistics or governor hysteresis are advanced here. */
static VOID RiseService(ULONG64 deadline)
{
    ULONG pending;
    ULONG64 since[3],started[3];
    KIRQL irql;
    KeAcquireSpinLock(&Rise.lock,&irql);
    pending=Rise.pending;
    Rise.pending=0;
    for (unsigned i=0;i<3;i++) {
        since[i]=Rise.stamp[i];started[i]=Rise.signalledAt[i];
    }
    KeReleaseSpinLock(&Rise.lock,irql);
    if (!pending) return;
    ++Rise.stats.wakes;
    if (!RiseEligible() || S.SensorMask!=OP8_TSENS_REQUIRED) goto reject;
    for (unsigned bit=0;bit<2u*NSENS;bit++) if ((S.SensorMask>>bit)&1u) {
        LONG t=SensorDeciC((int)(bit/NSENS),(int)(bit%NSENS),1);
        if (t<=-300 || t>=S.HotDeciC || t>=S.GuardDeciC) goto reject;
#ifdef OP8_THERMAL_ZONES
        /* Keep the shared sensor veto on early
         * PPM notifications while the 19821 CPU zones use 75 C. */
        if (!((bit>=1 && bit<=4) || (bit>=7 && bit<=14)) && t>=SharedHot(&S))goto reject;
#endif
    }
    for (unsigned i=0;i<3;i++) {
        if (!(pending&(1u<<i))) continue;
        if (!RiseEligible() || StableMismatch[i] || S.Cap[i]!=S.Top[i]) goto reject;
        ULONG enable=Rd(Epss[i],R_ENABLE),actual=Rd(Epss[i],R_PERF);
        if (enable==MAXULONG || !(enable&1) || actual!=S.Cur[i] || actual>=S.Rows[i]) goto reject;
        ULONG64 stamp,packet=ReadDemand(&stamp),now=KeQueryInterruptTime();
        if (!since[i] || since[i]<PrevTime || stamp<since[i] || stamp>now ||
            now>=deadline || now-PrevTime>=(ULONG64)S.PeriodMs*10000) goto reject;
        ULONG request=Op8DemandRow(packet,stamp,now,i,S.Rows[i]);
        if (request==32 || request<=S.Cur[i]) continue;
        ULONG want=request<ActualCap[i]?request:ActualCap[i];
        if (want<=S.Cur[i] || want>S.Top[i] || want<S.Floor[i]) continue;
        if (stamp!=(ULONG64)InterlockedCompareExchange64(&DemandStamp,0,0) ||
            packet!=(ULONG64)InterlockedCompareExchange64(&DemandPacket,0,0)) goto reject;
        InterlockedExchange64(&floorEpoch,0);
        jointLow=0;
        SetRow((int)i,want);
        Down[i]=0;
        S.ReadBack[i]=Rd(Epss[i],R_PERF);
        if (S.ReadBack[i]!=want) {
            ++Rise.stats.mismatches[i];
            goto reject;
        }
        ULONG64 qpc,at=KeQueryInterruptTimePrecise(&qpc);
        ULONG us=at>=started[i]?(ULONG)((at-started[i])/10):0;
        Rise.stats.lastUs[i]=us;
        Rise.stats.sumUs[i]+=us;
        if (us>Rise.stats.peakUs[i]) Rise.stats.peakUs[i]=us;
        ++Rise.stats.applied[i];
    }
    return;
reject:
    ++Rise.stats.rejected;
}
