/* SPDX-License-Identifier: MIT
 *  Force a slow reference so that the visible
 * successor is submitted while the previous request is actually in flight.
 */
#include "core/defer.h"
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdatomic.h>
#include <sched.h>

static atomic_int entered,go;
static int worker(void *arg, PIC *p) {
    unsigned *done=arg;
    assert(p->Sub==*done);
    if (!*done) {
        atomic_store(&entered,1);
        while(!atomic_load(&go))sched_yield();
    }
    ++*done;
    return p->Pitch!=4000;
}
static PIC *push(QUEUE *q,void *tex,unsigned n,int role,unsigned pitch) {
    PIC *p=q_get(q);
    assert(p);
    p->W=p->TexW=3840;p->H=p->TexH=2160;
    p->Shared=1;p->Pitch=pitch;p->PairRole=role;
    q_push(q,p,tex,n);
    return p;
}
static void take(QUEUE *q,PIC *p,void *expect,unsigned id) {
    uint32_t sub=77;
    assert(q_wait(q,p,&sub)==expect && sub==id);
    q_free(q,p);
}
static void trial(int variant) {
    QUEUE q={0};unsigned ran=0;char a,b,c;
    q.Seq=UINT32_MAX-1;
    entered=0;go=0;
    assert(q_init(&q,1,worker,&ran));
    unsigned pitch=variant==7?4000:3840;
    PIC *one=push(&q,&a,0,variant==1?OP8_PAIR_VISIBLE:OP8_PAIR_HIDDEN,pitch);
    while(!atomic_load(&entered))sched_yield();
    PIC *two=push(&q,variant==8?&a:&b,1,variant==2?OP8_PAIR_OFF:OP8_PAIR_VISIBLE,variant==3?4096:pitch);
    if(variant==4)q_drop(&q,&a);
    if(variant==5){go=1;q_idle(&q);}
    int immediate=variant>=1 && variant<=5;
    assert(q_previous_uhd(&q,two)==(immediate?one:NULL));
#ifdef OP8_DXV_DEFER_VISIBLE
    /* Only variant 1 has two adjacent visible
     * destinations. The first is blocked in the worker across wrap. */
    assert(q_busy_visible_texture(&q,one,two)==(variant==1?&a:NULL));
#endif
    if(variant!=4)assert(q_wanted(&q,one,&a)&&q_wanted(&q,one,NULL));
    assert(q_wanted(&q,two,Q_ANY));
    if(variant==6){ // immediate consuming copy or query
        go=1;
        take(&q,one,&a,0);take(&q,two,&b,1);
        assert(ran==2);
    } else {
        PIC *three=push(&q,&c,2,OP8_PAIR_VISIBLE,3840);
        assert(q_previous_uhd(&q,three)==one);
#ifdef OP8_DXV_DEFER_VISIBLE
        assert(!q_busy_visible_texture(&q,one,three));
        assert(!q_busy_visible_texture(&q,one,two));
        assert(!q_busy_visible_texture(&q,two,three));
#endif
        go=1;
        take(&q,one,variant==4||variant==7?NULL:&a,0);
        assert(q_previous_uhd(&q,three)==two);
        take(&q,two,variant==7?NULL:variant==8?&a:&b,1);
        take(&q,three,&c,2);
        assert(ran==3);
    }
    q_stop(&q);
    assert(!q_oldest(&q));
    assert(!pthread_mutex_destroy(&q.Lock));
    assert(!pthread_cond_destroy(&q.Work));
    assert(!pthread_cond_destroy(&q.Done));
}
#ifdef OP8_DXV_DEFER_VISIBLE
/* Hold the worker until both consecutive
 * destinations exist. A copy must be able to consume the older one. */
static void visible(int k)
{
    QUEUE q={0}; unsigned ran=0; char a,b;
    entered=0;go=0;
    assert(q_init(&q,1,worker,&ran));
    PIC *one=push(&q,&a,0,OP8_PAIR_VISIBLE,3840);
    while(!atomic_load(&entered))sched_yield();
    PIC *two=push(&q,&b,1,k==1?OP8_PAIR_OFF:OP8_PAIR_VISIBLE,k==2?4096:3840);
    if(k==3)q_drop(&q,&a);
    if(k==4)q_drop(&q,&b);
    if(k==5){go=1;q_idle(&q);}
    assert(q_busy_visible_texture(&q,one,two)==(k==0?&a:NULL));
    if(k!=3)assert(q_wanted(&q,one,&a)&&q_wanted(&q,one,NULL));
    go=1;
    take(&q,one,k==3?NULL:&a,0);
    take(&q,two,k==4?NULL:&b,1);
    q_stop(&q);
    assert(ran==2 && !q_oldest(&q));
    assert(!pthread_mutex_destroy(&q.Lock));
    assert(!pthread_cond_destroy(&q.Work));
    assert(!pthread_cond_destroy(&q.Done));
}
#endif
int main(void) {
#ifdef OP8_DXV_DEFER_VISIBLE
    for(int k=0;k<6;++k)visible(k);
    puts("PASS: visible predecessor, synchronous target, geometry, release, ready and early consumer");
#endif
    for(int i=0;i<32;i++)for(int v=0;v<9;v++)trial(v);
    puts("PASS: VP9 hidden pair 288 runs, consumer, ready, drop, failure, wrap and bounded queue");
}
