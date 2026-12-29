/* SPDX-License-Identifier: MIT
 *  PCIe0 and PCIe2 -> SN12, active only.
 * IN2010 DT: 500 kB/s sustained, 800 kB/s peak per active port,
 * 16-byte slave, one aggregation port. Use the sum for simultaneous
 * traffic, the maximum for the clock. Preserve all firmware minima.
 * This does not change RF supply, PCI link speed, DDR or SIM state.
 */
enum { RadioSn12=0x50088u };
static struct {
    BOOLEAN db,known,submitted;
    ULONG base,live,clients,unit,width,changes,wakes,misses,last;
} rfBus;
static BOOLEAN RadioIdleLocked(VOID)
{
    return !rfBus.submitted || (rfBus.known && !rfBus.clients && rfBus.live==rfBus.base);
}
static VOID RadioDb(const UCHAR *data,ULONG size)
{
    OP8_RPMH_ENTRY e={0};
    RtlZeroMemory(&rfBus,sizeof(rfBus));
    if (!g_Op8Features.UfsBranch || !g_Op8Features.RootSets ||
        !Op8CmdDbFind(data,size,"SN12",OP8_RPMH_BCM,&e) ||
        e.Addr!=RadioSn12 || e.AuxBytes!=8) return;
    RtlCopyMemory(&rfBus.unit,e.Aux,4);
    rfBus.width=e.Aux[4]|((ULONG)e.Aux[5]<<8);
    rfBus.db=rfBus.unit==530000 && rfBus.width==16 && e.Aux[6]==3 && !e.Aux[7];
}
static VOID RadioFloor(const ULONG *r)
{
    if (!rfBus.db || r[0]!=RadioSn12 || !TcuWord(r[1]) ||
        !TcuWord(r[2]) || !TcuWord(r[3]) || !(r[1]&0x20000000u) ||
        !(r[1]&0x0fffc000u) || !(r[1]&0x3fffu)) return;
    rfBus.base=TcuUnion(TcuUnion(r[1],r[2],0),r[3],0);
    rfBus.live=r[1]|0x40000000u;
    rfBus.known=TRUE;
}
static ULONG RadioWord(ULONG mask)
{
    if (!mask) return rfBus.base;
    ULONG count=(mask&1u)+((mask>>1)&1u);
    ULONG scale=rfBus.unit*16u;
    ULONG avg=(count*500000u*rfBus.width+scale-1)/scale;
    ULONG peak=(800000u*rfBus.width+scale-1)/scale;
    return TcuUnion(rfBus.base,0x20000000u|(avg<<14)|peak,0);
}
BOOLEAN Op8RadioBandwidth(ULONG mask)
{
    if (!g_Op8Features.UfsBranch) return TRUE;
    if (mask>3 || KeGetCurrentIrql()!=PASSIVE_LEVEL || !railEnabled) return FALSE;
    if (!BeginActive()) return FALSE;
    BOOLEAN ok=TRUE;
    if (!rfBus.known) goto done;
    ULONG request=RadioWord(mask);
    /* The two PCIe paths also traverse
     * SH0 and MC0. Equal SN12 values can hide a change on those paths.
     * Commit all nine words as one ordered AMC on the matched board. */
    if (ioBus.ready) {
        ULONG next=(ioBus.physical&~IoRadio)|mask;
        if (rfBus.submitted && ioBus.physical==next && request==rfBus.live) {
            rfBus.clients=mask;goto done;
        }
        rfBus.last=StorageTransaction(next,FALSE,TRUE);
        ok=rfBus.last==OP8_RSC_OK;
        if (ok) {
            rfBus.clients=mask;rfBus.changes++;
        } else rfBus.misses++;
        goto done;
    }
    if (request==rfBus.live && rfBus.submitted) {rfBus.clients=mask;goto done;}
    ok=FALSE;
    if (!fabricReady || !railReady || freeze || scan.pending || activeRsc.Broken ||
        !tcuBus.held || !OtherTcsIdle(RadioSn12) || !StableController(&activeRsc,FALSE)) {
        rfBus.last=OP8_RSC_BUSY;
    } else {
        rfBus.last=Op8RscRadio(&activeRsc,request);
        if (activeRsc.Broken || rfBus.last>=OP8_RSC_TIMEOUT) railReady=FALSE;
    }
    if (railReady && rfBus.last==OP8_RSC_OK) {
        rfBus.clients=mask;rfBus.live=request;rfBus.submitted=TRUE;
        rfBus.changes++;ok=TRUE;
    } else {
        rfBus.misses++;
        /* Before our first request the original radio vote is intact.
         * An uncertain submission or a failed resume is never hidden. */
        if (!rfBus.submitted && railReady && !activeRsc.Broken && rfBus.last==OP8_RSC_BUSY) {
            rfBus.known=FALSE;ok=TRUE;
        }
    }
done:
    EndActive();
    return ok;
}
/* A forced replay can restore both
 * clients without advancing the last-CPU epoch. Use the effective
 * mask, not just the last requested SN12 value. */
ULONG Op8RadioEffective(ULONG demand)
{
    if (!railEnabled || KeGetCurrentIrql()!=PASSIVE_LEVEL) return demand;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    ULONG enabled=demand;
    if (rfBus.submitted && rfBus.known) {
        if (ioBus.ready) enabled|=ioBus.physical&IoRadio;
        else if (rfBus.live!=RadioWord(demand)) enabled=IoRadio;
    }
    KeReleaseMutex(&railLock,FALSE);
    return enabled;
}
VOID Op8RadioBusReport(ULONG *out)
{
    RtlZeroMemory(out,12*sizeof(*out));
    if (!railEnabled || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    ULONG r[12]={1,rfBus.db,rfBus.known,rfBus.submitted,rfBus.clients,rfBus.base,
        rfBus.live,rfBus.changes,rfBus.wakes,rfBus.misses,rfBus.last,rfBus.unit};
    RtlCopyMemory(out,r,sizeof(r));
    KeReleaseMutex(&railLock,FALSE);
}
