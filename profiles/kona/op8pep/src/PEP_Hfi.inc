/* SPDX-License-Identifier: MIT */
/* A650 GMU HFI v2. Only inside an owner-held
 * noncached, single-writer command window. Never search for a live QCDX ring.
 * The owner pins CX, the GMU clock and the IOMMU mapping until return.
 */
/* QCDX reserves 3 headers (42 DWORDs).
 * The XNU layout with 17 header slots has a different command offset. */
enum { QueueWords=1024, QueueHeader=12, TableWords=6+3*QueueHeader,
       FirstRing=(TableWords+3)&~3, MsgRing=FirstRing+QueueWords };
static BOOLEAN HfiLive(const OP8_GMU_WINDOW *w,ULONG64 generation)
{
    return Op8MmuGmuPinned() && w->generation==generation && w->until>KeQueryInterruptTime() &&
        w->held && w->held(w->owner,generation);
}
static BOOLEAN HfiValid(const OP8_GMU_WINDOW *w,ULONG64 generation)
{
    if (!w || !w->table || !w->regs || !w->owner || !w->measureKHz || !w->noncached ||
        !w->tableIova || (w->tableIova&15) || w->tableIova>MAXULONG-4*(MsgRing+2*QueueWords) ||
        !w->exclusive || w->bytes<4*(MsgRing+2*QueueWords) || w->regBytes<4*0x5195 ||
        (((ULONG_PTR)w->regs|(ULONG_PTR)w->table)&3) || !HfiLive(w,generation)) return FALSE;
    const ULONG word[]={0x5180,0x5185,0x5191,0x5192,0x5194};
    for (ULONG i=0;i<RTL_NUMBER_OF(word);i++)
        if (MmGetPhysicalAddress((PVOID)(w->regs+word[i])).QuadPart!=0x03d6a000LL+4*word[i])
            return FALSE;
    ULONG ctrl=READ_REGISTER_ULONG(w->regs+0x5180);
    if (ctrl==MAXULONG || !(ctrl&1) ||
        READ_REGISTER_ULONG(w->regs+0x5185)!=w->tableIova) return FALSE;
    volatile ULONG *h=w->table;
    if (h[0]!=0x20 || h[1]!=TableWords || h[2]!=6 || h[3]!=QueueHeader || h[4]!=3 || h[5]!=3)
        return FALSE;
    for (ULONG i=0;i<3;i++) {
        volatile ULONG *q=h+6+QueueHeader*i;
        if (q[0]!=1 || q[1]!=w->tableIova+4*(FirstRing+i*QueueWords) ||
            q[2]!=(0x100u|i) || q[3]!=QueueWords || q[4] || q[5] || q[10]>=QueueWords || q[11]>=QueueWords ||
            (q[10]&3) || q[10]!=q[11]) return FALSE;
    }
    return !(READ_REGISTER_ULONG(w->regs+0x5192)&1);
}
/* No retries of an issued command. Unknown responses are left at the head
 * for the owner. A timed-out epoch has to be recovered by the GPU stack. */
static NTSTATUS Transfer(PVOID ctx,const OP8_GMU_SAMPLE *s,const OP8_GMU_WINDOW *w)
{
    if (!s || KeGetCurrentIrql()!=PASSIVE_LEVEL || !s->active || s->reset || Op8FabricFrozen())
        return STATUS_INVALID_PARAMETER;
    if (!Caller() || !Op8MmuReady() || !HfiValid(w,s->epoch)) return STATUS_DEVICE_NOT_READY;
    volatile ULONG *tx=w->table+6,*rx=tx+QueueHeader;
    ULONG command[4],answer[3];
    NTSTATUS st=Decide(ctx,s,command);
    if (st!=STATUS_SUCCESS) return st;
    Enter();
    if (ctx!=g_Op8PublishedDevice || !gmu.active || gmu.header!=command[0] ||
        gmu.cfg.epoch!=s->epoch || gmu.blocked) {Leave();return STATUS_INVALID_DEVICE_STATE;}
    if (!HfiValid(w,s->epoch) || !Op8BcmDynamicPublished() || gmu.bcmEpoch!=Op8BcmEpoch()) goto failed;
    ULONG pos=tx[11];
    if (pos>=QueueWords || (pos&3) || pos!=tx[10]) goto failed;
    for (ULONG i=0;i<4;i++) w->table[FirstRing+pos+i]=command[i];
    KeMemoryBarrier();
    tx[11]=(pos+4)&(QueueWords-1);
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG(w->regs+0x5194,1);
    ULONG64 end=gmu.sent+1000000ULL;
    LARGE_INTEGER sleep;sleep.QuadPart=-1000;
    while (KeQueryInterruptTime()<end && HfiLive(w,s->epoch)) {
        ULONG irq=READ_REGISTER_ULONG(w->regs+0x5192);
        if (irq==MAXULONG || rx[5] || tx[5] || w->table[6+2*QueueHeader+5]) break;
        if (irq&1) {
            ULONG at=rx[10],wr=rx[11];
            KeMemoryBarrier();
            if (at>=QueueWords || wr>=QueueWords || ((at|wr)&3) || at==wr) break;
            ULONG length=(w->table[MsgRing+at]>>8)&255;
            ULONG aligned=(length+3)&~3u;
            if (length!=RTL_NUMBER_OF(answer) || aligned!=((wr-at)&(QueueWords-1))) break;
            for (ULONG i=0;i<length;i++) answer[i]=w->table[MsgRing+((at+i)&(QueueWords-1))];
            if (((answer[0]>>16)&15)!=1 || (answer[0]&255)!=30 || answer[1]!=command[0] ||
                ((answer[0]>>8)&255)!=length || rx[11]!=wr || rx[10]!=at) break;
            WRITE_REGISTER_ULONG(w->regs+0x5191,1);
            KeMemoryBarrier();rx[10]=wr;KeMemoryBarrier();
            if (!HfiLive(w,s->epoch)) goto failed;
            /* A successful reply can precede
             * the actual frequency transition. Sample within the same
             * absolute deadline, never issue a second command. */
            ULONG goal=gmu.table[gmu.requested].khz;
            Leave();
            if (answer[2]) return Ack(ctx,s->epoch,answer,length,0);
            ULONG observed=0;
            while (KeQueryInterruptTime()<end && HfiLive(w,s->epoch)) {
                if (tx[10]==tx[11] && tx[11]==((pos+4)&(QueueWords-1))) {
                    observed=w->measureKHz(w->owner);
                    if (observed==goal && HfiLive(w,s->epoch))
                        return Ack(ctx,s->epoch,answer,length,observed);
                }
                KeDelayExecutionThread(KernelMode,FALSE,&sleep);
            }
            return STATUS_IO_TIMEOUT;
        }
        KeDelayExecutionThread(KernelMode,FALSE,&sleep);
    }
failed:
    st=Block();Leave();return st;
}
