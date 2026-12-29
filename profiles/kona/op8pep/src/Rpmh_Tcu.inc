/* SPDX-License-Identifier: MIT
 *  IN2010 apps_smmu active-only path.
 * The device tree requests 1000 kB/s instantaneous from master 0xa1
 * to 0x273: GEMNOC -> SN11 -> CNOC -> CN0 -> IMEM configuration.
 * This is not the system TCU page-walk path or a GPU HFI command.
 */
static struct {
    BOOLEAN db,known,held;
    ULONG raw[14],active[2],low[2],peak[2],idle[2],last,submits;
} tcuBus;
static const ULONG tcuAddr[]={0x500a4,0x50074};
static VOID TcuDb(const UCHAR *db,ULONG bytes)
{
    static const struct {const char *name;ULONG unit,width,vcd,bus;} spec[]={
        {"SN11",530000,16,3,16},{"CN0",20000,4,5,4}
    };
    tcuBus.db=FALSE;
    tcuBus.known=FALSE;
    if (!g_Op8Features.SmmuBcm && (!g_Op8Features.TcuRetention || !g_Op8Features.SleepTcs)) return;
    for (ULONG i=0;i<2;i++) {
        OP8_RPMH_ENTRY e;
        ULONG unit;
        if (!Op8CmdDbFind(db,bytes,spec[i].name,OP8_RPMH_BCM,&e) ||
            e.Addr!=tcuAddr[i] || e.AuxBytes!=8) return;
        RtlCopyMemory(&unit,e.Aux,sizeof(unit));
        ULONG width=e.Aux[4]|((ULONG)e.Aux[5]<<8);
        if (unit!=spec[i].unit || width!=spec[i].width || e.Aux[6]!=spec[i].vcd || e.Aux[7]) return;
        ULONG scale=unit*spec[i].bus;
        tcuBus.peak[i]=(1000000u*width+scale-1)/scale;
        if (!tcuBus.peak[i] || tcuBus.peak[i]>0x3fffu) return;
    }
    tcuBus.db=TRUE;
}
static BOOLEAN TcuWord(ULONG v)
{
    return !(v&0x90000000u) && ((v&0x20000000u) || !(v&0x0fffffffu));
}
static ULONG TcuUnion(ULONG a,ULONG b,ULONG minimum)
{
    ULONG x=max((a>>14)&0x3fffu,(b>>14)&0x3fffu);
    ULONG y=max(max(a&0x3fffu,b&0x3fffu),minimum);
    ULONG valid=(x || y)?0x20000000u:((a|b)&0x20000000u);
    return 0x40000000u|valid|(x<<14)|y;
}
static VOID TcuFloor(WDFDEVICE device)
{
    if (!tcuBus.db || !device) return;
    UCHAR buffer[128]={0};
    ULONG bytes=0,count=0;
    OP8_ARGS args;
    if (Op8AcpiEvaluate(device,'1BCT',buffer,sizeof(buffer),&bytes)!=STATUS_SUCCESS ||
        bytes>sizeof(buffer) || Op8ArgsBegin(buffer,bytes,&args,&count)!=STATUS_SUCCESS ||
        count!=1) return;
    const ACPI_METHOD_ARGUMENT UNALIGNED *a=Op8ArgsNext(&args);
    if (!a || a->Type!=ACPI_METHOD_ARGUMENT_BUFFER || a->DataLength!=sizeof(tcuBus.raw) ||
        args.Cur!=args.End || args.End!=buffer+bytes) return;
    ULONG *v=tcuBus.raw;
    RtlCopyMemory(v,(const VOID *)a->Data,sizeof(tcuBus.raw));
    if (v[0]!=1 || v[1]!=OP8_RSC_DRV || v[2]!=8 || v[3]!=16 || v[4]!=2 || v[5]!=5)
        return;
    for (ULONG i=0;i<2;i++) {
        ULONG *entry=v+6+4*i;
        if (entry[0]!=tcuAddr[i] || !TcuWord(entry[1]) || !TcuWord(entry[2]) ||
            !TcuWord(entry[3])) return;
        /* A separate VCD commit per command. Keep the boot-time
         * minimum even if the firmware's recorded sleep row is lower. */
        tcuBus.low[i]=TcuUnion(entry[1],entry[2],0);
        tcuBus.active[i]=TcuUnion(tcuBus.low[i],entry[3],tcuBus.peak[i]);
        /* In runtime D3 remove only the
         * active-only 1000 kB/s increment. Keep all three older minima. */
        tcuBus.idle[i]=TcuUnion(tcuBus.low[i],entry[3],0);
    }
    tcuBus.known=TRUE;
}
static BOOLEAN TcuSetActive(BOOLEAN active)
{
    if (!g_Op8Features.SmmuBcm && (!active || !g_Op8Features.TcuRetention)) return active;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !InterlockedCompareExchange(&railEnabled,1,1))
        return FALSE;
    BOOLEAN ok=FALSE;
    if (!BeginActive()) return FALSE;
    if (!tcuBus.known || !railReady || !fabricReady || freeze || activeRsc.Broken ||
        !activeRsc.Context || activeRsc.Tcs!=8 || activeRsc.Commands!=16) goto done;
    /* An active disk still owns the
     * shared configuration path. Do not overwrite it with TCU-only data. */
    /* USB control traffic also
     * reaches CN0 and SN11. Never overwrite either client's floor. */
    if ((ufsBus.live || ioBus.physical) && (!active || !tcuBus.held)) goto done;
    /* Keep the configuration path until
     * the shared PCIe minimum is back at the inherited level. */
    if (!active && !RadioIdleLocked()) goto done;
    if (tcuBus.held!=active) {
        if (!active && tcuBus.active[0]==tcuBus.idle[0] &&
            tcuBus.active[1]==tcuBus.idle[1]) {
            tcuBus.held=FALSE;ok=TRUE;goto done;
        }
        OP8_RPMH_CMD c[2];
        for (ULONG i=0;i<2;i++) {
            ULONG index=active?i:1-i;
            if (!OtherTcsIdle(tcuAddr[index])) {tcuBus.last=OP8_RSC_BUSY;goto done;}
            c[i]=(OP8_RPMH_CMD){tcuAddr[index],active?tcuBus.active[index]:tcuBus.idle[index]};
        }
        tcuBus.submits++;
        tcuBus.last=Op8RscSend(&activeRsc,c,2);
        if (activeRsc.Broken || tcuBus.last>=OP8_RSC_TIMEOUT) railReady=FALSE;
        if (!railReady || tcuBus.last!=OP8_RSC_OK) goto done;
        tcuBus.held=active;
    }
    ok=TRUE;
done:
    EndActive();
    return ok;
}
/* This query must never start an AMC
 * while the owner has the sleep slots armed. smLock precedes railLock. */
BOOLEAN Op8TcuBusHeld(VOID)
{
    if (!railEnabled || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    BOOLEAN held=railEnabled && railReady && fabricReady && tcuBus.known &&
        tcuBus.held && !activeRsc.Broken && activeRsc.Context!=NULL;
    KeReleaseMutex(&railLock,FALSE);
    return held;
}
BOOLEAN Op8TcuBusActivate(VOID) { return TcuSetActive(TRUE); }
BOOLEAN Op8TcuBusPark(VOID) { return TcuSetActive(FALSE); }
VOID Op8TcuBusReport(ULONG *out)
{
    RtlZeroMemory(out,12*sizeof(*out));
    if (!InterlockedCompareExchange(&railEnabled,1,1)) return;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    ULONG words[]={1,tcuBus.db,tcuBus.known,tcuBus.held,tcuBus.last,tcuBus.submits,
        tcuBus.peak[0],tcuBus.peak[1],tcuBus.active[0],tcuBus.active[1],tcuBus.low[0],tcuBus.low[1]};
    RtlCopyMemory(out,words,sizeof(words));
    KeReleaseMutex(&railLock,FALSE);
}

/* Caller holds smLock, then railLock.
 * A missing cache entry never grants a zero or a runtime transition.
 * If an AMC may still be running, neither path may submit a rollback. */
BOOLEAN Op8MmuBusUsable(ULONG role)
{
    if (!g_Op8Features.SmmuBcm || KeGetCurrentIrql()!=PASSIVE_LEVEL ||
        !InterlockedCompareExchange(&railEnabled,1,1)) return FALSE;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    BOOLEAN ok=railReady && fabricReady && !freeze && !activeRsc.Broken &&
        activeRsc.Context && activeRsc.AllowWrite && activeRsc.Tcs==8 && activeRsc.Commands==16 &&
        ((role==GateApps && tcuBus.known) ||
         (role==GateMmu1 && scan.ready && !scan.pending && (scan.present&0x93)==0x93));
    KeReleaseMutex(&railLock,FALSE);
    return ok;
}
BOOLEAN Op8MmuBusBroken(VOID)
{
    if (!InterlockedCompareExchange(&railEnabled,1,1)) return TRUE;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    BOOLEAN broken=!railReady || activeRsc.Broken || scan.pending;
    KeReleaseMutex(&railLock,FALSE);
    return broken;
}
VOID Op8MmuBusReport(ULONG *out)
{
    RtlZeroMemory(out,12*sizeof(*out));
    if (!InterlockedCompareExchange(&railEnabled,1,1)) return;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    ULONG row[]={scan.present,scan.consumers,scan.pending,scan.result,
        scan.base[7],scan.live[7],scan.live[0],scan.live[1],scan.live[4],
        tcuBus.held,tcuBus.idle[0],tcuBus.idle[1]};
    RtlCopyMemory(out,row,sizeof(row));
    KeReleaseMutex(&railLock,FALSE);
}
