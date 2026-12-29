/* SPDX-License-Identifier: MIT
 *  OnePlus 8 DRV2. The old 256 floor covered
 * the two active buses, not every firmware request. Preserve both
 * snapshots, then reconcile dependencies in level space. No raw
 * voltage or index from another rail may reach a command slot.
 */
static BOOLEAN PriorArcRead(WDFDEVICE device)
{
    UCHAR buf[112]={0};
    ULONG bytes=0,count=0;
    OP8_ARGS it;
    if (!device || Op8AcpiEvaluate(device,'1VRA',buf,sizeof(buf),&bytes)!=STATUS_SUCCESS ||
        bytes>sizeof(buf) || Op8ArgsBegin(buf,bytes,&it,&count)!=STATUS_SUCCESS || count!=1)
        return FALSE;
    const ACPI_METHOD_ARGUMENT UNALIGNED *a=Op8ArgsNext(&it);
    if (!a || a->Type!=ACPI_METHOD_ARGUMENT_BUFFER || a->DataLength!=sizeof(arcBoot.prior) ||
        it.Cur!=it.End || it.End!=buf+bytes) return FALSE;
    RtlCopyMemory(arcBoot.prior,(const VOID *)a->Data,sizeof(arcBoot.prior));
    const ULONG *v=arcBoot.prior;
    return v[0]==1 && v[1]==OP8_RSC_DRV && v[2]==3 && (v[3]&~0x3f00u)==7;
}
static BOOLEAN AdoptArc(WDFDEVICE device,OP8_RAIL *display)
{
    static const USHORT levels[3][9]={
        {0,16,128,192,224,256,320,384,416},
        {0,16,64,128,192,256,320,384,416},
        {0,64,128,192,256,384}
    };
    OP8_RAIL *rail[]={&fabric[1],&fabric[0],display};
    if (!arcBoot.known || (rootSet.valid&7)!=7 || !PriorArcRead(device)) return FALSE;
    for (ULONG i=0;i<3;i++) {
        const OP8_RAIL_TABLE *t=&rail[i]->Table;
        const ULONG *before=arcBoot.prior+4+i*4,*after=rootSet.fw+8+i*4;
        ULONG corner=Op8RailCorner(t,arcBoot.mol[i]);
        if (t->Count!=(i==2?6u:9u) || !corner || corner>=t->Count ||
            t->Level[corner]!=arcBoot.mol[i] ||
            !RtlEqualMemory(t->Level,levels[i],t->Count*sizeof(USHORT)) ||
            before[0]!=t->Addr || after[0]!=t->Addr ||
            (i<2 && after[1]!=rail[i]->Floor)) return FALSE;
        ULONG top=max(rail[i]->Floor,corner);
        for (ULONG k=1;k<=3;k++) {
            if (before[k]>=t->Count || after[k]>=t->Count) return FALSE;
            top=max(top,max(before[k],after[k]));
        }
        arcBoot.held[i]=top;
    }
    ULONG required=max(cxTable.Level[arcBoot.held[1]],display->Table.Level[arcBoot.held[2]]);
    ULONG parent=Op8RailCorner(&mxTable,required);
    if (parent>=mxTable.Count) return FALSE;
    arcBoot.held[0]=max(arcBoot.held[0],parent);
    for (ULONG i=0;i<3;i++) rail[i]->Floor=arcBoot.held[i];
    arcBoot.valid=TRUE;
    return TRUE;
}
/* A reduced SLEEP set borrows only a
 * difference explicitly present in the two firmware snapshots.
 * The three PCIe GDSCs are retained, hence their 256 requirement.
 * Keep all client votes, including SMMU, ADSP, SLPI and display.
 * A missing row keeps the larger ACTIVE/WAKE value on that rail. */
static BOOLEAN SharedArcSleep(OP8_ROOT_PROGRAM *p)
{
    InterlockedExchange64(&rootSet.loan,0);
    if (!arcBoot.valid || p->rails!=5 || fabricState[32]!=3 ||
        !ioBus.ready || ioBus.ever!=IoAll || ioBus.physical ||
        !g_Op8Features.UfsBranch || !rfBus.submitted || rfBus.clients ||
        rfBus.live!=rfBus.base || !ufsBus.submitted || ufsBus.live ||
        tcuBus.held || scan.pending || scan.consumers ||
        !Op8DspIdleReady() || !Op8DspEdgeReady()) return TRUE;
    ULONG64 loan=Op8TcuArcToken();
    if (!loan) return TRUE;
    const OP8_RAIL *rail[]={&fabric[1],&fabric[0]};
    ULONG low[2]={p->arc[0].Data,p->arc[1].Data};
    for (ULONG i=0;i<2;i++) {
        const ULONG *before=arcBoot.prior+4+4*i,*after=rootSet.fw+8+4*i;
        if (!(arcBoot.prior[3]&(1u<<(8+2*i))) || before[2]!=after[2]) continue;
        const OP8_RAIL *r=rail[i];
        ULONG need=Op8RailCorner(&r->Table,max(256u,arcBoot.mol[i]));
        need=max(need,before[2]);
        for (ULONG j=0;j<OP8_RAIL_USERS;j++) need=max(need,r->Want[j]);
        if (need>low[i]) return FALSE;
        low[i]=need;
    }
    ULONG supply=max(cxTable.Level[low[1]],activeRail.Table.Level[p->arc[2].Data]);
    ULONG mx=Op8RailCorner(&mxTable,supply);
    low[0]=max(low[0],mx);
    if (low[0]>p->arc[0].Data) return FALSE;
    if (low[0]==p->arc[0].Data && low[1]==p->arc[1].Data) return TRUE;
    if (loan!=Op8TcuArcToken()) return FALSE;
    p->arcSleep[p->rails-2].Data=low[1];
    p->arcSleep[p->rails-1].Data=low[0];
    p->arcLoan=loan;
    InterlockedExchange64(&rootSet.loan,(LONG64)loan);
    return TRUE;
}
static BOOLEAN SharedArcHeld(VOID)
{
    ULONG64 loan=(ULONG64)InterlockedCompareExchange64(&rootSet.loan,0,0);
    return !loan || loan==Op8TcuArcToken();
}
/* Snapshot of the last computed request.
 * The armed bit describes the slots, never a physical voltage. */
VOID Op8ArcFloorReport(ULONG *out)
{
    RtlZeroMemory(out,24*sizeof(*out));
    if (!railEnabled || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    OP8_ROOT_PROGRAM *p=&rootSet.data;
    out[0]=1;out[1]=arcBoot.valid;out[2]=arcBoot.prior[3];
    out[3]=rootSet.state==SetsArmed;out[4]=rootSet.code;
    out[5]=!!InterlockedCompareExchange64(&rootSet.loan,0,0);
    for (ULONG i=0;i<3;i++) {
        ULONG *r=out+6+6*i;
        r[0]=arcBoot.mol[i];r[1]=arcBoot.prior[5+4*i];r[2]=arcBoot.prior[6+4*i];
        r[3]=arcBoot.held[i];
        if (p->rails==3 || p->rails==5) {
            r[4]=p->arcSleep[p->rails-1-i].Data;r[5]=p->arc[i].Data;
        }
    }
    KeReleaseMutex(&railLock,FALSE);
}
