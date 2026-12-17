/* 2026-12-14: D image G1MD
 * and SM8250 A6xx HFI v2. A measured handoff is not a later OS vote. */
#pragma once
#include <stdint.h>
#define OP8_GMU_F0_HZ 200000000u
enum {Op8RateInvalid,Op8RateDifferent,Op8RateMatched};
static inline uint32_t Op8GmuCountHz(uint32_t count,uint32_t ticks)
{
    if(!count || count>=0x1ffffffu || (ticks!=4096u && ticks!=32768u && ticks!=65536u))return 0;
    uint64_t hz=((10ull*count+15ull)*4800000ull*4ull)/(10ull*ticks+35ull);
    return hz>UINT32_MAX?0:(uint32_t)hz;
}
static inline unsigned Op8HandoffRate(const uint32_t *p,unsigned count,uint32_t *hz)
{
    if(!p || !hz || count!=12)return Op8RateInvalid;
    *hz=0;
    /* 2026-12-14: V7 keeps the existing
     * reference and divider branches and uses the D firmware's long window. */
    int v7=p[11]==0x37470108u;
    if(v7 && (p[4]!=0x602u || p[5]!=0x4221u || p[6]!=OP8_GMU_F0_HZ ||
       p[10]!=15u))return Op8RateInvalid;
    if(p[0]!=0x00ff00ffu || (p[1]!=1 && p[1]!=2) || p[3] || p[4]==UINT32_MAX ||
       ((p[5]>>28)!=0 && (p[5]>>28)!=2) || p[9] || (p[10]&~255u) || (!v7 && !(p[10]&128u)) ||
       (!v7 && p[11]!=0x35470108u) || p[7]>=p[8])return Op8RateInvalid;
    uint32_t s=Op8GmuCountHz(p[7],4096),f=Op8GmuCountHz(p[8],v7?32768:65536);
    if(!s || !f || (s>f?s-f:f-s)>f/100u)return Op8RateInvalid;
    *hz=f;
    uint32_t delta=f>OP8_GMU_F0_HZ?f-OP8_GMU_F0_HZ:OP8_GMU_F0_HZ-f;
    return delta<=OP8_GMU_F0_HZ/200u?Op8RateMatched:Op8RateDifferent;
}
/* 2026-12-14: The perf index selects
 * a GX entry, never a CX/GMU index. Frequencies on this wire are kHz. */
static inline int Op8FrequencyTables(const uint32_t *wire,unsigned words,
    uint32_t echo,unsigned gpuIndex,uint32_t *gpuHz,uint32_t *gmuHz)
{
    if(!wire || !gpuHz || !gmuHz || gpuHz==gmuHz || words!=59)return 0;
    *gpuHz=0;*gmuHz=0;
    if((wire[0]&0xfffffu)!=0x3b04 || echo!=wire[0] ||
       wire[1]<2 || wire[1]>16 || wire[2]!=3 || gpuIndex>=wire[1] || !gpuIndex ||
       wire[5] || wire[52] || !wire[54] || wire[54]!=wire[56] || wire[54]>UINT32_MAX/1000u)return 0;
    for(unsigned j=1;j<wire[1];++j)
        if(wire[5+3*j]<=wire[2+3*j] || wire[5+3*j]>UINT32_MAX/1000u)return 0;
    *gpuHz=wire[5+3*gpuIndex]*1000u;
    *gmuHz=wire[54]*1000u;
    return 1;
}
