/* SPDX-License-Identifier: MIT */
#pragma once
/* 2026-12-16: decoded pictures that are still on their way to their texture.
   One worker thread per decoder runs the requests in order (Run: decode into Pix). The thread that owns the D3D context pushes a request, goes on,
   and collects the picture (q_wait, upload, q_free) when something is about to use the texture. Not Threaded: Run happens inside q_push.
   No D3D in here, so test_defer.c runs the same code on the Mac with thread and address checks. */
#include <stdint.h>
#include <stddef.h>
#ifdef _WIN32
typedef SRWLOCK Q_LOCK;typedef CONDITION_VARIABLE Q_CV;typedef HANDLE Q_THREAD;
#define q_linit(l) InitializeSRWLock(l)
#define q_cinit(c) InitializeConditionVariable(c)
#define q_lock(l) AcquireSRWLockExclusive(l)
#define q_unlock(l) ReleaseSRWLockExclusive(l)
#define q_sleep(c,l) SleepConditionVariableSRW(c,l,INFINITE,0)
#define q_wake(c) WakeAllConditionVariable(c)
#define Q_MAIN static DWORD WINAPI
#define q_start(t,f,a) ((*(t)=CreateThread(NULL,0x10000,f,a,STACK_SIZE_PARAM_IS_A_RESERVATION,NULL))!=NULL)
#define q_join(t) (WaitForSingleObject(t,INFINITE),CloseHandle(t))
#else
#include <pthread.h>
typedef pthread_mutex_t Q_LOCK;typedef pthread_cond_t Q_CV;typedef pthread_t Q_THREAD;
#define q_linit(l) pthread_mutex_init(l,NULL)
#define q_cinit(c) pthread_cond_init(c,NULL)
#define q_lock(l) pthread_mutex_lock(l)
#define q_unlock(l) pthread_mutex_unlock(l)
#define q_sleep(c,l) pthread_cond_wait(c,l)
#define q_wake(c) pthread_cond_broadcast(c)
#define Q_MAIN static void *
#define q_start(t,f,a) (!pthread_create(t,NULL,f,a))
#define q_join(t) pthread_join(t,NULL)
#endif
enum{PIC_FREE,PIC_QUEUED,PIC_WORK,PIC_READY,PIC_FAILED};
#define PICS 3
typedef struct PIC{int State;uint32_t Seq;void *Tex;uint32_t Sub;int Shared;uint8_t *Req;size_t ReqCap;uint8_t *Pix;size_t PixCap;uint32_t Pitch,W,H,TexW,TexH;}PIC;
typedef struct QUEUE{Q_LOCK Lock;Q_CV Work,Done;PIC Pic[PICS];uint32_t Seq;int Threaded,Quit;void *Ctx;int (*Run)(void *,PIC *);Q_THREAD Thread;}QUEUE;

static PIC *q_first(QUEUE *q,int queued){PIC *p=NULL;int i;                        /* lock held: the oldest one waiting for the worker, or the oldest one not free */
 for(i=0;i<PICS;++i){PIC *x=&q->Pic[i];if((queued?x->State==PIC_QUEUED:x->State!=PIC_FREE)&&(!p||(int32_t)(x->Seq-p->Seq)<0))p=x;}return p;}
static void q_run(QUEUE *q,PIC *p){int ok;p->State=PIC_WORK;q_unlock(&q->Lock);ok=q->Run(q->Ctx,p);q_lock(&q->Lock);p->State=ok?PIC_READY:PIC_FAILED;q_wake(&q->Done);}
Q_MAIN q_worker(void *a){QUEUE *q=a;PIC *p;q_lock(&q->Lock);for(;;){p=q_first(q,1);if(p)q_run(q,p);else if(q->Quit)break;else q_sleep(&q->Work,&q->Lock);}q_unlock(&q->Lock);return 0;}
static int q_init(QUEUE *q,int threaded,int (*run)(void *,PIC *),void *ctx){q_linit(&q->Lock);q_cinit(&q->Work);q_cinit(&q->Done);q->Run=run;q->Ctx=ctx;q->Threaded=threaded&&q_start(&q->Thread,q_worker,q);return q->Threaded;}
/* a slot to fill: free, or finished with nobody left who wants it. NULL = all wait for their texture, collect q_oldest() first */
static PIC *q_get(QUEUE *q){PIC *p=NULL;int i;q_lock(&q->Lock);for(i=0;i<PICS&&!p;++i){PIC *x=&q->Pic[i];if(x->State==PIC_FREE||(x->State>=PIC_READY&&!x->Tex)){x->State=PIC_FREE;p=x;}}q_unlock(&q->Lock);return p;}
static PIC *q_oldest(QUEUE *q){PIC *p;q_lock(&q->Lock);p=q_first(q,0);q_unlock(&q->Lock);return p;}
static void q_push(QUEUE *q,PIC *p,void *tex,uint32_t sub){int i;q_lock(&q->Lock);
 for(i=0;i<PICS;++i)if(&q->Pic[i]!=p&&q->Pic[i].Tex==tex&&q->Pic[i].Sub==sub)q->Pic[i].Tex=NULL;      /* the older picture for this texture was never looked at */
 p->Tex=tex;p->Sub=sub;p->Seq=++q->Seq;p->State=PIC_QUEUED;if(q->Threaded)q_wake(&q->Work);else q_run(q,p);q_unlock(&q->Lock);}
#define Q_ANY ((void*)1)
/* p belongs to tex (NULL: to any texture that is shared with others; Q_ANY: to any) and has not been collected */
static int q_wanted(QUEUE *q,PIC *p,void *tex){int r;q_lock(&q->Lock);r=p->State!=PIC_FREE&&p->Tex&&(tex==Q_ANY||(tex?p->Tex==tex:p->Shared));q_unlock(&q->Lock);return r;}
/* wait until it is decoded; its texture, or NULL when there is nothing to write (failed, or the texture is gone) */
static void *q_wait(QUEUE *q,PIC *p,uint32_t *sub){void *t;q_lock(&q->Lock);while(p->State==PIC_QUEUED||p->State==PIC_WORK)q_sleep(&q->Done,&q->Lock);t=p->State==PIC_READY?p->Tex:NULL;*sub=p->Sub;q_unlock(&q->Lock);return t;}
static void q_free(QUEUE *q,PIC *p){q_lock(&q->Lock);p->State=PIC_FREE;p->Tex=NULL;q_unlock(&q->Lock);}
static void q_drop(QUEUE *q,void *tex){int i;q_lock(&q->Lock);for(i=0;i<PICS;++i)if(q->Pic[i].Tex==tex)q->Pic[i].Tex=NULL;q_unlock(&q->Lock);}
static void q_idle(QUEUE *q){int i;q_lock(&q->Lock);for(i=0;i<PICS;++i)while(q->Pic[i].State==PIC_QUEUED||q->Pic[i].State==PIC_WORK)q_sleep(&q->Done,&q->Lock);q_unlock(&q->Lock);}
static void q_stop(QUEUE *q){if(!q->Threaded)return;q_lock(&q->Lock);q->Quit=1;q_wake(&q->Work);q_unlock(&q->Lock);q_join(q->Thread);q->Threaded=0;}
