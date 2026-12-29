/* SPDX-License-Identifier: MIT
 *  IN2010 ufshc_mem, DT MAX and MIN.
 * Bulk path 0x7b -> 0x200. Config path 1 -> 0x2f5. No inference of
 * negotiated gear from elapsed time, data volume or the display state.
 * D0 = DT's named MAX vector, not a measurement of the PHY. D3+F1
 * removes only the Windows contribution. All commands through DRV2.
 */
enum { UsMc,UsLlcc,UsApps,UsSn0,UsSn7,UsSn11,UsCn0,UsAcv,UsRows };
static const struct {
    const char *name;
    ULONG addr,unit,width,vcd,ports,bus;
} storagePath[UsRows]={
    {"MC0",0x50000,2700000,16,0,4,4},
    {"SH0",0x50004,4000000,64,1,4,16},
    {"SH4",0x50014,4000000,64,1,2,32},
    {"SN0",0x50028,530000,16,3,1,16},
    {"SN7",0x50044,530000,16,3,1,16},
    {"SN11",0x500a4,530000,16,3,1,16},
    {"CN0",0x50074,20000,4,5,1,4},
    {"ACV",0x5007c,1,0,11,0,0}
};
#include "Rpmh_IoDemand.inc"
static VOID StorageDb(const UCHAR *db,ULONG size)
{
    RtlZeroMemory(&ufsBus,sizeof(ufsBus));
    RtlZeroMemory(&ioBus,sizeof(ioBus));
    if (!g_Op8Features.ExitFence || !g_Op8Features.SmmuBcm ||
        !g_Op8Features.UfsPoFx || !g_Op8Features.DmaGuard) return;
    for (ULONG i=0;i<UsRows;i++) {
        OP8_RPMH_ENTRY e;
        if (!Op8CmdDbFind(db,size,storagePath[i].name,OP8_RPMH_BCM,&e) ||
            e.Addr!=storagePath[i].addr || e.AuxBytes!=8 || e.Aux[7] ||
            e.Aux[6]!=storagePath[i].vcd) return;
        ULONG unit;
        RtlCopyMemory(&unit,e.Aux,4);
        ULONG width=e.Aux[4]|((ULONG)e.Aux[5]<<8);
        if (unit!=storagePath[i].unit || width!=storagePath[i].width) return;
        if (i==UsAcv) continue;
        ULONG64 bps=(i==UsApps || i==UsSn11 || i==UsCn0)?307200000ULL:7643136000ULL;
        ULONG64 scale=(ULONG64)unit*storagePath[i].ports*storagePath[i].bus;
        if (!scale) return;
        ULONG64 avg=(bps*width+scale-1)/scale;
        if (!avg || avg>0x3fff) return;
        ufsBus.floor[i]=(ULONG)avg;
    }
    ufsBus.db=TRUE;
}
static VOID StorageFloor(WDFDEVICE d)
{
    if (!d || !ufsBus.db || !scan.ready || !tcuBus.known ||
        (scan.present&0x13u)!=0x13u) return;
    UCHAR buf[152]={0};
    ULONG got=0,count=0,rows[16];
    OP8_ARGS it;
    if (Op8AcpiEvaluate(d,'1VBU',buf,sizeof(buf),&got)!=STATUS_SUCCESS || got>sizeof(buf) ||
        Op8ArgsBegin(buf,got,&it,&count)!=STATUS_SUCCESS || count!=1) return;
    const ACPI_METHOD_ARGUMENT UNALIGNED *a=Op8ArgsNext(&it);
    if (!a || a->Type!=ACPI_METHOD_ARGUMENT_BUFFER || a->DataLength!=sizeof(rows) ||
        it.Cur!=it.End || it.End!=buf+got) return;
    RtlCopyMemory(rows,(const VOID *)a->Data,sizeof(rows));
    if (rows[0]!=1 || rows[1]!=OP8_RSC_DRV || rows[2]!=3 || rows[3]!=7) return;
    for (ULONG i=0;i<3;i++) {
        const ULONG *r=rows+4+4*i;
        if (r[0]!=storagePath[UsApps+i].addr || !TcuWord(r[1]) ||
            !TcuWord(r[2]) || !TcuWord(r[3])) return;
        ufsBus.base[i]=TcuUnion(TcuUnion(r[1],r[2],0),r[3],0);
    }
    ufsBus.known=TRUE;
    IoAdopt();
}
/* Called only under railLock with the callers' LPI admission held.
 * No nested BeginActive while the first waking client is rebuilding. */
static ULONG StorageTransaction(ULONG mask,BOOLEAN replay,BOOLEAN radio)
{
    if (!ufsBus.known || !scan.ready || scan.pending || !tcuBus.known ||
        (!replay && !tcuBus.held) || !fabricReady || freeze || !railReady ||
        activeRsc.Broken || !activeRsc.AllowWrite) return OP8_RSC_BAD_REQUEST;
    OP8_RPMH_CMD cmd[UsRows+1];
    if (!IoWords(mask,cmd)) return OP8_RSC_BAD_REQUEST;
    ULONG count=UsRows;
    /* Slot 6 is inserted after SN11.
     * Commit VCD 3 on SN12, with the same radio mask used for DDR. */
    if (radio) {
        if (!ioBus.ready || !rfBus.known) return OP8_RSC_BAD_REQUEST;
        cmd[UsAcv+1]=cmd[UsAcv];cmd[UsCn0+1]=cmd[UsCn0];
        cmd[UsSn11].Data&=~0x40000000u;
        cmd[UsCn0]=(OP8_RPMH_CMD){RadioSn12,RadioWord(mask&IoRadio)};
        count++;
    }
    /* ExitFence also checks the other seven TCSs before the write. */
    if (!RootRemoveLocked() || !StableController(&activeRsc,FALSE)) return OP8_RSC_BUSY;
    scan.pending=TRUE;
    ULONG rc=Op8RscStorage(&activeRsc,cmd,count);
    if (activeRsc.Broken || rc>=OP8_RSC_TIMEOUT) {
        scan.ready=FALSE;railReady=FALSE;
        return rc==OP8_RSC_OK?OP8_RSC_STUCK:rc;
    }
    scan.pending=FALSE;
    if (rc!=OP8_RSC_OK) return rc;
    scan.live[0]=cmd[UsMc].Data;scan.live[1]=cmd[UsLlcc].Data;
    scan.live[4]=cmd[count-1].Data;scan.submitted|=0x13;
    if (radio) {
        rfBus.live=cmd[UsCn0].Data;
        rfBus.submitted=TRUE;
    }
    if ((mask^ioBus.physical)&IoUsb) {
        if (mask&IoUsb) ioBus.usbRaises++;
        else ioBus.usbDrops++;
    }
    for (ULONG i=0;i<UsRows;i++)
        ioBus.submitted[i]=cmd[i+(radio && i>=UsCn0)].Data;
    ioBus.physical=mask;ioBus.ever|=mask;
    ufsBus.submitted=TRUE;ufsBus.live=!!(mask&IoDisk);
    if (replay) ufsBus.wakes++;
    else ufsBus.changes++;
    return OP8_RSC_OK;
}
BOOLEAN Op8StorageBandwidth(BOOLEAN on)
{
    if (!g_Op8Features.ExitFence) return TRUE;
    if (!railEnabled || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    /* Reconcile runs more than once
     * per D3. An unchanged vote must not disarm the root sleep set. */
    if (!on) {
        KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
        BOOLEAN parked=!ufsBus.live && !scan.pending && !activeRsc.Broken;
        KeReleaseMutex(&railLock,FALSE);
        if (parked) return TRUE;
    }
    if (!BeginActive()) return FALSE;
    BOOLEAN ok=TRUE;
    /* Unknown firmware rows leave the original handoff unchanged.
     * After a successful take, however, every subsequent edge is owned. */
    if (ufsBus.known && ufsBus.live!=on) {
        ufsBus.requests++;
        ULONG next=(ioBus.physical&~IoDisk)|(on?IoDisk:0u);
        ufsBus.last=StorageTransaction(next,FALSE,FALSE);
        ok=ufsBus.last==OP8_RSC_OK;
        if (!ok) {
            ufsBus.denied++;
            if (!ufsBus.submitted && !activeRsc.Broken && !scan.pending && railReady) {
                ufsBus.known=FALSE;ioBus.ready=FALSE;
                ok=TRUE;
            }
        }
    }
    EndActive();
    return ok;
}
VOID Op8StorageBusReport(ULONG *out)
{
    RtlZeroMemory(out,17*sizeof(*out));
    if (!railEnabled || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    ULONG row[]={1,ufsBus.db,ufsBus.known,ufsBus.live,ufsBus.submitted,ufsBus.last,
        ufsBus.requests,ufsBus.changes,ufsBus.wakes,ufsBus.denied};
    RtlCopyMemory(out,row,sizeof(row));
    RtlCopyMemory(out+RTL_NUMBER_OF(row),ufsBus.floor,sizeof(ufsBus.floor));
    KeReleaseMutex(&railLock,FALSE);
}

/* Only a committed active row qualifies.
 * An unknown table leaves storage operational but forbids clock loans. */
BOOLEAN Op8UfsBandwidthHeld(VOID)
{
    if (!g_Op8Features.UfsBranch || !railEnabled || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    BOOLEAN held=railReady && fabricReady && !freeze && !activeRsc.Broken &&
        activeRsc.AllowWrite && scan.ready && !scan.pending && tcuBus.known &&
        tcuBus.held && ufsBus.known && ufsBus.live && ufsBus.submitted;
    KeReleaseMutex(&railLock,FALSE);
    return held;
}

/* The URS parent must have entered
 * runtime D3 and its power IRP must have completed. The USB role or
 * cable cannot be inferred from VBUS. Never access DWC3 while off. */
BOOLEAN Op8UsbBandwidth(BOOLEAN on)
{
    if (!g_Op8Features.UfsBranch) return TRUE;
    if (!railEnabled || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    if (!on) {
        KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
        BOOLEAN low=!(ioBus.physical&IoUsb) && !activeRsc.Broken && !scan.pending;
        KeReleaseMutex(&railLock,FALSE);
        if (low) return TRUE;
    }
    if (!BeginActive()) return FALSE;
    BOOLEAN ok=TRUE;
    if (ioBus.ready && !!(ioBus.physical&IoUsb)!=on) {
        ULONG mask=(ioBus.physical&~IoUsb)|(on?IoUsb:0u);
        ioBus.last=StorageTransaction(mask,FALSE,FALSE);
        ok=ioBus.last==OP8_RSC_OK;
        if (!ok) ioBus.missed++;
    }
    EndActive();
    return ok;
}
VOID Op8IoBusReport(ULONG *out)
{
    RtlZeroMemory(out,18*sizeof(*out));
    if (!railEnabled || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    KeWaitForSingleObject(&railLock,Executive,KernelMode,FALSE,NULL);
    ULONG r[]={1,ioBus.admission,ioBus.ready,ioBus.physical,ioBus.ever,
               ioBus.usbRaises,ioBus.usbDrops,ioBus.missed,ioBus.last,IoRootMask()};
    RtlCopyMemory(out,r,sizeof(r));
    RtlCopyMemory(out+RTL_NUMBER_OF(r),ioBus.submitted,sizeof(ioBus.submitted));
    KeReleaseMutex(&railLock,FALSE);
}
