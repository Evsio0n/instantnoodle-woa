/* SPDX-License-Identifier: MIT
 *  Exercise the actual three-slot worker. A
 * hidden picture must not need a subsequent EndFrame to make progress. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include "core/defer.h"
#include "common/venus_pair.h"
#ifdef OP8_DXV_DEFER_VISIBLE
#include <stdatomic.h>
#include <sched.h>
#endif

static unsigned pairs,singles,mode;
static unsigned char scratch[2],tex[4];
static int single(void *v,PIC *p) {
    (void)v;
    assert(!p->BatchView);
    ++singles;
    return 1;
}
static unsigned combined(void *v,PIC *h,PIC *x) {
    (void)v;
    assert(h->PairRole==OP8_PAIR_HIDDEN && x->PairRole==OP8_PAIR_VISIBLE);
    assert(x->Seq==h->Seq+1u);
    ++pairs;
    if(mode==4)return OP8_BATCH_NOT_SENT;
    if(mode&1) {scratch[0]=(unsigned char)h->Sub;h->BatchView=scratch;}
    if(mode&2) {scratch[1]=(unsigned char)x->Sub;x->BatchView=scratch+1;}
    return mode;
}
static PIC *post(QUEUE *q,unsigned n,int role,unsigned pitch,unsigned where) {
    PIC *p=q_get(q);
    assert(p && !p->BatchView);
    p->W=p->TexW=3840;p->Pitch=pitch;p->H=p->TexH=2160;
    p->Shared=1;p->PairRole=role;
    q_push(q,p,tex+where,n);
    return p;
}
static void take(QUEUE *q,PIC *p,unsigned n,void *dst,int view) {
    uint32_t t=99;
    assert(q_wait(q,p,&t)==dst && t==n);
    assert(!!p->BatchView==view);
    if(view)assert(*p->BatchView==n);
    q_free(q,p);
}
static void init(QUEUE *q,int threaded,unsigned m){
    memset(q,0,sizeof *q);
    q->Seq=UINT32_MAX-1;
    pairs=singles=0;mode=m;
    assert(q_init(q,threaded,single,NULL)==threaded);
    q_enable_batch(q,combined);
}
static void stop(QUEUE *q){
    q_stop(q);
    assert(!pthread_cond_destroy(&q->Done));
    assert(!pthread_cond_destroy(&q->Work));
    assert(!pthread_mutex_destroy(&q->Lock));
}
static void trial(void){
    QUEUE q;
    for(unsigned m=0;m<=4;m++){
        init(&q,1,m);
        PIC *h=post(&q,0,OP8_PAIR_HIDDEN,3840,0);
        assert(q_wanted(&q,h,NULL));
        PIC *v=post(&q,1,OP8_PAIR_VISIBLE,3840,1);
        take(&q,v,1,(m&2)||m==4?tex+1:NULL,!!(m&2));
        take(&q,h,0,(m&1)||m==4?tex:NULL,!!(m&1));
        stop(&q);
        assert(pairs==1 && singles==(m==4?2u:0u));
    }
    for(int i=0;i<8;i++){
        init(&q,i!=3,3);
        if(i==4)q_enable_batch(&q,NULL);
        PIC *a=post(&q,2,OP8_PAIR_HIDDEN,3840,0);
        if(i==0) q_idle(&q);
        if(i==1) q_enable_batch(&q,NULL);
        if(i==5) q_drop(&q,tex);
        if(i==7) {
            stop(&q);assert(singles==1 && pairs==0);continue;
        }
        if(i<2 || i==6) {
            take(&q,a,2,tex,0);
        } else {
            PIC *b=post(&q,3,OP8_PAIR_VISIBLE,i==2?4096:3840,1);
            take(&q,a,2,i==5?NULL:tex,0);
            take(&q,b,3,tex+1,0);
        }
        stop(&q);assert(!pairs);
    }
    init(&q,1,3);
    PIC *a=post(&q,5,OP8_PAIR_HIDDEN,3840,0);
    PIC *b=post(&q,6,OP8_PAIR_VISIBLE,3840,1);
    take(&q,a,5,tex,1);
    /* B remains readable while a new pair is submitted. It must not be
     * overwritten even if the third slot is available. */
    PIC *c=post(&q,7,OP8_PAIR_HIDDEN,3840,2);
    PIC *d=post(&q,8,OP8_PAIR_VISIBLE,3840,3);
    take(&q,c,7,tex+2,0);take(&q,d,8,tex+3,0);take(&q,b,6,tex+1,1);
    assert(singles==2 && pairs==1);
    stop(&q);
}
#ifdef OP8_DXV_DEFER_VISIBLE
/* Keep one visible frame busy until the
 * producer submits the reference and either its partner or a consumer.
 * Exercise the production queue at sequence wrap with all slots in use. */
static atomic_int started,release_first;
static int gated_single(void *v,PIC *p) {
    if (p->Sub==0) {
        atomic_store(&started,1);
        while (!atomic_load(&release_first)) sched_yield();
    }
    return single(v,p);
}
static void visible_then_reference(unsigned how) {
    QUEUE q={0};
    q.Seq=UINT32_MAX-1;
    started=release_first=0;
    pairs=singles=0;mode=3;
    assert(q_init(&q,1,gated_single,NULL));
    if (how!=2) q_enable_batch(&q,combined);
    PIC *p=post(&q,0,OP8_PAIR_VISIBLE,3840,0);
    while (!atomic_load(&started)) sched_yield();
    PIC *h=post(&q,1,OP8_PAIR_HIDDEN,how==3?4096:3840,1);
    if (how==4) q_drop(&q,tex);
    assert(q_previous_uhd(&q,h)==p);
    assert(q_busy_visible_texture(&q,p,h)==(how<2?tex:NULL));
    if (how==0) {
        PIC *v=post(&q,2,OP8_PAIR_VISIBLE,3840,2);
        assert(!q_get(&q) && q_previous_uhd(&q,v)==p);
        assert(!q_busy_visible_texture(&q,p,h) && !q_busy_visible_texture(&q,p,v));
        assert(!q_busy_visible_texture(&q,h,v));
        release_first=1;
        take(&q,p,0,tex,0);
        take(&q,h,1,tex+1,1);
        take(&q,v,2,tex+2,1);
    } else {
        release_first=1;
        /* Early use releases the hold even
         * when the stream ends before the partner is submitted. */
        take(&q,h,1,tex+1,0);
        take(&q,p,0,how==4?NULL:tex,0);
    }
    stop(&q);
    assert(pairs==(how==0?1u:0u) && singles==(how==0?1u:2u));
}
#endif
int main(void){
#ifdef OP8_DXV_DEFER_VISIBLE
    for(unsigned i=0;i<32;i++)for(unsigned m=0;m<5;m++)visible_then_reference(m);
    puts("PASS 160 visible/reference transitions: submit, early use, disabled, pitch and drop");
#endif
    for(unsigned i=0;i<48;i++)trial();
    puts("PASS 672 queue lifetimes: error, missing, fallback, early read, drop, shutdown, no backing reuse");
}
