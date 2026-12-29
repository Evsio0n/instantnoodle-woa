/* SPDX-License-Identifier: MIT
 *  IN2010 Deterministic check that submission N-1
 * can be collected while submission N is in the worker. The current job
 * cannot finish until that check completes. Also exercise replacement,
 * texture destruction, errors and sequence rollover. */
#include "core/defer.h"
#include "core/uhd_pipe.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <assert.h>
#include <stdatomic.h>
#include <sched.h>

static QUEUE q;
static atomic_uint entered,release;
static unsigned ran,shown[4],drawn,seen;
static int blocked;
static unsigned char src[PICS],out[PICS];

static int decode(void *ctx,PIC *p)
{
    (void)ctx;
    unsigned id=p->Req[0];
    assert(id==++ran);
    if (id==2 && blocked) {
        atomic_store(&entered,1);
        while (!atomic_load(&release)) sched_yield();
    }
    p->Pix[0]=(unsigned char)id;
    return id!=5;
}
static PIC *submit(unsigned n,unsigned sub,unsigned w)
{
    PIC *p=q_get(&q);
    assert(p);
    p->W=w;p->H=2160;p->Req[0]=(unsigned char)n;p->Shared=(n&1)!=0;
    q_push(&q,p,shown,sub);
    return p;
}
static void collect(PIC *p)
{
    uint32_t sub=0;
    void *tex=q_wait(&q,p,&sub);
    if (tex) {
        assert(tex==shown && sub<4);
        ++drawn;
        shown[sub]=p->Pix[0];
    }
    ++seen;
    q_free(&q,p);
}
static void setup(unsigned threaded)
{
    memset(&q,0,sizeof q);memset(shown,0,sizeof shown);
    ran=drawn=seen=0;
    q.Seq=UINT32_MAX-1;
    for (unsigned i=0;i<PICS;i++){q.Pic[i].Req=src+i;q.Pic[i].Pix=out+i;}
    assert((unsigned)q_init(&q,(int)threaded,decode,NULL)==threaded);
}
static void finish(void)
{
    q_stop(&q);
    assert(q_oldest(&q)==NULL);
    assert(!pthread_cond_destroy(&q.Done));
    assert(!pthread_cond_destroy(&q.Work));
    assert(!pthread_mutex_destroy(&q.Lock));
}
int main(void)
{
    /* Check the opt-in profile gate. */
    assert(op8_pipe_size(1,3840,2160) && op8_pipe_size(1,4096,2304));
    assert(!op8_pipe_size(0,3840,2160) && !op8_pipe_size(1,2560,1440));
    assert(!op8_pipe_size(1,3841,2160) && !op8_pipe_size(1,4096,2306));
    setup(1);blocked=1;
    PIC *a=submit(1,0,3840);
    assert(!q_previous_uhd(&q,a));
    PIC *b=submit(2,1,3840);
    while(!atomic_load(&entered))sched_yield();
    assert(!q_previous_uhd(&q,a));
    assert(q_previous_uhd(&q,b)==a);
    collect(a);assert(shown[0]==1 && !shown[1] && !q_previous_uhd(&q,b));
    atomic_store(&release,1);
    PIC *c=submit(3,1,3840);
    assert(q_previous_uhd(&q,c)==b);
    collect(b);assert(!shown[1] && drawn==1);
    collect(c);assert(shown[1]==3 && drawn==2);
    PIC *d=submit(4,2,3840);
    q_drop(&q,shown);
    PIC *e=submit(5,3,3840);
    assert(q_previous_uhd(&q,e)==d);collect(d);collect(e);
    assert(!shown[2] && !shown[3] && seen==5 && drawn==2);
    for (unsigned i=6;i<=200;i++) {
        PIC *cur=submit(i,i%4,3840),*prior;
        while((prior=q_previous_uhd(&q,cur)))collect(prior);
        assert(q_oldest(&q)==cur && seen==i-1);
    }
    collect(q_oldest(&q));assert(shown[0]==200 && seen==200);
    finish();blocked=0;
    for (unsigned mode=0;mode<=1;mode++) {
        setup(mode);a=submit(1,0,1920);b=submit(2,1,mode?1920:3840);
        assert(!q_previous_uhd(&q,b));collect(a);collect(b);
        assert(shown[0]==1 && shown[1]==2);finish();
    }
    /* Exercise the short first-use path and
     * force consumption on the first picture after each size change.
     * Actual codec parsing stays outside the portable queue. */
    setup(1);
    unsigned width=0;
    for(unsigned i=1;i<=240;i++){
        unsigned next=(i/12)%2?1920u:3840u;
        int first=(width!=next);
        if(first)while((a=q_oldest(&q)))collect(a);
        width=next;
        b=submit(i,i%4,width);
        while((a=q_previous_uhd(&q,b)))collect(a);
        if(first || !op8_pipe_size(1,width,2160) || i%3==0){
            collect(b);
            assert(q_oldest(&q)==NULL);
            if(i!=5)assert(shown[i%4]==i);
        }else assert(q_oldest(&q)==b);
        assert(seen==i || seen+1==i);
    }
    while((a=q_oldest(&q)))collect(a);
    assert(seen==240 && ran==240 && drawn==239);
    finish();
    puts("PASS: ordered 4K/HD changes, first picture and forced early consumer");
    puts("PASS: order, overlap, wrap, supersession, release, failed frame, sync and non-UHD");
    return 0;
}
