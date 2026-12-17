/* 2026-12-13: Serialized client-vote transaction.
 * The budget covers simultaneous old and new votes during make-before-break.
 * Battery readings are not a source of board or client power limits. */
#pragma once
#include "Op8Demand.h"
#include "Op8Thermal.h"

enum {
    Op8SchemaMissing=1u<<12, Op8DemandMoved=1u<<13, Op8BudgetExceeded=1u<<14,
    Op8ReadFailed=1u<<15, Op8NoBackend=1u<<16, Op8StateFault=1u<<17,
    Op8GenerationMoved=1u<<18
};
typedef struct {
    uint64_t stamp, expires, epoch;
    uint32_t verified, covered, reservedMw, limitMw, clientMw[3];
} Op8PowerBudget;
typedef struct {
    Op8ThermalRecord thermal;
    uint64_t registration;
    Op8PowerBudget budget;
    uint32_t exclusive;
} Op8PowerSample;
typedef int (*Op8SamplePower)(void *,Op8PowerSample *);
typedef struct {
    uint64_t demand, registration, budgetEpoch, lastTime, lastStamp, lastBudget;
    uint32_t clients, required, veto;
} Op8PowerCheck;

/* 2026-12-14: Cost and safety checks
 * shared by runtime transitions and the pre-registration description. */
static inline uint32_t Op8CheckPowerInputs(const Op8PowerSample *s,Op8PowerCheck *check)
{
    const Op8ThermalRecord *r=&s->thermal;
    const Op8Thermal *t=&r->sensor;
    const Op8PowerBudget *b=&s->budget;
    uint32_t reason=r->veto | Op8ThermalVeto(t,r->now);
    if(r->version!=1 || !r->now)reason|=Op8BadFormat;
    if(t->mask!=OP8_TSENS_REQUIRED || t->deciC<=-300 || t->deciC>=1500)reason|=Op8SensorLost;
    if(t->deciC>=750)reason|=Op8Hot;
    if(s->exclusive!=1)reason|=Op8NotExclusive;
    if((uint32_t)s->registration!=2 || !(s->registration>>32))reason|=Op8SchemaMissing;
    if(s->registration!=check->registration || b->epoch!=check->budgetEpoch)reason|=Op8GenerationMoved;
    if(r->demand!=check->demand)reason|=Op8DemandMoved;
    if(r->now<check->lastTime || t->stamp<check->lastStamp || b->stamp<check->lastBudget)reason|=Op8Late;
    if(b->verified!=1 || !b->epoch || !b->limitMw || (b->covered&~7u) ||
       (b->covered&check->required)!=check->required || !b->stamp ||
       b->stamp>r->now || b->expires<=r->now || Op8AgeFault(r->now,b->stamp,t->period))
        reason|=Op8NoBudget;
    uint64_t total=b->reservedMw;
    for(unsigned k=0;k<3;k++)if(check->required&(1u<<k)){
        if(!b->clientMw[k])reason|=Op8NoBudget;
        total+=b->clientMw[k];
    }
    if(total>b->limitMw)reason|=Op8BudgetExceeded;
    check->lastTime=r->now;
    check->lastStamp=t->stamp;
    check->lastBudget=b->stamp;
    check->veto|=reason;
    return check->veto;
}
static inline uint32_t Op8CheckPower(const Op8PowerSample *s,Op8PowerCheck *check)
{
    Op8Plan plan;
    if(!Op8ResolveDemand(s->thermal.demand,&plan))check->veto|=Op8Incomplete;
    return Op8CheckPowerInputs(s,check);
}
#ifdef OP8_DESKTOP_BCM_LINK
/* #13: exactly MMU0.C0 and MMU1.C0 at F0, GPU not registered.
 * Never invent a GPU F0 or expose this predicate to a transition worker. */
static inline int Op8BcmPriorMmus(uint64_t demand)
{
    return (demand>>32)!=0 && (uint32_t)demand==0x65000000u;
}
static inline uint32_t Op8CheckBcmStart(const Op8PowerSample *s,Op8PowerCheck *check)
{
    if(!Op8BcmPriorMmus(s->thermal.demand) || check->clients!=6 || check->required!=7 ||
       s->registration!=0x100000002ULL)check->veto|=Op8Incomplete;
    return Op8CheckPowerInputs(s,check);
}
#endif
static inline Op8PowerCheck Op8PreparePower(const Op8PowerSample *s,uint32_t oldClients)
{
    Op8PowerCheck check={0};
    check.clients=Op8DescribeDemand(s->thermal.demand).clients;
    check.required=oldClients|check.clients;
    check.demand=s->thermal.demand;
    check.registration=s->registration;
    check.budgetEpoch=s->budget.epoch;
    if(oldClients>7)check.veto|=Op8StateFault;
    Op8CheckPower(s,&check);
    return check;
}
typedef struct {
    Op8SamplePower sample;
    void *context;
    Op8PowerCheck *check;
} Op8PowerPoll;
static inline int Op8PollPower(void *opaque)
{
    Op8PowerPoll *poll=(Op8PowerPoll *)opaque;
    Op8PowerSample next={0};
    if(poll->check->veto)return 0;
    if(poll->sample(poll->context,&next)!=1){
        poll->check->veto|=Op8ReadFailed;
        return 0;
    }
    return !Op8CheckPower(&next,poll->check);
}
/* A missing backend or budget must not touch even the vote registers.
 * Sampling must be read-only and must not reenter the serialized worker. */
/* 2026-12-14: Status and Fill may
 * inspect admission. They never execute a vote, even with a bound backend. */
static inline int Op8InspectPower(const Op8Resources *state,const Op8Backend *io,
    Op8SamplePower sample,void *context,Op8PowerCheck *check)
{
    if(!check)return 0;
    Op8PowerSample first={0};
    *check=(Op8PowerCheck){0};
    if(!state || state->fault){check->veto=Op8StateFault;return 0;}
    if(!sample || sample(context,&first)!=1){check->veto=Op8ReadFailed;return 0;}
    *check=Op8PreparePower(&first,state->clients);
    if(!io || !io->read || !io->apply)check->veto|=Op8NoBackend;
    if(check->veto)return 0;
    return 1;
}
static inline int Op8PowerTransition(Op8Resources *state,const Op8Backend *io,
    Op8SamplePower sample,void *context,Op8PowerCheck *check)
{
    if(!Op8InspectPower(state,io,sample,context,check))return 0;
    Op8PowerPoll poll={sample,context,check};
    int ok=Op8ReconcileChecked(state,check->clients,io,Op8PollPower,&poll);
    if(!ok && state->fault)check->veto|=Op8StateFault;
    return ok;
}
