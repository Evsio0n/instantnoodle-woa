/* SPDX-License-Identifier: MIT
 *  Pause the host workers for a shared
 * TCU transition. This does not stop a Q6 or imply DSP DMA is idle.
 * A remote fence and retained GLINK context remain mandatory.
 */
#pragma once
#define OP8_PARK_AUDIO L"\\Callback\\IN2010AdspPark1"
#define OP8_PARK_SENSOR L"\\Callback\\IN2010SlpiPark1"
#define OP8_PARK_TAG 0x50414b31u
#define OP8_WAKE_TAG 0x44535731u
/* Old participants reject the drain
 * opcode. A pause from a previous build must not satisfy this contract. */
#define OP8_AUDIO_WAKE_TAG 0x44534157u
#define OP8_PARK_ACK_TAG 0x44534132u
#define OP8_QUIET_TAG 0x44535132u
/* Only a worker that relinquished
 * the IPCC receive side may accept the IRQ-backed variant. */
#define OP8_DSP_PULSE_TAG 0x44534951u
enum { ParkRequest=1,ParkPoll,ParkResume,ParkDrain,ParkGuarded,ParkIsolate,ParkReclaim,ParkIpcc };
enum { ParkFree=0,ParkPending,ParkHeld,ParkBusy };
typedef struct {ULONG64 epoch; ULONG client,op,state; NTSTATUS result;} OP8_PARK_MESSAGE;

static inline NTSTATUS Op8ParkObject(ULONG client,PCALLBACK_OBJECT *object)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attr;
    RtlInitUnicodeString(&name,client==1?OP8_PARK_AUDIO:OP8_PARK_SENSOR);
    InitializeObjectAttributes(&attr,&name,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,NULL,NULL);
    return ExCreateCallback(object,&attr,TRUE,FALSE);
}
#ifdef OP8_DSP_CLIENT
static struct {
    KSPIN_LOCK lock;
    KEVENT resume,requestWake,io;
    PCALLBACK_OBJECT object;
    PVOID subscription;
    ULONG64 epoch;
    volatile LONG state;
    /* Reclaim requires a new request
     * understood by both workers and a fresh, unchanged remote edge. */
    BOOLEAN returning,guarded,reclaim;
    volatile LONG revoked;
    volatile LONG isolated,pulses;
} park;

static BOOLEAN ParkTransport(BOOLEAN capture);
static BOOLEAN ParkPeerIntact(VOID);
static inline BOOLEAN ParkReclaimAt(ULONG64 epoch)
{
    KIRQL old;
    KeAcquireSpinLock(&park.lock,&old);
    BOOLEAN reclaim=park.reclaim && epoch && epoch==park.epoch && park.state==ParkPending &&
        !Stop && !park.revoked && !KeReadStateEvent(&park.requestWake);
    KeReleaseSpinLock(&park.lock,old);
    return reclaim;
}
static VOID ParkNotify(PVOID ignored,PVOID tag,PVOID arg)
{
    UNREFERENCED_PARAMETER(ignored);
    /* A new MHI voice mailbox may
     * arrive while the audio worker is parked and unable to poll it. */
    if (OP8_DSP_CLIENT==1 && (ULONG_PTR)tag==OP8_AUDIO_WAKE_TAG && !arg) {
        KeSetEvent(&park.io,IO_NO_INCREMENT,FALSE);
        if (InterlockedCompareExchange(&park.state,0,0)!=ParkFree) {
            InterlockedExchange(&park.revoked,1);
            KeSetEvent(&park.requestWake,IO_NO_INCREMENT,FALSE);
        }
        return;
    }
    if ((ULONG_PTR)tag==OP8_DSP_PULSE_TAG && !arg) {
        /* Never release ParkHeld here. The only release event comes
         * from the PEP after clocks and mappings have been restored. */
        InterlockedIncrement(&park.pulses);
        KeSetEvent(&park.io,IO_NO_INCREMENT,FALSE);
        return;
    }
    OP8_PARK_MESSAGE *p=arg;
    if ((ULONG_PTR)tag!=OP8_PARK_TAG || !p || !p->epoch ||
        p->client!=OP8_DSP_CLIENT || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    KIRQL old;
    KeAcquireSpinLock(&park.lock,&old);
    p->result=STATUS_DEVICE_BUSY;
    if ((p->op==ParkRequest || p->op==ParkDrain || p->op==ParkGuarded || p->op==ParkReclaim || p->op==ParkIpcc) &&
        !Stop && !park.isolated && !park.returning && park.state==ParkFree) {
        park.reclaim=p->op==ParkReclaim || p->op==ParkIpcc;
        park.guarded=p->op==ParkGuarded || park.reclaim;
        InterlockedExchange(&park.revoked,0);
        park.epoch=p->epoch;
        KeClearEvent(&park.resume);
        KeClearEvent(&park.requestWake);
        InterlockedExchange(&park.state,ParkPending);
        KeSetEvent(&park.io,IO_NO_INCREMENT,FALSE);
        p->result=STATUS_SUCCESS;
    } else if (p->epoch==park.epoch && p->op==ParkPoll && !Stop) {
        p->result=STATUS_SUCCESS;
    } else if (p->epoch==park.epoch && p->op==ParkIsolate && park.guarded && park.state==ParkHeld) {
        /* The held worker has no live
         * stream. Let it exit locally without a remote transaction. */
        InterlockedExchange(&park.isolated,1);
        InterlockedExchange(&park.state,ParkBusy);
        park.epoch=0;
        KeSetEvent(&park.resume,IO_NO_INCREMENT,FALSE);
        p->result=STATUS_SUCCESS;
    } else if (p->epoch==park.epoch && p->op==ParkResume) {
        InterlockedExchange(&park.state,ParkFree);
        park.epoch=0;
        KeSetEvent(&park.resume,IO_NO_INCREMENT,FALSE);
        p->result=STATUS_SUCCESS;
    }
    p->state=(ULONG)park.state;
    if (p->op==ParkPoll && (park.revoked || KeReadStateEvent(&park.requestWake) ||
          (park.reclaim && park.state==ParkHeld && !ParkTransport(FALSE)))) {
        InterlockedExchange(&park.revoked,1);
        p->state=ParkBusy;
    }
    KeReleaseSpinLock(&park.lock,old);
}
static VOID ParkStart(VOID)
{
    KeInitializeSpinLock(&park.lock);
    KeInitializeEvent(&park.resume,NotificationEvent,TRUE);
    KeInitializeEvent(&park.requestWake,SynchronizationEvent,FALSE);
    KeInitializeEvent(&park.io,SynchronizationEvent,FALSE);
    if (NT_SUCCESS(Op8ParkObject(OP8_DSP_CLIENT,&park.object))) {
        park.subscription=ExRegisterCallback(park.object,ParkNotify,NULL);
        if (!park.subscription) {ObDereferenceObject(park.object);park.object=NULL;}
    }
}
/* Called only at a service-loop boundary. Never under a GLINK, APR or
 * shared memory lock. The worker cannot resume before a matched release. */
static VOID ParkCancel(VOID);
/* WaveRT may signal at DISPATCH_LEVEL.
 * Leave all PEP wake operations on the passive audio worker. */
/* Existing timeouts remain upper bounds
 * if the separate receiver has not started or has been removed. */
static inline VOID ParkWaitIo(ULONG us)
{
    LARGE_INTEGER delay;
    delay.QuadPart=-(LONGLONG)us*10;
    if (park.subscription)
        (void)KeWaitForSingleObject(&park.io,Executive,KernelMode,FALSE,&delay);
    else (void)KeDelayExecutionThread(KernelMode,FALSE,&delay);
}
static inline VOID ParkSignalWork(VOID)
{
    if (park.subscription) KeSetEvent(&park.io,IO_NO_INCREMENT,FALSE);
    if (InterlockedCompareExchange(&park.state,0,0)!=ParkFree) {
        InterlockedExchange(&park.revoked,1);
        KeSetEvent(&park.requestWake,IO_NO_INCREMENT,FALSE);
    }
}
static ULONG64 ParkEpoch(VOID)
{
    KIRQL old;
    KeAcquireSpinLock(&park.lock,&old);
    ULONG64 epoch=park.state==ParkPending?park.epoch:0;
    KeReleaseSpinLock(&park.lock,old);
    return epoch;
}
static VOID ParkReportEdge(ULONG tag);
static VOID ParkBoundary(ULONG64 epoch,BOOLEAN idle)
{
    BOOLEAN held=FALSE,changed=FALSE;
    BOOLEAN reclaim=idle && ParkReclaimAt(epoch);
    if (reclaim && !ParkTransport(TRUE)) idle=FALSE;
    KIRQL old;
    KeAcquireSpinLock(&park.lock,&old);
    if (epoch && park.epoch==epoch && park.state==ParkPending) {
        held=idle && !Stop && !park.revoked && !KeReadStateEvent(&park.requestWake) &&
            (!park.reclaim || (reclaim && ParkTransport(FALSE)));
        park.returning=held;changed=TRUE;
        InterlockedExchange(&park.state,held?ParkHeld:ParkBusy);
    }
    KeReleaseSpinLock(&park.lock,old);
    if (changed) ParkReportEdge(OP8_PARK_ACK_TAG);
    if (held) {
        PVOID events[]={&park.resume,&park.requestWake};
        NTSTATUS wake=KeWaitForMultipleObjects(2,events,WaitAny,Executive,KernelMode,FALSE,NULL,NULL);
        if (wake!=STATUS_WAIT_0) {
            ParkCancel();
            KeWaitForSingleObject(&park.resume,Executive,KernelMode,FALSE,NULL);
        }
        KeAcquireSpinLock(&park.lock,&old);
        /* New ring traffic cancels idle.
         * A peer restart also invalidates handles and page ownership. */
        if (reclaim && !park.isolated && !ParkPeerIntact()) InterlockedExchange(&park.isolated,1);
        park.returning=FALSE;
        KeReleaseSpinLock(&park.lock,old);
    }
}
static VOID ParkReportEdge(ULONG tag)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attr;
    RtlInitUnicodeString(&name,KONA_RAIL_CHANNEL);
    InitializeObjectAttributes(&attr,&name,OBJ_CASE_INSENSITIVE|OBJ_KERNEL_HANDLE,NULL,NULL);
    PCALLBACK_OBJECT c=NULL;
    if (NT_SUCCESS(ExCreateCallback(&c,&attr,FALSE,FALSE))) {
        ExNotifyCallback(c,(PVOID)(ULONG_PTR)tag,NULL);
        ObDereferenceObject(c);
    }
}
static VOID ParkCancel(VOID)
{
    if (park.subscription) KeSetEvent(&park.io,IO_NO_INCREMENT,FALSE);
    if (InterlockedCompareExchange(&park.state,0,0)!=ParkFree) {
        InterlockedExchange(&park.revoked,1);
        ParkReportEdge(OP8_WAKE_TAG);
    }
}
static inline VOID ParkEligible(VOID)
{
    if (!Stop && park.subscription) ParkReportEdge(OP8_QUIET_TAG);
}
static VOID ParkEnd(VOID)
{
    if (park.subscription) ExUnregisterCallback(park.subscription);
    if (park.object) ObDereferenceObject(park.object);
    park.object=NULL;park.subscription=NULL;
}
static BOOLEAN ParkRequested(VOID)
{
    return InterlockedCompareExchange(&park.state,0,0)==ParkPending;
}
#endif
