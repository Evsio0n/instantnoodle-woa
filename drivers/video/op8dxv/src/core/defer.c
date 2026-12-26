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

static void q_run(QUEUE *q, PIC *p)
{
    int ok;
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
    q->Quit = 1;
    q_wake(&q->Work);
    q_unlock(&q->Lock);
    q_join(q->Thread);
    q->Threaded = 0;
}
