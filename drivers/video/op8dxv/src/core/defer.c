/* SPDX-License-Identifier: MIT */
/* No D3D calls on the worker. q_push runs the decoder inline or queues it in
   submission order. The context thread waits, uploads and frees the slot. */
#include "defer.h"
#ifdef _WIN32
#define q_linit(l)       InitializeSRWLock(l)
#define q_cinit(c)       InitializeConditionVariable(c)
#define q_lock(l)        AcquireSRWLockExclusive(l)
#define q_unlock(l)      ReleaseSRWLockExclusive(l)
#define q_sleep(c, l)    SleepConditionVariableSRW(c, l, INFINITE, 0)
#define q_wake(c)        WakeAllConditionVariable(c)
#define Q_MAIN           static DWORD WINAPI
#define q_start(t, f, a) ((*(t) = CreateThread(NULL, 0x10000, f, a, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL)) != NULL)
#define q_join(t)        (WaitForSingleObject(t, INFINITE), CloseHandle(t))
#else
#define q_linit(l)       pthread_mutex_init(l, NULL)
#define q_cinit(c)       pthread_cond_init(c, NULL)
#define q_lock(l)        pthread_mutex_lock(l)
#define q_unlock(l)      pthread_mutex_unlock(l)
#define q_sleep(c, l)    pthread_cond_wait(c, l)
#define q_wake(c)        pthread_cond_broadcast(c)
#define Q_MAIN           static void *
#define q_start(t, f, a) (!pthread_create(t, NULL, f, a))
#define q_join(t)        pthread_join(t, NULL)
#endif
static PIC *q_first(QUEUE *q, int queued)
{
    PIC *p = NULL;
    int i; /* lock held: the oldest one waiting for the worker, or the oldest one not free */
    for (i = 0; i < PICS; ++i) {
        PIC *x = &q->Pic[i];
        if ((queued ? x->State == PIC_QUEUED : x->State != PIC_FREE) && (!p || (int32_t)(x->Seq - p->Seq) < 0))
            p = x;
    }
    return p;
}

#ifdef OP8_VP9_BATCH
/* A pending hidden frame can only wait for the next
 * submission until its first actual consumer, idle or shutdown. No polling. */
static void q_unhold(QUEUE *q)
{
    if(q->Held) {
        q->Held=NULL;
        q_wake(&q->Work);
    }
}

void q_enable_batch(QUEUE *q,unsigned (*callback)(void *,PIC *,PIC *))
{
    q_lock(&q->Lock);
    q_unhold(q);
    q->RunBatch=q->Threaded?callback:NULL;
    q_unlock(&q->Lock);
}

static PIC *q_partner(QUEUE *q,PIC *p)
{
    if(!q->RunBatch || !p->Tex || p->PairRole!=OP8_PAIR_HIDDEN ||
       p->W!=p->Pitch || p->W!=p->TexW || p->H!=p->TexH)return NULL;
    PIC *other=NULL;
    for (int i=0;i<PICS;i++) {
        PIC *x=&q->Pic[i];
        if(x->State==PIC_FREE)continue;
        /* Never reuse the decoder's paired backing while a consumer
         * still has either half, even if the texture just went away. */
        if(x->BatchView)return NULL;
        if(x->State==PIC_QUEUED && x->Seq==p->Seq+1u &&
           x->PairRole==OP8_PAIR_VISIBLE && x->Tex && x->W==p->W &&
           x->H==p->H && x->TexW==p->TexW && x->TexH==p->TexH &&
           x->Pitch==p->Pitch && (x->Tex!=p->Tex || x->Sub!=p->Sub)) other=x;
    }
    return other;
}
#endif

static void q_run(QUEUE *q, PIC *p)
{
    int ok;
#ifdef OP8_VP9_BATCH
    PIC *other=q_partner(q,p);
    if(other){
        unsigned (*batch)(void *,PIC *,PIC *)=q->RunBatch;
        p->State=other->State=PIC_WORK;
        q_unlock(&q->Lock);
        unsigned valid=batch(q->Ctx,p,other);
        if(valid==OP8_BATCH_NOT_SENT) {
            valid=q->Run(q->Ctx,p)?1u:0u;
            if(q->Run(q->Ctx,other))valid|=2u;
        }
        q_lock(&q->Lock);
        p->State=(valid&1u)?PIC_READY:PIC_FAILED;
        other->State=(valid&2u)?PIC_READY:PIC_FAILED;
        q_wake(&q->Done);
        return;
    }
#endif
    p->State = PIC_WORK;
    q_unlock(&q->Lock);
    ok = q->Run(q->Ctx, p);
    q_lock(&q->Lock);
    p->State = ok ? PIC_READY : PIC_FAILED;
    q_wake(&q->Done);
}

Q_MAIN q_worker(void *a)
{
    QUEUE *q = a;
    PIC *p;
    q_lock(&q->Lock);
    for (;;) {
        p = q_first(q, 1);
#ifdef OP8_VP9_BATCH
        if(p && p==q->Held)p=NULL;
#endif
        if (p)
            q_run(q, p);
        else if (q->Quit)
            break;
        else
            q_sleep(&q->Work, &q->Lock);
    }
    q_unlock(&q->Lock);
    return 0;
}

int q_init(QUEUE *q, int threaded, int (*run)(void *, PIC *), void *ctx)
{
    q_linit(&q->Lock);
    q_cinit(&q->Work);
    q_cinit(&q->Done);
#ifdef OP8_VP9_BATCH
    q->Held=NULL;
    q->RunBatch=NULL;
#endif
    q->Run = run;
    q->Ctx = ctx;
    q->Threaded = threaded && q_start(&q->Thread, q_worker, q);
    return q->Threaded;
}

/* a slot to fill: free, or finished with nobody left who wants it. NULL = none of those yet: collect q_oldest()
 * first */
PIC *q_get(QUEUE *q)
{
    PIC *p = NULL;
    int i;
    q_lock(&q->Lock);
    for (i = 0; i < PICS && !p; ++i) {
        PIC *x = &q->Pic[i];
        if (x->State == PIC_FREE || (x->State >= PIC_READY && !x->Tex)) {
            x->State = PIC_FREE;
#ifdef OP8_VP9_BATCH
            x->BatchView=NULL;
#endif
            p = x;
        }
    }
    q_unlock(&q->Lock);
    return p;
}

PIC *q_oldest(QUEUE *q)
{
    PIC *p;
    q_lock(&q->Lock);
    p = q_first(q, 0);
    q_unlock(&q->Lock);
    return p;
}

/* Keep one outstanding upload after EndFrame.
 * Leave all three physical buffers available to the producer and worker.
 * A superseded destination may be NULL, but its input is still required
 * by the decoder. The consumer uses q_wait then q_free in either case. */
PIC *q_previous_uhd(QUEUE *q, const PIC *newest)
{
    PIC *p = NULL;
    if (!q->Threaded || !newest || newest->W < 3840 || newest->H < 2160)
        return NULL;
    q_lock(&q->Lock);
    if (newest->State != PIC_FREE && newest->Seq == q->Seq) {
        p = q_first(q, 0);
        if (p == newest) p = NULL;
#ifdef OP8_DXV_VP9_PAIR
        /* and The worker must decode both
         * inputs. Only a still pending hidden predecessor may share the
         * existing three slots with its immediate visible successor.
         * A new submission drains the pair. Ready, failed, released or
         * overwritten destinations and all ordinary frames follow
         * Consumers do not use this hint: q_wanted/q_wait still apply. */
        if (p && p->Seq+1u==newest->Seq &&
            p->PairRole==OP8_PAIR_HIDDEN && newest->PairRole==OP8_PAIR_VISIBLE &&
            (p->State==PIC_QUEUED || p->State==PIC_WORK) &&
            p->Tex && newest->Tex && (p->Tex!=newest->Tex || p->Sub!=newest->Sub) &&
            p->W==newest->W && p->H==newest->H && p->Pitch==newest->Pitch &&
            p->TexW==newest->TexW && p->TexH==newest->TexH)
            p=NULL;
#endif
    }
    q_unlock(&q->Lock);
    return p;
}

#ifdef OP8_DXV_DEFER_VISIBLE
/* The serialized producer may leave the prior
 * visible picture with the worker until the next collection opportunity.
 * Never defer a third picture, a ready upload, a superseded texture, or
 * a reference pair. Actual consumers use q_wanted/q_wait as before. */
void *q_busy_visible_texture(QUEUE *q, const PIC *prior, const PIC *newest)
{
    if (!q->Threaded || !prior || !newest)
        return NULL;
    q_lock(&q->Lock);
    /* A held reference cannot enter Venus
     * until its visible partner is posted. Do not make that post wait
     * for the preceding visible upload. Only that preceding visible
     * picture may be deferred, never the held reference or its batch. */
    int visible = newest->PairRole == OP8_PAIR_VISIBLE && !q->Held;
    int held = newest->PairRole == OP8_PAIR_HIDDEN && q->RunBatch && q->Held == newest;
    int busy = !q->Quit && (visible || held) && prior->State == PIC_WORK &&
               newest->State == PIC_QUEUED && newest->Seq == q->Seq &&
               prior->Seq + 1u == newest->Seq && q_first(q, 0) == prior &&
               prior->PairRole == OP8_PAIR_VISIBLE &&
               prior->Tex && newest->Tex && (prior->Tex != newest->Tex || prior->Sub != newest->Sub) &&
               prior->W == newest->W && prior->H == newest->H && prior->Pitch == newest->Pitch &&
               prior->TexW == newest->TexW && prior->TexH == newest->TexH;
    /* Snapshot the handle under the same
     * lock as q_drop. Only use it for identity after unlocking. */
    void *target = busy ? prior->Tex : NULL;
    q_unlock(&q->Lock);
    return target;
}
#endif

void q_push(QUEUE *q, PIC *p, void *tex, uint32_t sub)
{
    int i;
    q_lock(&q->Lock);
    for (i = 0; i < PICS; ++i)
        if (&q->Pic[i] != p && q->Pic[i].Tex == tex && q->Pic[i].Sub == sub)
            q->Pic[i].Tex = NULL; /* a newer picture supersedes the pending upload */
    p->Tex = tex;
    p->Sub = sub;
    p->Seq = ++q->Seq;
    p->State = PIC_QUEUED;
#ifdef OP8_VP9_BATCH
    q->Held=(q->RunBatch && p->PairRole==OP8_PAIR_HIDDEN)?p:NULL;
#endif
    if (q->Threaded)
        q_wake(&q->Work);
    else
        q_run(q, p);
    q_unlock(&q->Lock);
}

/* p belongs to tex (NULL: to any texture that is shared with others; Q_ANY: to any) and has not been collected */
int q_wanted(QUEUE *q, PIC *p, void *tex)
{
    int r;
    q_lock(&q->Lock);
    r = p->State != PIC_FREE && p->Tex && (tex == Q_ANY || (tex ? p->Tex == tex : p->Shared));
    q_unlock(&q->Lock);
    return r;
}

/* wait until it is decoded; its texture, or NULL when there is nothing to write (failed, or the texture is gone) */
void *q_wait(QUEUE *q, PIC *p, uint32_t *sub)
{
    void *t;
    q_lock(&q->Lock);
#ifdef OP8_VP9_BATCH
    if(q->Held==p)q_unhold(q);
#endif
    while (p->State == PIC_QUEUED || p->State == PIC_WORK)
        q_sleep(&q->Done, &q->Lock);
    t = p->State == PIC_READY ? p->Tex : NULL;
    *sub = p->Sub;
    q_unlock(&q->Lock);
    return t;
}

void q_free(QUEUE *q, PIC *p)
{
    q_lock(&q->Lock);
    p->State = PIC_FREE;
#ifdef OP8_VP9_BATCH
    p->BatchView=NULL;
#endif
    p->Tex = NULL;
    q_unlock(&q->Lock);
}

void q_drop(QUEUE *q, void *tex)
{
    int i;
    q_lock(&q->Lock);
    for (i = 0; i < PICS; ++i)
        if (q->Pic[i].Tex == tex)
            q->Pic[i].Tex = NULL;
    q_unlock(&q->Lock);
}

void q_idle(QUEUE *q)
{
    int i;
    q_lock(&q->Lock);
#ifdef OP8_VP9_BATCH
    q_unhold(q);
#endif
    for (i = 0; i < PICS; ++i)
        while (q->Pic[i].State == PIC_QUEUED || q->Pic[i].State == PIC_WORK)
            q_sleep(&q->Done, &q->Lock);
    q_unlock(&q->Lock);
}

void q_stop(QUEUE *q)
{
    if (!q->Threaded)
        return;
    q_lock(&q->Lock);
#ifdef OP8_VP9_BATCH
    q_unhold(q);
#endif
    q->Quit = 1;
    q_wake(&q->Work);
    q_unlock(&q->Lock);
    q_join(q->Thread);
    q->Threaded = 0;
}
