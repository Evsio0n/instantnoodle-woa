/* SPDX-License-Identifier: MIT
 *  PoFx perf requests can arrive at
 * DISPATCH_LEVEL. Never wait for a rail or touch VBIF on that thread.
 * Only accept a complete override transaction, not a partial mixed batch.
 */
#include "op8pep.h"
#include "Op8Mdss.h"
#include "Op8Fabric.h"

typedef struct {
    PEPHANDLE handle;
    ULONG64 session;
    ULONG component;
    OP8_MD_VOTE vote;
} MD_JOB;
static KSPIN_LOCK queueLock;
static MD_JOB jobs[12];
static ULONG busy,first,count;
static BOOLEAN stopped;

VOID Op8MdssPerfInit(VOID) { KeInitializeSpinLock(&queueLock); }

VOID Op8MdssPerfStop(VOID)
{
    KIRQL irql;
    KeAcquireSpinLock(&queueLock,&irql);
    stopped=TRUE;
    KeReleaseSpinLock(&queueLock,irql);
}

BOOLEAN Op8MdssPerfBusy(VOID)
{
    KIRQL irql;
    KeAcquireSpinLock(&queueLock,&irql);
    BOOLEAN any=busy!=0;
    KeReleaseSpinLock(&queueLock,irql);
    return any;
}
BOOLEAN Op8MdssPending(VOID)
{
    KIRQL irql;
    KeAcquireSpinLock(&queueLock,&irql);
    BOOLEAN any=count!=0;
    KeReleaseSpinLock(&queueLock,irql);
    return any;
}

BOOLEAN Op8MdssQueue(OP8_OWNED *o,PPEP_REQUEST_COMPONENT_PERF_STATE p)
{
    ULONG c=p->Component;
    if (!Op8MdssBound() || o->Index || !o->KernelHandle || c>=12 ||
        c==1 || c==5 || !p->PerfRequests || !p->PerfRequestsCount ||
        p->PerfRequestsCount>5 || !g_Op8Kernel.Plugin || !g_Op8Kernel.RequestWorker)
        return FALSE;
    MD_JOB j={0};
    j.session=Op8MdssSession();
    if (!j.session) return FALSE;
    j.handle=p->DeviceHandle;
    j.component=c;
    OP8_MD_VOTE *v=&j.vote;
    for (ULONG i=0;i<p->PerfRequestsCount;i++) {
        const PEP_COMPONENT_PERF_STATE_REQUEST *r=p->PerfRequests+i;
        /* VIDEO sets 3 and 4 are separate
         * DDR and LLCC averages. ROTATOR set 3 is an instantaneous
         * SF request on IN2010. Never acknowledge VIDEO clock, reset
         * or enable operations as if they belonged to the MDP. */
        if (c==TrafficVed || (c==TrafficRot && r->Set==3)) {
            if (!g_Op8Features.DisplayBcm || !g_Op8Features.MediaBcm ||
                (c==TrafficVed && g_Op8Features.VideoRate) ||
                (r->Set!=3 && r->Set!=4)) return FALSE;
            const DisplayComponent *spec=Op8DisplaySchema(c);
            if (!spec || r->Set>=spec->sets || spec->set[r->Set].unit!=2 ||
                r->StateIndex>=spec->set[r->Set].count) return FALSE;
            ULONG64 value=spec->set[r->Set].value[r->StateIndex];
            if (c==TrafficVed && r->Set==3 && !v->hasAvg) {
                v->hasAvg=TRUE;v->average=value;v->avgIndex=r->StateIndex;
            } else if (!v->hasPeak) {
                v->hasPeak=TRUE;v->peak=value;v->peakIndex=r->StateIndex;
            } else return FALSE;
            continue;
        }
        if (r->Set==0 && !r->StateIndex && !v->resetZero) v->resetZero=TRUE;
        else if (r->Set==1 && r->StateIndex<2 && !v->override) {
            v->override=TRUE;v->release=!!r->StateIndex;
        } else if (g_Op8Features.DisplayBcm && c==0 && (r->Set==4 || r->Set==5)) {
            /* Only the known internal panel HF
             * route. ROTATOR, MDPBLT and VIDEO do not use this mapping. */
            const DisplayComponent *spec=Op8DisplaySchema(c);
            if (!spec || r->Set>=spec->sets || spec->set[r->Set].unit!=2 ||
                r->StateIndex>=spec->set[r->Set].count) return FALSE;
            ULONG64 value=spec->set[r->Set].value[r->StateIndex];
            if (r->Set==4 && !v->hasAvg) {
                v->hasAvg=TRUE;v->average=value;v->avgIndex=r->StateIndex;
            } else if (r->Set==5 && !v->hasPeak) {
                v->hasPeak=TRUE;v->peak=value;v->peakIndex=r->StateIndex;
            } else return FALSE;
        } else if (r->Set==(c?2u:3u) && !v->clock) {
            /* Only the two witnessed board
             * selectors. Never partially complete an override + rate. */
            /* The optional board port additionally
             * supports the upper PLL0 rates and a return to the boot vote. */
            const DisplayComponent *spec=Op8DisplaySchema(c);
            if (!spec || r->Set>=spec->sets || r->StateIndex>=spec->set[r->Set].count) return FALSE;
            ULONG64 hz=spec->set[r->Set].value[r->StateIndex];
            if (!g_Op8Features.DisplayRate) {
                if (c!=3 || (r->StateIndex!=2 && r->StateIndex!=4)) return FALSE;
            } else if (hz && hz!=300000000 && hz!=345000000 && hz!=460000000 &&
                       !(c==3 && hz==19200000)) return FALSE;
            v->clock=TRUE;v->index=r->StateIndex;v->hz=(ULONG)hz;
        } else return FALSE;
    }
    if ((!v->clock && !v->override && !v->hasPeak && !v->hasAvg) || (v->clock && v->override &&
        (!g_Op8Features.DisplayRate || (v->release && v->hz)))) return FALSE;
    KIRQL irql;
    KeAcquireSpinLock(&queueLock,&irql);
    ULONG bit=1u<<c;
    if (stopped || count>=RTL_NUMBER_OF(jobs) || (busy&bit)) {
        KeReleaseSpinLock(&queueLock,irql);
        return FALSE;
    }
    jobs[(first+count)%RTL_NUMBER_OF(jobs)]=j;
    count++;
    busy|=bit;
    p->Completed=FALSE;
    KeReleaseSpinLock(&queueLock,irql);
    g_Op8Kernel.RequestWorker(g_Op8Kernel.Plugin);
    return TRUE;
}

BOOLEAN Op8MdssWorker(PPEP_WORK w)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !w->WorkInformation) return FALSE;
    KIRQL irql;
    KeAcquireSpinLock(&queueLock,&irql);
    if (!count) { KeReleaseSpinLock(&queueLock,irql);return FALSE; }
    MD_JOB j=jobs[first];
    first=(first+1)%RTL_NUMBER_OF(jobs);
    count--;
    BOOLEAN stop=stopped;
    KeReleaseSpinLock(&queueLock,irql);
    OP8_OWNED *o=Op8Own(j.handle);
    BOOLEAN ok=FALSE;
    if (o && !stop && o->KernelHandle && !o->Index &&
        Op8MdssTransition(o,j.component,j.session,&j.vote)) {
        Op8MdssApplied(o,j.component,&j.vote);
        ok=TRUE;
    }
    KeAcquireSpinLock(&queueLock,&irql);
    busy&=~(1u<<j.component);
    BOOLEAN more=count!=0;
    w->NeedWork=FALSE;
    if (o && o->Registered && o->KernelHandle) {
        PPEP_WORK_INFORMATION result=w->WorkInformation;
        RtlZeroMemory(result,sizeof(*result));
        result->WorkType=PepWorkCompletePerfState;
        result->CompletePerfState.DeviceHandle=o->KernelHandle;
        result->CompletePerfState.Component=j.component;
        result->CompletePerfState.Succeeded=ok;
        w->NeedWork=TRUE;
    }
    KeReleaseSpinLock(&queueLock,irql);
    if (o) ReleaseOwner(o);
    if ((more || g_Op8WorkStats.depth) && g_Op8Kernel.RequestWorker && g_Op8Kernel.Plugin)
        g_Op8Kernel.RequestWorker(g_Op8Kernel.Plugin);
    return TRUE;
}
