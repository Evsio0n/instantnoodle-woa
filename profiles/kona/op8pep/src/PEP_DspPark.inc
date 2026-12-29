/* SPDX-License-Identifier: MIT
 *  Host workers, independent of the Q6
 * and platform DMA fences. All requests are serialized by transition.
 * Do not retain caller pointers or read either DSP's registers here.
 */
#include "Op8DspPark.h"
static struct {
    PCALLBACK_OBJECT channel[2];
    ULONG64 serial,epoch;
    ULONG owned,held,tries,success,refused,expired,released,quarantine;
} peers;
static VOID DspChannels(BOOLEAN start)
{
    for (ULONG i=0;i<2;i++) {
        if (start && !peers.channel[i]) {
            PCALLBACK_OBJECT p=NULL;
            if (NT_SUCCESS(Op8ParkObject(i+1,&p))) peers.channel[i]=p;
        }
        if (!start && peers.channel[i]) {
            ObDereferenceObject(peers.channel[i]);peers.channel[i]=NULL;
        }
    }
}
static ULONG ParkSend(ULONG i,ULONG op)
{
    OP8_PARK_MESSAGE msg={peers.epoch,i+1,op,ParkFree,STATUS_DEVICE_NOT_READY};
    if (!peers.channel[i]) return MAXULONG;
    ExNotifyCallback(peers.channel[i],(PVOID)(ULONG_PTR)OP8_PARK_TAG,&msg);
    if (msg.result!=STATUS_SUCCESS || msg.client!=i+1 || msg.epoch!=peers.epoch ||
        msg.op!=op || msg.state>ParkBusy) return MAXULONG;
    return msg.state;
}
static BOOLEAN ParkBoth(VOID)
{
    if (!peers.epoch || peers.owned!=3 || peers.held!=3) return FALSE;
    return ParkSend(0,ParkPoll)==ParkHeld && ParkSend(1,ParkPoll)==ParkHeld;
}
/* On an uncertain hardware return do
 * not wake the two readers into stale translations. Mark the decision
 * before notifying either side. A late retry can only finish isolation. */
static VOID IsolateHeld(VOID)
{
    if (!peers.epoch || !g_Op8Features.TcuRetention) return;
    peers.quarantine|=peers.held&peers.owned;
    for (ULONG i=0;i<2;i++) {
        ULONG bit=1u<<i;
        if (!(peers.quarantine&peers.owned&bit)) continue;
        if (ParkSend(i,ParkIsolate)==ParkBusy) {
            peers.owned&=~bit;peers.held&=~bit;
        }
    }
}
static BOOLEAN ReleasePeers(VOID)
{
    if (peers.quarantine) {IsolateHeld();return FALSE;}
    BOOLEAN ok=TRUE;
    for (ULONG i=2;i;i--) {
        ULONG bit=1u<<(i-1);
        if (!(peers.owned&bit)) continue;
        ULONG state=ParkSend(i-1,ParkResume);
        /* A listener that left before acknowledging can be absent.
         * A held worker must positively acknowledge its own release. */
        if (state!=ParkFree && (peers.held&bit)) {ok=FALSE;continue;}
        peers.owned&=~bit;peers.held&=~bit;
    }
    if (ok) {peers.epoch=0;peers.released++;}
    return ok;
}
static BOOLEAN ParkPeers(ULONG64 generation)
{
    if (peers.epoch || peers.owned || peers.quarantine || peers.serial==MAXULONGLONG) return FALSE;
    peers.epoch=++peers.serial;peers.tries++;
    for (ULONG i=0;i<2;i++) {
        if (ParkSend(i,g_Op8Features.TcuRetention?ParkReclaim:ParkDrain)!=ParkPending) goto refuse;
        peers.owned|=1u<<i;
    }
    ULONG64 end=KeQueryInterruptTime()+2500000ULL;
    for (;;) {
        if (!Op8DmaHeld(generation)) goto refuse;
        for (ULONG i=0;i<2;i++) {
            ULONG s=ParkSend(i,ParkPoll);
            if (s==ParkHeld) peers.held|=1u<<i;
            else if (s!=ParkPending) goto refuse;
        }
        if (peers.held==3) {
            if (!ParkBoth()) goto refuse;
            peers.success++;return TRUE;
        }
        if (KeQueryInterruptTime()>=end) {peers.expired++;goto refuse;}
        LARGE_INTEGER delay;
        delay.QuadPart=-20000;
        KeDelayExecutionThread(KernelMode,FALSE,&delay);
    }
refuse:
    peers.refused++;return FALSE;
}
VOID Op8DspParkReport(ULONG *out)
{
    RtlZeroMemory(out,10*sizeof(*out));
    if ((!attached && !Op8DspIdleStarted()) || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    KeWaitForSingleObject(&transition,Executive,KernelMode,FALSE,NULL);
    ULONG data[]={1,!!peers.channel[0],!!peers.channel[1],peers.owned,peers.held,
        peers.tries,peers.success,peers.refused,peers.expired,peers.released};
    RtlCopyMemory(out,data,sizeof(data));
    KeReleaseMutex(&transition,FALSE);
}
