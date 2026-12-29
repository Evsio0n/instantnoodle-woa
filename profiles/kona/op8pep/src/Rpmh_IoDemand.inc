/* SPDX-License-Identifier: MIT
 *  IN2010 DT usb0 (18935),
 * pcie0/2 (11326 and 11505), ufshc_mem (6307). Units in the
 * DTS vectors are kB/s. Same rounding and limits as ScanScale.
 * The PCIe and USB clients never supply BCM addresses or raw words.
 */
static BOOLEAN IoScale(ULONG i,ULONG kbps,BOOLEAN avg,ULONG *out)
{
    if (i>=UsAcv || !out) return FALSE;
    ULONG64 scale=(ULONG64)storagePath[i].unit*storagePath[i].bus;
    if (avg) scale*=storagePath[i].ports;
    if (!scale) return FALSE;
    ULONG64 v=(ULONG64)kbps*1000u*storagePath[i].width;
    v=v/scale+!!(v%scale);
    if (v>0x3fffu) return FALSE;
    *out=(ULONG)v;
    return TRUE;
}
static BOOLEAN IoMinimum(ULONG i,ULONG word,ULONG mask,ULONG *out)
{
    if (!out || i>=UsAcv || (mask&~IoAll)) return FALSE;
    ULONG avg=(word>>14)&0x3fffu,peak=word&0x3fffu;
    if (mask&IoDisk) avg=max(avg,ufsBus.floor[i]);
    if (mask&IoUsb) {
        avg+=ioBus.usbAb[i];
        peak=max(peak,ioBus.usbIb[i]);
    }
    if ((mask&IoRadio) && i<=UsLlcc) {
        avg+=ioBus.radioAb[(mask&IoRadio)==IoRadio][i];
        peak=max(peak,ioBus.radioIb[i]);
    }
    if (avg>0x3fffu || peak>0x3fffu) return FALSE;
    *out=(word&0x60000000u)|(avg<<14)|peak;
    if (avg || peak) *out|=0x20000000u;
    return TRUE;
}
static VOID IoAdopt(VOID)
{
    if (!g_Op8Features.RootSets || !g_Op8Features.UfsBranch ||
        !ufsBus.known || !scan.ready || !tcuBus.known) return;
    ioBus.admission=1;
    /* USB3 to EBI via SN7/SN0, SH0 and MC0. USB3 to IPA shares
     * SN7/SN0 with the bulk path and SN11/CN0 with APSS to USB3.
     * Both configuration requests are IB only. Unknown link speed
     * retains the larger active vector, never guessed from D0 time. */
    for (ULONG i=0;i<UsAcv;i++) {
        BOOLEAN bulk=i<=UsLlcc || i==UsSn0 || i==UsSn7;
        ULONG cfg=(i==UsApps || i==UsSn11 || i==UsCn0)?40000u:0;
        if (i==UsSn0 || i==UsSn7 || i==UsSn11 || i==UsCn0) cfg=max(cfg,2400u);
        if (!IoScale(i,bulk?1000000u:0u,TRUE,&ioBus.usbAb[i]) ||
            !IoScale(i,max(cfg,bulk?2500000u:0u),FALSE,&ioBus.usbIb[i])) return;
        if (i<=UsLlcc && (!IoScale(i,500,TRUE,&ioBus.radioAb[0][i]) ||
            !IoScale(i,1000,TRUE,&ioBus.radioAb[1][i]) ||
            !IoScale(i,800,FALSE,&ioBus.radioIb[i]))) return;
    }
    /* Do not start an optional USB vote that would later exclude
     * the system disk. Keep the firmware and legacy storage paths
     * if any of the seven ordinary fields lack room for concurrency. */
    ioBus.admission=2;
    for (ULONG i=0;i<UsAcv;i++) {
        ULONG before=i<=UsLlcc?scan.base[i]:
            i<UsSn11?ufsBus.base[i-UsApps]:tcuBus.active[i-UsSn11];
        ULONG combined;
        if (!IoMinimum(i,before,IoAll,&combined)) return;
    }
    ioBus.admission=3;
    ioBus.ready=TRUE;
}
/* Counterpart of the scanout update. The same calculation supplies
 * TCS0 active replay and the PDC-owned WAKE selection in TCS6. */
static BOOLEAN IoWords(ULONG mask,OP8_RPMH_CMD *cmd)
{
    if ((mask&~IoAll) || ((mask&~IoDisk) && !ioBus.ready) ||
        !ufsBus.known || !tcuBus.known || !scan.ready) return FALSE;
    for (ULONG i=0;i<UsRows;i++) {
        ULONG data=0;
        if (i==UsMc || i==UsLlcc || i==UsAcv) {
            ULONG index=i==UsAcv?4:i;
            ULONG64 ab=0,ib=0;
            /* TrafficSlots substitutes no existing display client. */
            MediaTotals(TrafficSlots,0,0,index,&ab,&ib);
            if (!SharedMediaWord(index,ab,ib,mask,&data)) return FALSE;
        } else {
            ULONG base=i<UsSn11?ufsBus.base[i-UsApps]:tcuBus.active[i-UsSn11];
            if (!IoMinimum(i,base,mask,&data)) return FALSE;
        }
        if (!TcuWord(data)) return FALSE;
        BOOLEAN last=i+1==UsRows || storagePath[i].vcd!=storagePath[i+1].vcd;
        cmd[i]=(OP8_RPMH_CMD){storagePath[i].addr,(data&~0x40000000u)|(last?0x40000000u:0u)};
    }
    return TRUE;
}
/* Radio clients retain the original SN12 handoff when no complete
 * shared path is available. The root profile replays both ports
 * together, then narrows the vote at the next confirmed D3 edge. */
static ULONG IoWakeMask(VOID)
{
    /* Use the same set as TCS6 while
     * recovering from a root wake. UFS and USB retain the old path
     * on profiles without the D3 completion observer. */
    return ioBus.physical | (ioBus.ready?ioBus.ever:0u) |
        (ioBus.ready && rfBus.submitted?IoRadio:0u);
}
static ULONG IoRootMask(VOID)
{
    return ioBus.ever | (ioBus.ready && rfBus.submitted?IoRadio:0u);
}
