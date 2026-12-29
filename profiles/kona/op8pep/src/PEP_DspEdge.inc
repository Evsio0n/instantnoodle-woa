/* SPDX-License-Identifier: MIT
 *  Validate the two IN2010 GLINK edges at
 * the actual Windows root-idle boundary. The DSPs have no Windows
 * doorbell handler. Work done after a passive poll must veto this LPI.
 * Only existing SMEM control words are read. No DSP register access,
 * pointers from other drivers, interrupt clears or polling timers.
 */
#define DSP_SMEM_BASE 0x80900000ULL
#define DSP_SMEM_TOC  0x001ff000u
typedef struct {
    volatile ULONG *page;
    ULONG offset,bytes,peer,desc,kernel,epoch[5],rx,tx;
} OP8_PARK_VIEW;
static struct {
    OP8_PARK_VIEW v[2];
    KDPC cancel;
    volatile LONG enabled,readers;
    volatile LONG captures,refusals,checks,changes;
} dspEdge;

static BOOLEAN DspReserved(VOID)
{
    PPHYSICAL_MEMORY_RANGE p=MmGetPhysicalMemoryRangesEx2(NULL,0);
    if (!p) return FALSE;
    BOOLEAN ok=TRUE;
    for (ULONG i=0;p[i].BaseAddress.QuadPart || p[i].NumberOfBytes.QuadPart;i++) {
        ULONG64 first=(ULONG64)p[i].BaseAddress.QuadPart;
        ULONG64 size=(ULONG64)p[i].NumberOfBytes.QuadPart;
        if (first>MAXULONGLONG-size || (first<DSP_SMEM_BASE+0x200000 &&
            first+size>DSP_SMEM_BASE)) {ok=FALSE;break;}
    }
    ExFreePool(p);
    return ok;
}
static volatile ULONG *DspPage(ULONG off)
{
    PHYSICAL_ADDRESS p;
    p.QuadPart=DSP_SMEM_BASE+off;
    return MmMapIoSpaceEx(p,PAGE_SIZE,PAGE_READONLY|PAGE_NOCACHE);
}
static BOOLEAN DspMapViews(VOID)
{
    if (!DspReserved()) return FALSE;
    volatile ULONG *toc=DspPage(DSP_SMEM_TOC);
    if (!toc) return FALSE;
    ULONG ranges[2]={0},sizes[2]={0};
    ULONG count=toc[2];
    BOOLEAN ok=toc[0]==0x434f5424u && count && count<=64;
    for (ULONG i=0;ok && i<count;i++) {
        volatile ULONG *entry=toc+8+12*i;
        ULONG owner=entry[3];
        /* Use only host 0 -> 2/3. Other
         * processors can have a separate edge to the same DSP. */
        if ((owner&65535u)!=0) continue;
        ULONG host=owner>>16;
        if (host<2 || host>3) continue;
        ULONG at=entry[0],n=entry[1];
        if (ranges[host-2] || !at || at>=DSP_SMEM_TOC || n<PAGE_SIZE ||
            ((at|n)&(PAGE_SIZE-1u)) || n>DSP_SMEM_TOC-at) {ok=FALSE;break;}
        ranges[host-2]=at;sizes[host-2]=n;
    }
    KeMemoryBarrier();
    if (toc[0]!=0x434f5424u || toc[2]!=count) ok=FALSE;
    MmUnmapIoSpace((PVOID)toc,PAGE_SIZE);
    if (!ok || !ranges[0] || !ranges[1] ||
        (ranges[0]<ranges[1]+sizes[1] && ranges[1]<ranges[0]+sizes[0])) return FALSE;
    for (ULONG i=0;i<2;i++) {
        OP8_PARK_VIEW *v=&dspEdge.v[i];
        v->offset=ranges[i];v->bytes=sizes[i];
        v->page=DspPage(v->offset);
        if (!v->page) return FALSE;
    }
    return TRUE;
}
/* The board puts SMP2P and the descriptor in the first uncached
 * page. Walk allocation headers; neither offset is a fixed device value.
 * A ring payload may extend past this page, but is never inspected. */
static BOOLEAN DspResolve(OP8_PARK_VIEW *v,ULONG host)
{
    volatile ULONG *p=v->page;
    if (!p || p[0]!=0x54525024u || p[1]!=(host<<16) || p[2]!=v->bytes ||
        p[3]<32 || p[3]>v->bytes || p[4]<p[3] || p[4]>v->bytes) return FALSE;
    ULONG end=p[3],peer=0,desc=0;
    for (ULONG off=32;off+16<=end && off+16<=PAGE_SIZE;) {
        volatile ULONG *e=p+off/4;
        ULONG key=e[0],bytes=e[1],pad=e[2],skip=pad>>16,extra=pad&65535u;
        ULONG item=key>>16;
        if ((key&65535u)!=0xa5a5u || skip>end-off-16 || !bytes || bytes<extra ||
            bytes>end-off-16-skip || ((skip|bytes)&3)) return FALSE;
        ULONG data=off+16+skip;
        if (item==(host==2?443u:481u)) {
            if (peer || bytes-extra!=340 || data>PAGE_SIZE-340) return FALSE;
            peer=data/4;
        } else if (item==478) {
            if (desc || bytes-extra!=32 || data>PAGE_SIZE-32) return FALSE;
            desc=data/4;
        }
        off=data+bytes;
    }
    if (!peer || !desc || p[3]!=end) return FALSE;
    v->peer=peer;v->desc=desc;v->kernel=0;
    for (ULONG j=0;j<5;j++) v->epoch[j]=p[peer+j];
    if (v->epoch[0]!=0x504d5324u || (v->epoch[1]&0x1ffu)!=0x101 ||
        v->epoch[2]!=host || (v->epoch[3]&65535u)!=16 || !(v->epoch[3]>>16) ||
        (v->epoch[3]>>16)>16 || (v->epoch[4]&~3u)) return FALSE;
    static const CHAR name[16]="slave-kernel";
    for (ULONG i=0;i<(v->epoch[3]>>16);i++) {
        ULONG at=peer+5+5*i;
        BOOLEAN match=TRUE;
        for (ULONG j=0;j<4;j++) {
            ULONG value;
            RtlCopyMemory(&value,name+j*4,sizeof(value));
            if (p[at+j]!=value) {match=FALSE;break;}
        }
        if (match) {
            if (v->kernel) return FALSE;
            v->kernel=at+4;
        }
    }
    /* READY(bit 1) and proxy-unvote
     * (bit 2) from the same generation. Do not accept fatal/stop. */
    if (!v->kernel || p[v->kernel]!=6) return FALSE;
    v->rx=p[desc+2];v->tx=p[desc];
    return !((v->tx|v->rx)&7u) && v->tx<16384 && v->rx<65536;
}
static BOOLEAN DspViewEqual(const OP8_PARK_VIEW *v)
{
    volatile ULONG *p=v->page;
    for (ULONG i=0;i<5;i++) if (p[v->peer+i]!=v->epoch[i]) return FALSE;
    if (p[v->kernel]!=6) return FALSE;
    KeMemoryBarrier();
    return p[v->desc]==v->tx && p[v->desc+1]==v->tx &&
        p[v->desc+2]==v->rx && p[v->desc+3]==v->rx &&
        p[v->peer+4]==v->epoch[4] && p[v->kernel]==6;
}
#include "PEP_DspSleep.inc"
static KDEFERRED_ROUTINE DspCancelDpc;
static VOID DspCancelDpc(PKDPC dpc,PVOID ctx,PVOID a,PVOID b)
{
    UNREFERENCED_PARAMETER(dpc);UNREFERENCED_PARAMETER(ctx);
    UNREFERENCED_PARAMETER(a);UNREFERENCED_PARAMETER(b);
    if (idleDsp.active) Op8QueueReconcile();
}
static VOID DspUnpublish(VOID)
{
    InterlockedExchange(&dspEdge.enabled,0);
    Op8IpccUnseal();
    while (InterlockedCompareExchange(&dspEdge.readers,0,0)) {
        LARGE_INTEGER wait;wait.QuadPart=-10000;
        KeDelayExecutionThread(KernelMode,FALSE,&wait);
    }
}
static VOID DspUnmapViews(VOID)
{
    DspUnpublish();
    Q6DropViews();
    for (ULONG i=0;i<2;i++) {
        OP8_PARK_VIEW *v=&dspEdge.v[i];
        if (v->page) MmUnmapIoSpace((PVOID)v->page,PAGE_SIZE);
        RtlZeroMemory(v,sizeof(*v));
    }
}
/* Separate the two remote intervals
 * from empty APSS queues. Retry only within this held generation. */
static ULONG DspPublishEdge(VOID)
{
    if (!g_Op8Features.ExitFence) return RemoteStable;
    if (!q6.started) {
        DspUnpublish();
        InterlockedExchange(&q6.observed,0);
        if (!dspEdge.v[0].page && !DspMapViews()) {DspUnmapViews();goto reject;}
        if (!DspResolve(&dspEdge.v[0],2) || !DspResolve(&dspEdge.v[1],3) ||
            !Q6Bind(0) || !Q6Bind(1)) goto reject;
        q6.started=peers.epoch;
        q6.deadline=min(KeQueryInterruptTime()+2500000ULL,idleDsp.until);
    }
    if (q6.started!=peers.epoch || !ParkBoth() ||
        !DspViewEqual(&dspEdge.v[0]) || !DspViewEqual(&dspEdge.v[1])) goto reject;
    /* Require the live S0 arm and
     * bracket both Q6 observations with one interrupt sequence. */
    ULONG64 irq=Op8IpccSnapshot();
    if (!irq || irq!=q6.irq) {q6.irq=irq;q6.candidate=0;}
    ULONG rc=Q6Capture();
    if (!irq || irq!=Op8IpccSnapshot()) {q6.candidate=0;irq=0;}
    if (rc==RemoteBad) goto reject;
    if (rc==RemoteLater || !irq) {
        InterlockedIncrement(&q6.waits);InterlockedExchange(&q6.last,RemoteLater);
        return RemoteLater;
    }
    if (!ParkBoth() || !Q6SamePeriod() || !DspViewEqual(&dspEdge.v[0]) ||
        !DspViewEqual(&dspEdge.v[1])) goto reject;
    if (!Op8IpccSeal(irq)) goto reject;
    if (!ParkBoth() || !Q6SamePeriod() || !Op8IpccHeld()) {
        Op8IpccUnseal();goto reject;
    }
    InterlockedIncrement(&q6.ready);InterlockedExchange(&q6.last,RemoteStable);
    InterlockedIncrement(&dspEdge.captures);
    InterlockedExchange(&dspEdge.enabled,1);
    return RemoteStable;
reject:
    InterlockedExchange(&q6.last,RemoteBad);
    InterlockedIncrement(&dspEdge.refusals);
    return RemoteBad;
}
/* PRE_EXECUTE: bounded nonpaged volatile loads and atomics. No callback
 * into the two unloadable drivers. Defer cancellation to PASSIVE. */
BOOLEAN Op8DspEdgeReady(VOID)
{
    if (!g_Op8Features.ExitFence) return TRUE;
    InterlockedIncrement(&dspEdge.readers);
    BOOLEAN ok=FALSE;
    if (InterlockedCompareExchange(&dspEdge.enabled,1,1)) {
        InterlockedIncrement(&dspEdge.checks);
        ok=Op8IpccHeld() && DspViewEqual(&dspEdge.v[0]) &&
           DspViewEqual(&dspEdge.v[1]) && Q6SamePeriod() && Op8IpccHeld();
        if (!ok && InterlockedExchange(&dspEdge.enabled,0)) {
            InterlockedIncrement(&dspEdge.changes);
            InterlockedIncrement64(&idleDsp.wake);
            InterlockedExchange64(&idleDsp.ready,0);
            KeInsertQueueDpc(&dspEdge.cancel,NULL,NULL);
        }
    }
    InterlockedDecrement(&dspEdge.readers);
    return ok;
}
VOID Op8DspEdgeReport(ULONG *out)
{
    ULONG data[]={1,g_Op8Features.ExitFence,(ULONG)dspEdge.enabled,
        (ULONG)dspEdge.captures,(ULONG)dspEdge.refusals,(ULONG)dspEdge.checks,(ULONG)dspEdge.changes};
    RtlCopyMemory(out,data,sizeof(data));
}
