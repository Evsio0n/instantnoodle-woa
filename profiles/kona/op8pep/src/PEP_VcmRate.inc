/* SPDX-License-Identifier: MIT
 *  R23 compatibility for the RAM profile with no VCLK
 * handoff. The already powered and activated qcsmmu VCM client owns D0.
 * The board driver reserves the TCU, then raises MX/MMCX before authorising
 * a new rate. The client must read back the PLL before we lower either rail.
 * Never used in a TCU-retention, D3, suspend, or DMA-filter profile.
 */
#include "Op8VcmRate.h"
#include "Op8RatePolicy.h"
#include "Op8VcmLive.h"
/* Numeric records in media.lock, never any
 * system calls to the registry in the request path. */
static ULONG plans[OP8_VIDEO_PLAN_WORDS]={1,20,256,0};
VOID Op8VideoPlanCopy(ULONG *out)
{
    KeWaitForSingleObject(&media.lock,Executive,KernelMode,FALSE,NULL);
    RtlCopyMemory(out,plans,sizeof(plans));
    KeReleaseMutex(&media.lock,FALSE);
}
static unsigned vcmCool;
/* Multiple plans on one sensor report count once. */
static ULONG64 vcmLastSample;
#if defined(OP8_VCM_BW) && OP8_VCM_BW == 2
/* One request per lease, separate from control-plane
 * and voltage votes. All access under media.lock. */
#include "Op8VcmTraffic.h"
static BOOLEAN vcmBandwidthHeld,vcmBandwidthAttempted;
#endif
static NTSTATUS Op8VcmVote(OP8_VCM_RATE *p)
{
    if (media.stopped || media.quarantined || !g_Op8PublishedDevice)
        return STATUS_DEVICE_NOT_READY;
    if (p->operation==Op8VcOpen) {
        if (media.lease || media.serial==MAXULONGLONG || p->lease || p->actual!=240 ||
            !p->width || !p->height || p->width>4096 || p->height>4096 ||
            (ULONG64)p->width*p->height>4096ULL*2304 || !Op8FabricMediaReady() ||
            !Op8VcmHold(TRUE)) return STATUS_DEVICE_BUSY;
        if (!VoteRate(240)) {
            if (!Op8FabricVote(RailVideo,0,0,0) || !Op8VcmHold(FALSE))
                return Quarantine();
            return STATUS_DEVICE_NOT_READY;
        }
#if defined(OP8_VCM_BW) && OP8_VCM_BW == 2
        vcmBandwidthAttempted=FALSE;
#endif
        vcmCool=0;vcmLastSample=0;
        media.opens++;media.thread=KeGetCurrentThread();
        media.width=p->width;media.height=p->height;
        media.lease=p->lease=++media.serial;
        media.loaded=FALSE;media.confirmed=media.rate=p->requested=240;
        return STATUS_SUCCESS;
    }
    if (!p->lease || media.lease!=p->lease || media.thread!=KeGetCurrentThread())
        return STATUS_INVALID_DEVICE_STATE;
    if (p->operation==Op8VcLost || !Op8VcmAlive() || !Op8FabricMediaReady())
        return Quarantine();
    if (p->operation==Op8VcDrop) {
#if defined(OP8_VCM_BW) && OP8_VCM_BW == 2
        /* Drop only after the worker has stopped DMA and reported the
         * baseline PLL. Do not drop the TCU/rail while the result is unknown. */
        if (vcmBandwidthHeld) {
            if (p->actual!=240 || !Op8VcmBandwidth(FALSE)) return Quarantine();
            vcmBandwidthHeld=FALSE;
        }
#endif
        if (p->actual!=240 || !Op8FabricVote(RailVideo,0,0,0) || !Op8VcmHold(FALSE))
            return Quarantine();
        media.closes++;media.thread=NULL;media.lease=0;
        media.confirmed=media.rate=0;media.loaded=FALSE;
        return STATUS_SUCCESS;
    }
    if (p->operation==Op8VcApplied) {
        if (p->actual!=media.rate) return Quarantine();
        if (p->actual<media.confirmed && !VoteRate(p->actual))
            return Quarantine();
        media.confirmed=p->actual;media.loaded=TRUE;
        return STATUS_SUCCESS;
    }
    if (media.confirmed!=p->actual || media.rate!=p->actual)
        return Quarantine();
    if (p->operation==Op8VcCheck) return STATUS_SUCCESS;
    if (p->operation!=Op8VcPlan) return STATUS_INVALID_PARAMETER;
    Op8ThermalRecord temp={0};ULONG clearMs=0,coolReads=Op8VcmThermal(&temp,&clearMs);
    BOOLEAN dark=Op8DisplayDark();
    ULONG original=temp.veto;
    ULONG legacy=Op8CodecTarget(media.width,media.height,g_Op8Features.VideoRate,
                                 temp.sensor.deciC,original,dark);
    BOOLEAN grant=Op8VcmCanResume(&temp,clearMs,media.width,media.height,
                                 g_Op8Features.VideoRate,dark);
    if(grant)temp.veto=0;
#if defined(OP8_VCM_BW) && OP8_VCM_BW == 2
    /* No display/decoder request is synthesized in PoFx. Only the actual
     * decode worker gets here, after Open and before its first input packet.
     * Missing ACPI rows or a pre-send refusal retain the prior clock path. */
    /* started limited then recovered. Defer the
     * attempt until eligible, but never reissue a refused bus operation
     * on every frame. An attempt is associated with this lease only. */
    if (!vcmBandwidthAttempted && !vcmBandwidthHeld && !temp.veto && (temp.sensor.deciC<650 || grant) &&
        !dark && Op8VcmUhd(media.width,media.height)) {
        vcmBandwidthAttempted=TRUE;
        vcmBandwidthHeld=Op8VcmBandwidth(TRUE);
        if (!Op8FabricMediaReady()) return Quarantine();
    }
#endif
    p->deciC=temp.sensor.deciC;p->temperatureVeto=temp.veto;
    ULONG request=Op8CodecTarget(media.width,media.height,g_Op8Features.VideoRate,
                                temp.sensor.deciC,temp.veto,dark);
    /* Account for valid cool plan samples while
     * the full TSENS window is settling. The last step still needs a new
     * plan with a clear veto. Never request a rail, clock or BW increase
     * on a veto. A current limit or sensor fault resets the streak. */
    ULONG next;
    /* lost both waiting intervals at startup.
     * Include 444 MHz only for a UHD lease for which the normal policy
     * would actually choose that rate. This is sample bookkeeping only.
     * The live request above continues to enforce every veto and limit. */
    ULONG ceiling=g_Op8Features.VideoRate;
    BOOLEAN uhd=(ceiling==338 || ceiling==444) &&
        media.width>=3840 && media.height>=2160;
    /* When a thermal downshift is already
     * cleared by the owner, use the fully measured TSENS window. A late
     * frame cannot buy a new sample or override any current limit. */
    /* A complete 1.2 second window with no active cap is already
     * the ramp proof. Do not impose 12 additional decoder polls. */
    if(grant) {
        request=next=ceiling;
        vcmCool=0;
    } else if (media.loaded && p->actual==240 && uhd && request==ceiling &&
        /* Temperature alone can be the
         * reason the decoder first loaded at its baseline. */
        !temp.veto && !temp.sensor.reasons &&
        /* coolReads also carries fresh
         * owner-confirmed recovery. Other historical faults never qualify. */
        (!temp.sensor.latched || temp.sensor.latched==Op8Limited ||
         temp.sensor.latched==(Op8Hot|Op8Limited)) &&
        temp.sensor.stamp>vcmLastSample && !dark && temp.sensor.deciC<620 &&
        coolReads>=Op8CodecRiseSamples) {
        next=request;
        vcmCool=0;
    } else if (media.loaded && p->actual==240 && uhd &&
        Op8CodecTarget(media.width,media.height,ceiling,temp.sensor.deciC,0,dark)==ceiling &&
        temp.veto==Op8Limited && temp.sensor.latched==Op8Limited && !temp.sensor.reasons &&
        temp.sensor.mask==OP8_TSENS_REQUIRED && temp.sensor.samples &&
        !Op8AgeFault(temp.now,temp.sensor.stamp,temp.sensor.period) &&
        temp.sensor.deciC > -300 && temp.sensor.deciC<620) {
        if (temp.sensor.stamp>vcmLastSample && vcmCool<Op8CodecRiseSamples-1) ++vcmCool;
        next=p->actual;
    } else if (request>p->actual && p->actual==240 && media.loaded &&
               temp.sensor.stamp && temp.sensor.stamp==vcmLastSample) {
        next=p->actual;
    } else {
        next=Op8CodecPlan(p->actual,request,temp.sensor.deciC,&vcmCool,media.loaded);
    }
    vcmLastSample=temp.sensor.stamp;
    if (next<p->actual) media.thermal++;
    if (next>p->actual && !VoteRate(next)) {
        if (!VoteRate(p->actual) || !Op8FabricMediaReady())return Quarantine();
        next=p->actual;
    }
    ULONG seq=++plans[3];
    ULONG64 stamp=(ULONG64)KeQueryPerformanceCounter(NULL).QuadPart;
    ULONG entry[20]={seq,(ULONG)media.lease,(ULONG)stamp,(ULONG)(stamp>>32),
        temp.sensor.samples,(ULONG)temp.sensor.deciC,temp.sensor.reasons,temp.sensor.latched,
        original,temp.veto,clearMs,legacy,p->actual,request,next,grant,dark,
        media.width,media.height,(ULONG)((temp.now-temp.sensor.stamp)/10000)};
    RtlCopyMemory(plans+4+20*((seq-1)%256),entry,sizeof(entry));
    media.rate=p->requested=next;
    return STATUS_SUCCESS;
}
static VOID VcmRequest(PVOID ctx,PVOID tag,PVOID data)
{
    UNREFERENCED_PARAMETER(ctx);
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || (ULONG_PTR)tag!=OP8_VCM_TAG || !data) return;
    OP8_VCM_RATE *p=data;
    if (p->size!=sizeof(*p))return;
    KeWaitForSingleObject(&media.lock,Executive,KernelMode,FALSE,NULL);
    p->status=media.last=Op8VcmVote(p);
    if (p->status!=STATUS_SUCCESS)media.declined++;
    KeReleaseMutex(&media.lock,FALSE);
}
