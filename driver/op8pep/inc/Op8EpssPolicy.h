/* 2026-12-13:
 * IN2010 EPSS policy for the project's epss-ppm.h table. No MMIO or
 * registration. A choice is not an acknowledgement of a transition. */
#pragma once
#include "Op8Thermal.h"
typedef struct {
    ULONG64 epoch, now, until;
    ULONG domain, exclusive, governorActive, budgetValid, enabled, capRow, requestRow;
    Op8Thermal temperature;
} OP8_CPU_SAMPLE;
typedef struct {
    ULONG64 epoch, start, expiry, sampled;
    ULONG domain, members, oldRow, targetRow, targetKHz, ceiling, minRow;
} OP8_CPU_CHOICE;

/* Do not substitute the v3 governor's fixed fallback for the alternate PLL. */
static inline NTSTATUS Op8CpuDomain(const IN2010_EPSS_TABLE *table,ULONG cpu,IN2010_EPSS_TOPOLOGY *top)
{
    static const ULONG counts[3]={17,18,20};
    if(!table || !top || !table->Valid || !NT_SUCCESS(In2010GetEpssTopology(cpu,top)))
        return STATUS_INVALID_PARAMETER;
    const IN2010_EPSS_DOMAIN *d=&table->Domain[top->DomainId];
    /* 2026-12-13: Silver row zero may
     * remain unmeasured. Never advertise it or accept a request spanning it. */
    if(d->Count!=counts[top->DomainId])return STATUS_NOT_SUPPORTED;
    if(d->FrequenciesKnown!=TRUE && (top->DomainId || d->FrequencyKHz[0] ||
       d->FrequenciesKnown!=FALSE))return STATUS_NOT_SUPPORTED;
    for(ULONG i=0;i<d->Count;i++){
        ULONG f=d->FrequencyKHz[i];
        if(!top->DomainId && !i && !d->FrequenciesKnown)continue;
        if(!f || (i && f<=d->FrequencyKHz[i-1]) ||
           ((i || top->DomainId) && (f%19200 || f/19200>255)))return STATUS_DATA_ERROR;
    }
    return STATUS_SUCCESS;
}
static inline NTSTATUS Op8CpuPolicyOnly(const OP8_CPU_SAMPLE *s,ULONG domain,ULONG count)
{
    if(!s || s->domain!=domain || !s->epoch || !s->now || s->now>=s->until || s->exclusive!=1 ||
       s->governorActive || s->budgetValid!=1 ||
       (!domain && !s->capRow) || s->capRow>=count)return STATUS_INVALID_DEVICE_STATE;
    const Op8Thermal *t=&s->temperature;
    if(t->mask!=OP8_TSENS_REQUIRED || t->deciC<=-300 || t->deciC>=750 ||
       Op8ThermalVeto(t,s->now))return STATUS_DEVICE_NOT_READY;
    return STATUS_SUCCESS;
}
/* 2026-12-13: Policy is required
 * before touching an aperture. Hardware fields must then be read verbatim. */
static inline NTSTATUS Op8CpuAdmission(const OP8_CPU_SAMPLE *s,ULONG domain,ULONG count)
{
    NTSTATUS rc=Op8CpuPolicyOnly(s,domain,count);
    if(rc!=STATUS_SUCCESS)return rc;
    if(s->enabled!=1 || s->requestRow>=count || (!domain && !s->requestRow))
        return STATUS_INVALID_DEVICE_STATE;
    return STATUS_SUCCESS;
}
/* Inputs are kHz for PERF_SET. Resolve a representable point in the closed
 * interval. Limit the target to a verified domain ceiling, never widen bounds. */
static inline NTSTATUS Op8CpuChoose(const IN2010_EPSS_TABLE *table,ULONG cpu,
    const OP8_CPU_SAMPLE *s,const PEP_PPM_PERF_SET *r,OP8_CPU_CHOICE *out)
{
    IN2010_EPSS_TOPOLOGY top;
    if(!out || !r || r->MinimumPerformance>r->DesiredPerformance ||
       r->DesiredPerformance>r->MaximumPerformance)return STATUS_INVALID_PARAMETER;
    NTSTATUS rc=Op8CpuDomain(table,cpu,&top);
    if(!NT_SUCCESS(rc))return rc;
    const IN2010_EPSS_DOMAIN *d=&table->Domain[top.DomainId];
    rc=Op8CpuAdmission(s,top.DomainId,d->Count);
    if(!NT_SUCCESS(rc))return rc;
    if(r->TimeWindow || r->PerformanceTolerance)return STATUS_NOT_SUPPORTED;
    if(r->MinimumPerformance<d->FrequencyKHz[top.DomainId?0:1] ||
       r->MaximumPerformance>d->FrequencyKHz[d->Count-1])return STATUS_INVALID_PARAMETER;
    ULONG low=0,high=s->capRow;
    while(low<d->Count && d->FrequencyKHz[low]<r->MinimumPerformance)++low;
    while(high && d->FrequencyKHz[high]>r->MaximumPerformance)--high;
    if(low>high || d->FrequencyKHz[high]>r->MaximumPerformance)return STATUS_NOT_SUPPORTED;
    ULONG row=low;
    while(row<high && d->FrequencyKHz[row]<r->DesiredPerformance)++row;
    if(!top.DomainId && !row)return STATUS_NOT_SUPPORTED;
    OP8_CPU_CHOICE staged={s->epoch,s->now,s->until,s->temperature.stamp,
        top.DomainId,top.MemberMask,s->requestRow,row,d->FrequencyKHz[row],high,low};
    *out=staged;
    return STATUS_SUCCESS;
}
static inline NTSTATUS Op8CpuChooseState(const IN2010_EPSS_TABLE *table,ULONG cpu,
    const OP8_CPU_SAMPLE *s,const PEP_PPM_PERF_SET_STATE *r,OP8_CPU_CHOICE *out)
{
    if(!r || !out || r->MaximumPerformanceState>r->DesiredPerformanceState ||
       r->DesiredPerformanceState>r->MinimumPerformanceState)return STATUS_INVALID_PARAMETER;
    IN2010_EPSS_TOPOLOGY top;
    NTSTATUS rc=Op8CpuDomain(table,cpu,&top);
    if(!NT_SUCCESS(rc))return rc;
    const IN2010_EPSS_DOMAIN *d=&table->Domain[top.DomainId];
    if(r->MinimumPerformanceState>=d->Count)return STATUS_INVALID_PARAMETER;
    if(r->EnergyPerformancePreference)return STATUS_NOT_SUPPORTED;
    ULONG last=d->Count-1;
    PEP_PPM_PERF_SET req={d->FrequencyKHz[last-r->MinimumPerformanceState],
        d->FrequencyKHz[last-r->MaximumPerformanceState],
        d->FrequencyKHz[last-r->DesiredPerformanceState],0,0};
    return Op8CpuChoose(table,cpu,s,&req,out);
}
/* Verify the request register separately from the hardware L value. The
 * caller serializes one transaction per domain and supplies fresh samples. */
static inline NTSTATUS Op8CpuVerify(const IN2010_EPSS_TABLE *table,ULONG cpu,
    const OP8_CPU_CHOICE *p,const OP8_CPU_SAMPLE *s,ULONG domainL,BOOLEAN after)
{
    IN2010_EPSS_TOPOLOGY top;
    NTSTATUS rc=Op8CpuDomain(table,cpu,&top);
    if(!NT_SUCCESS(rc))return rc;
    const IN2010_EPSS_DOMAIN *d=&table->Domain[top.DomainId];
    rc=Op8CpuAdmission(s,top.DomainId,d->Count);
    if(!NT_SUCCESS(rc))return rc;
    if(!p || p->domain!=top.DomainId || p->members!=top.MemberMask ||
       s->epoch!=p->epoch || s->now<p->start || s->now>=p->expiry ||
       s->temperature.stamp<p->sampled || p->oldRow>=d->Count ||
       p->targetRow<p->minRow || p->targetRow>p->ceiling || p->ceiling>=d->Count ||
       p->targetRow>s->capRow || p->targetKHz!=d->FrequencyKHz[p->targetRow] ||
       s->requestRow!=(after?p->targetRow:p->oldRow))return STATUS_INVALID_DEVICE_STATE;
    if(!after)return STATUS_SUCCESS;
    if(!top.DomainId && !p->targetRow)return STATUS_NOT_SUPPORTED;
    if(s->now==p->start || domainL!=p->targetKHz/19200)return STATUS_DEVICE_NOT_READY;
    return STATUS_SUCCESS;
}
