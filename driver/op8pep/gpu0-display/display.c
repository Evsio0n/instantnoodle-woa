/* 2026-12-14: D PMCL + SM8250 mdss, mdss_mdp and mdp_opp_table. */
#include "display.h"
#include "schema.inc"

const DisplayComponent *Op8DisplaySchema(unsigned c)
{
    return c<12 && c!=1 ? &schema[c] : 0;
}

int Op8DisplayCapture(DisplayPerf *p,unsigned c,const DisplayChange *batch,unsigned count)
{
    const DisplayComponent *d=Op8DisplaySchema(c);
    if(!d || !p || !batch || !count || count>d->sets)return 0;
    DisplayPerf next=*p;
    unsigned seen=0;
    for(unsigned k=0;k<count;k++){
        unsigned j=batch[k].set;
        if(j>=d->sets || (seen&(1u<<j)) || batch[k].index>=d->set[j].count)return 0;
        seen|=1u<<j;
        next.index[j]=batch[k].index;
    }
    next.valid|=seen;
    *p=next;
    return 1;
}

int Op8DisplayValue(const DisplayPerf *p,unsigned c,unsigned j,uint64_t *v)
{
    const DisplayComponent *d=Op8DisplaySchema(c);
    if(!d || !v || !p || j>=d->sets || !(p->valid&(1u<<j)) ||
       p->index[j]>=d->set[j].count)return 0;
    *v=d->set[j].value[p->index[j]];
    return 1;
}

int Op8DisplayPlan(const DisplayState *s,uint32_t bits,DisplayPlan *out)
{
    DisplayPlan p={0};
    if(!s || !out || !s->epoch || s->fault)return 0;
    for(unsigned i=0;i<12;i++){
        unsigned b=1u<<i;
        if(!(b&DspMdpMask))continue;
        unsigned code=Op8DemandCode(bits,0,i);
        if(!code || code>Op8IdleLimit(0,i))return 0;
        if(code==schema[i].idle)continue;
        p.power|=b;
        if(code!=1)continue;
        p.clock|=b;
        p.scan|=b&DspScanMask;
        unsigned j=i?2:3;
        uint64_t hz;
        const DisplayPerf *f=&s->perf[i];
        if(!Op8DisplayValue(f,i,j,&hz) || !hz ||
           !Op8DisplayValue(f,i,j+1,&p.value[DspBandwidth+i]) ||
           (i!=2 && !Op8DisplayValue(f,i,j+2,&p.value[DspInstant+i])))return 0;
        if(hz>p.value[DspMdpHz])p.value[DspMdpHz]=hz;
    }
    if(p.power)p.value[DspMdssGdsc]=1;
    if(p.clock){
        static const unsigned opp[]={200000000,300000000,345000000,460000000};
        for(unsigned k=0;k<4;k++)
            if(opp[k]>=p.value[DspMdpHz]){p.value[DspMmcxHz]=opp[k];break;}
        if(!p.value[DspMmcxHz])return 0;
        p.value[DspPort0Min]=p.value[DspPort1Min]=400000000;
        p.value[DspRegMin]=76800000;
        p.value[DspAhb]=p.value[DspHfAxi]=p.value[DspSfAxi]=1;
        p.value[DspVsyncHz]=19200000;
    }
    *out=p;
    return 1;
}

/* 2026-12-14: Owner reads this client's vote only.
 * Failed compare/replace must be side-effect free. Lost readback quarantines the epoch. */
static int reconcile(DisplayState *s,uint64_t bits,unsigned drained)
{
    DisplayPlan next;
    if(!Op8DisplayPlan(s,(uint32_t)bits,&next))return 0;
    if(next.value[DspMdpHz]==171428571 || next.value[DspMdpHz]==85710000)return 0;
    DisplayOwner *o=&s->owner;
    if(o->admit(o->context,s->epoch,bits,drained,&next)!=1)return 0;
    unsigned retiring=(s->held.power&~next.power)|(s->held.clock&~next.clock);
    if(retiring&~drained)return 0;
    for(unsigned r=0;r<DspCount;r++){
        uint64_t before=s->held.value[r],after=next.value[r];
        if(before>after){
            unsigned guard=r>=DspBandwidth && r<DspPort0Min ?
                1u<<((r-DspBandwidth)%12) : DspMdpMask;
            if(guard&~drained)return 0;
        }
    }
    for(unsigned r=0;r<DspCount;r++){
        uint64_t actual=0;
        if(s->held.value[r] && (o->read(o->context,s->epoch,r,&actual)!=1 ||
           actual!=s->held.value[r]))goto fault;
    }
    for(unsigned pass=0;pass<2;pass++){
        for(unsigned k=0;k<DspCount;k++){
            unsigned r=pass?DspCount-1-k:k;
            uint64_t before=s->held.value[r],after=next.value[r],actual=0;
            if(before==after || (before>after)!=pass)continue;
            if(o->read(o->context,s->epoch,r,&actual)!=1 || actual!=before)goto fault;
            if(o->admit(o->context,s->epoch,bits,drained,&next)!=1)return 0;
            int result=o->replace(o->context,s->epoch,r,before,after);
            if(!result)return 0;
            if(result!=1)goto fault;
            if(o->read(o->context,s->epoch,r,&actual)!=1 || actual!=after)goto fault;
            s->held.value[r]=after;
        }
    }
    if(o->admit(o->context,s->epoch,bits,drained,&next)!=1)return 0;
    s->held=next;
    return 1;
fault:
    s->fault=1;
    return 0;
}

int Op8DisplaySync(DisplayState *s,uint64_t epoch,uint64_t bits,unsigned drained)
{
    if(!s || !epoch || epoch!=s->epoch || s->busy || s->fault ||
       !s->owner.admit || !s->owner.read || !s->owner.replace || (drained&~DspMdpMask))return 0;
    s->busy=1;
    int ok=reconcile(s,bits,drained);
    s->busy=0;
    return ok;
}

int Op8DisplayEngine(const DisplayState *s,uint32_t bits,unsigned c,DisplayEngine *out)
{
    if(!s || !out || !s->epoch || s->fault || c<3 || c>5)return 0;
    unsigned code=Op8DemandCode(bits,0,c);
    if(!code || code>Op8IdleLimit(0,c))return 0;
    DisplayEngine e={.power=code<schema[c].idle,.clock=code==1,
                     .gaps=c==3?DspRotDisabled:c==4?DspVideoOwner:DspNoBlock};
    if(e.clock){
        const DisplayPerf *f=&s->perf[c];
        if(!Op8DisplayValue(f,c,2,&e.hz))e.gaps|=DspIncomplete;
        if(c!=5 && !Op8DisplayValue(f,c,3,&e.axi))e.gaps|=DspIncomplete;
        if(c==4 && !Op8DisplayValue(f,c,4,&e.llc))e.gaps|=DspIncomplete;
        if(c==4 && e.hz!=338000000 && e.hz!=444000000)e.gaps|=DspRateMismatch;
        if(c==3 && e.hz!=19200000 && e.hz!=200000000 && e.hz!=300000000 &&
           e.hz!=345000000 && e.hz!=460000000)e.gaps|=DspRateMismatch;
    }
    *out=e;
    return 1;
}
