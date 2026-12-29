/* SPDX-License-Identifier: MIT
 *  The remote power owner publishes the
 * system-sleep interval in a 32-byte uncached SMEM item. Match the
 * host-specific Linux qcom_stats entries, never the island counters.
 * The intervals are vetoes, not authority to shut down a Q6, its TBU,
 * or the common TCU. No signal, mailbox, register or DSP payload here.
 */
enum { RemoteBad=0,RemoteLater,RemoteStable };
typedef struct {
    ULONG tag,count;
    ULONG64 entered,exited,total;
} OP8_Q6_INTERVAL;
C_ASSERT(sizeof(OP8_Q6_INTERVAL)==32);
typedef struct {
    volatile ULONG *map;
    ULONG at,header,end,host,record;
    OP8_Q6_INTERVAL interval;
} OP8_Q6_VIEW;
static struct {
    OP8_Q6_VIEW view[2];
    ULONG64 started,stableAfter,deadline,irq;
    volatile LONG missing,malformed,awake,torn,early,ready,changes,waits,last,observed;
    ULONG candidate,expired;
} q6;
static VOID Q6DropViews(VOID)
{
    for (ULONG i=0;i<2;i++) {
        OP8_Q6_VIEW *s=q6.view+i;
        if (s->map) MmUnmapIoSpace((PVOID)s->map,PAGE_SIZE);
        RtlZeroMemory(s,sizeof(*s));
    }
    q6.started=q6.stableAfter=q6.deadline=q6.irq=0;
    q6.candidate=0;
}
/* Only map pages containing allocation headers. The large GLINK FIFO
 * between the first page and the stats entry is skipped by length.
 * The confirmed header and record must reside on the same page. */
static BOOLEAN Q6Bind(ULONG index)
{
    const OP8_PARK_VIEW *v=&dspEdge.v[index];
    OP8_Q6_VIEW *s=&q6.view[index];
    ULONG id=index?608u:606u,at=32,end=v->page[3],block=0;
    volatile ULONG *p=v->page;
    BOOLEAN ok=FALSE;
    if (s->map || end<48 || end>v->bytes || end>v->page[4] ||
        v->page[4]>v->bytes || (end&3u)) goto invalid;
    for (ULONG n=0;at<end && n<256;n++) {
        ULONG pos=at&(PAGE_SIZE-1u),next=at-pos;
        if (end-at<16 || pos>PAGE_SIZE-16 || (pos&3u)) goto invalid;
        if (next!=block) {
            if (block && p) MmUnmapIoSpace((PVOID)p,PAGE_SIZE);
            block=next;
            p=DspPage(v->offset+block);
            if (!p) goto invalid;
        }
        volatile ULONG *e=p+pos/4;
        ULONG key=e[0],len=e[1],pad=e[2],skip=pad>>16,extra=pad&65535u;
        if ((key&65535u)!=0xa5a5u || !len || len<=extra || skip>end-at-16 ||
            len>end-at-16-skip || ((skip|len)&3u)) goto invalid;
        if ((key>>16)==id) {
            ULONG data=pos+16+skip;
            if (s->map || len-extra!=32 || (data&7u) || data>PAGE_SIZE-32) goto invalid;
            /* Keep our own reference for the PRE callback. The mapping
             * is immutable until DspUnpublish has drained its readers. */
            s->map=DspPage(v->offset+block);
            if (!s->map) goto invalid;
            s->at=data/4;s->header=pos/4;s->end=end;s->host=index+2;s->record=id;
            if (s->map[s->header]!=key || s->map[s->header+1]!=len ||
                s->map[s->header+2]!=pad) goto invalid;
        }
        at+=16+skip+len;
    }
    if (at!=end || v->page[3]!=end || v->page[1]!=((index+2u)<<16) ||
        v->page[2]!=v->bytes) goto invalid;
    if (!s->map) {InterlockedIncrement(&q6.missing);goto done;}
    ok=TRUE;goto done;
invalid:
    InterlockedIncrement(&q6.malformed);
done:
    if (block && p) MmUnmapIoSpace((PVOID)p,PAGE_SIZE);
    return ok;
}
static BOOLEAN Q6Header(ULONG index)
{
    const OP8_Q6_VIEW *s=&q6.view[index];
    const OP8_PARK_VIEW *v=&dspEdge.v[index];
    if (!s->map || !v->page || v->page[0]!=0x54525024u || v->page[1]!=(s->host<<16) ||
        v->page[2]!=v->bytes || v->page[3]!=s->end || v->page[4]<s->end ||
        v->page[4]>v->bytes) return FALSE;
    volatile ULONG *p=s->map+s->header;
    ULONG len=p[1],pad=p[2];
    return p[0]==((s->record<<16)|0xa5a5u) && len==32u+(pad&65535u) &&
        (s->at-s->header)*4==16u+(pad>>16);
}
static ULONG64 Q6Wide(volatile ULONG *p)
{
    ULONG lo=p[0],hi=p[1];
    return ((ULONG64)hi<<32)|lo;
}
static VOID Q6Load(volatile ULONG *p,OP8_Q6_INTERVAL *r)
{
    r->tag=p[0];r->count=p[1];r->entered=Q6Wide(p+2);
    r->exited=Q6Wide(p+4);r->total=Q6Wide(p+6);
}
static BOOLEAN Q6Equal(const OP8_Q6_INTERVAL *a,const OP8_Q6_INTERVAL *b)
{
    return a->tag==b->tag && a->count==b->count && a->entered==b->entered &&
           a->exited==b->exited && a->total==b->total;
}
static ULONG Q6Sample(ULONG index,OP8_Q6_INTERVAL *now)
{
    if (!Q6Header(index)) return RemoteBad;
    const OP8_Q6_VIEW *v=&q6.view[index];
    OP8_Q6_INTERVAL other;
    Q6Load(v->map+v->at,now);
    KeMemoryBarrier();
    Q6Load(v->map+v->at,&other);
    KeMemoryBarrier();
    if (!Q6Header(index)) return RemoteBad;
    if (!Q6Equal(now,&other)) {
        InterlockedIncrement(&q6.torn);
        return RemoteLater;
    }
    if (now->tag==MAXULONG || now->entered==MAXULONGLONG ||
        now->exited==MAXULONGLONG || now->total==MAXULONGLONG) return RemoteBad;
    if (now->entered<=now->exited) {
        InterlockedIncrement(&q6.awake);
        return RemoteLater;
    }
    return RemoteStable;
}
/* A quiescent GLINK can precede remote entry. Wait on the existing
 * one-shot WDF timer for up to 250 ms after both host acknowledgements.
 * No sleeping or retry loop inside the root callback. */
static ULONG Q6Capture(VOID)
{
    OP8_Q6_INTERVAL sample[2];
    ULONG64 now=KeQueryInterruptTime();
    if (now>=q6.deadline) {q6.expired++;return RemoteBad;}
    ULONG mask=0;
    for (ULONG i=0;i<2;i++) {
        ULONG state=Q6Sample(i,sample+i);
        if (state==RemoteBad) return RemoteBad;
        if (state==RemoteStable) mask|=1u<<i;
    }
    InterlockedExchange(&q6.observed,(LONG)mask);
    if (mask!=3) {q6.candidate=0;return RemoteLater;}
    if (!q6.candidate || !Q6Equal(sample,&q6.view[0].interval) ||
        !Q6Equal(sample+1,&q6.view[1].interval)) {
        q6.view[0].interval=sample[0];q6.view[1].interval=sample[1];
        q6.stableAfter=now+20000ULL;q6.candidate=1;
        return RemoteLater;
    }
    if (now<q6.stableAfter) {InterlockedIncrement(&q6.early);return RemoteLater;}
    return RemoteStable;
}
static BOOLEAN Q6SamePeriod(VOID)
{
    OP8_Q6_INTERVAL sample;
    for (ULONG i=0;i<2;i++) {
        if (Q6Sample(i,&sample)!=RemoteStable || !Q6Equal(&sample,&q6.view[i].interval)) {
            InterlockedIncrement(&q6.changes);return FALSE;
        }
    }
    return TRUE;
}
VOID Op8Q6IntervalReport(ULONG *out)
{
    ULONG row[12]={1,(ULONG)q6.last,(ULONG)q6.observed,(ULONG)q6.ready,(ULONG)q6.waits,
        (ULONG)q6.missing,(ULONG)q6.malformed,(ULONG)q6.awake,(ULONG)q6.torn,
        (ULONG)q6.changes,(ULONG)q6.early,q6.expired};
    RtlCopyMemory(out,row,sizeof(row));
}
