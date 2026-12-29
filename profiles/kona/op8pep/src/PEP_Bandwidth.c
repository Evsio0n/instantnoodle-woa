/* SPDX-License-Identifier: MIT
 *  SM8250 MC0/SH0/ACV.
 * Follow Linux v6.12 bcm-voter.c integer scaling; 1 is the minimum nonzero vote.
 * Keep command grouping and wait policy separate from software AB/IB aggregation.
 */
#include "op8pep.h"
#include "Op8Rpmh.h"
#include "Op8Bandwidth.h"

static KONA_BW_RECORD hist;
static volatile LONG locked;
static ULONG64 Div(ULONG64 x,ULONG64 y) { return x && x<y ? 1 : x/y; }
static BOOLEAN Scale(ULONG64 bytes,ULONG bus,const KONA_BCM_AUX *aux,ULONG *out)
{
    if (!bus || !aux->unit || !aux->width || bytes%1000) return FALSE;
    ULONG64 kb=bytes/1000;
    if (kb>MAXULONGLONG/aux->width) return FALSE;
    ULONG64 norm=Div(kb*aux->width,bus);
    if (norm>MAXULONGLONG/1000) return FALSE;
    ULONG64 v=Div(norm*1000,aux->unit);
    if (v>0x3fff) return FALSE;
    *out=(ULONG)v;
    return TRUE;
}
VOID Op8BandwidthInit(const UCHAR *db,ULONG size)
{
    KONA_BW_RECORD r={0};
    r.version=1;
    for (ULONG i=0;i<3;i++){
        OP8_RPMH_ENTRY entry={0};
        if (!Op8CmdDbFind(db,size,Op8KonaBcm[i+1].name,OP8_RPMH_BCM,&entry) ||
            entry.Addr!=Op8KonaBcm[i+1].address || entry.AuxBytes!=8) return;
        RtlCopyMemory(&r.aux[i].unit,entry.Aux,4);
        r.aux[i].width=entry.Aux[4]|((ULONG)entry.Aux[5]<<8);
        if (i!=2 && (!r.aux[i].width || !r.aux[i].unit)) return;
    }
    r.dbReady=1;
    if (!InterlockedCompareExchange(&locked,1,0)) {
        hist=r;
        InterlockedExchange(&locked,0);
    }
}
/* Require a representable 8369 MB/s vote
 * using the current board's cmd-db. No candidate is committed here. */
BOOLEAN Op8BandwidthReady(VOID)
{
    if (InterlockedCompareExchange(&locked,1,0)) return FALSE;
    ULONG mc=0,sh=0;
    BOOLEAN ok=hist.dbReady && Scale(8369000000ULL,4,&hist.aux[0],&mc) && mc &&
        Scale(8369000000ULL,16,&hist.aux[1],&sh) && sh &&
        hist.aux[2].unit==1 && hist.aux[2].width==0;
    InterlockedExchange(&locked,0);
    return ok;
}
BOOLEAN Op8BandwidthCapture(const Op8Bw *levels,ULONG n,Op8Command *stage)
{
    if (!levels || n!=DdrLevels || InterlockedCompareExchange(&locked,1,0)) return FALSE;
    hist.valid=0;
    hist.samples++;
    if (!hist.dbReady) goto done;
    for (ULONG l=0;l<n;l++) for (ULONG i=0;i<3;i++) {
        ULONG ab=0,ib=0;
        if (i==2) {
            if (levels[l].ib || levels[l].ab) ib=8;
        } else {
            ULONG width=i?16:4;
            if (!Scale(levels[l].ab,width*4,&hist.aux[i],&ab) ||
                !Scale(levels[l].ib,width,&hist.aux[i],&ib)) goto done;
            /* A zero request stays zero.
             * Use the qualified QCDX framing even at the lowest row. */
        }
        Op8Command *cmd=&hist.candidate[l*3+i];
        cmd->addr=Op8KonaBcm[i+1].address;
        cmd->data=0x60000000u|(ab<<14)|ib;
        cmd->wait=(i==0);
    }
    /* Publish only the exact
     * request that produced the conversion. Keep the GMU ABI and its one
     * wait per level. Never leave a partially converted destination. */
    if (stage) {
        for (ULONG k=0;k<MaxCommands;k++)
            if (stage[k].addr!=hist.candidate[k].addr || stage[k].wait!=hist.candidate[k].wait)
                goto done;
        RtlCopyMemory(stage,hist.candidate,sizeof(hist.candidate));
    }
    hist.valid=1;
done:
    if (!hist.valid) RtlZeroMemory(hist.candidate,sizeof(hist.candidate));
    BOOLEAN result=hist.valid!=0;
    InterlockedExchange(&locked,0);
    return result;
}
VOID Op8BandwidthSave(WDFKEY key)
{
    KONA_BW_RECORD copy;
    if (InterlockedCompareExchange(&locked,1,0)) return;
    copy=hist;
    InterlockedExchange(&locked,0);
    PutBinary(key,L"Status_BcmCandidateV1",&copy,sizeof(copy));
}
