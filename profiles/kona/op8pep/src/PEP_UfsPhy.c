/* SPDX-License-Identifier: MIT
 *  SM8250 QMP v4 retained
 * analog power only. Never collapse host GDSC, reset the link or rekey ICE.
 * Storage owner holds IO freeze across both calls and performs link resume.
 */
#include "op8pep.h"
#include "Op8Handoff.h"
enum { PcsStart=0, PcsPower=1, PcsReset=2, PcsReady=0x180/4 };
enum { Powered, RestoreNeeded, Asleep };
static ULONG phase;
static ULONG64 epoch;
static PDEVICE_OBJECT holder;
BOOLEAN Op8PhyAsleep(VOID) { return phase==Asleep; }
BOOLEAN Op8PhyBusy(VOID) { return phase!=Powered; }
static BOOLEAN Bit(volatile ULONG *p,ULONG expected)
{
    ULONG v=READ_REGISTER_ULONG(p);
    return v!=MAXULONG && (v&1u)==expected;
}
static BOOLEAN Power(volatile ULONG *pcs,ULONG on)
{
    ULONG old=READ_REGISTER_ULONG(pcs+PcsPower);
    if (old==MAXULONG) return FALSE;
    WRITE_REGISTER_ULONG(pcs+PcsPower,(old&~1u)|on);
    KeMemoryBarrier();
    return Bit(pcs+PcsPower,on);
}
static NTSTATUS Restore(volatile ULONG *pcs)
{
    phase=RestoreNeeded;
    if (!Power(pcs,1) || !Bit(pcs+PcsReset,0)) return STATUS_DEVICE_HARDWARE_ERROR;
    ULONG start=READ_REGISTER_ULONG(pcs+PcsStart);
    if (start==MAXULONG) return STATUS_DEVICE_HARDWARE_ERROR;
    WRITE_REGISTER_ULONG(pcs+PcsStart,start|1u);
    KeMemoryBarrier();
    if (!Bit(pcs+PcsStart,1)) return STATUS_DEVICE_HARDWARE_ERROR;
    LARGE_INTEGER pause;
    pause.QuadPart=-2000;
    ULONG64 end=KeQueryInterruptTime()+100000ULL;
    do {
        if (Bit(pcs+PcsReady,1)) {
            phase=Powered;holder=NULL;epoch=0;
            return STATUS_SUCCESS;
        }
        KeDelayExecutionThread(KernelMode,FALSE,&pause);
    } while (KeQueryInterruptTime()<end);
    return STATUS_IO_TIMEOUT;
}
NTSTATUS Op8PhySwitch(const OP8_STORAGE_WINDOW *w,BOOLEAN down)
{
    const OP8_NATIVE_REQUEST *h=&w->host,*p=&w->pcs;
    ULONG need=KnExclusive|KnParentPinned|KnBusLive|KnStorageFrozen|KnBootDiskResume;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !h->owner || h->owner!=p->owner ||
        h->generation!=p->generation || !p->generation || p->physical!=0x01d87c00 ||
        (p->flags&need)!=need || !Op8PrivateRange(p,0x184)) return STATUS_ACCESS_DENIED;
    if (!down) {
        if (!phase || holder!=p->owner || epoch!=p->generation) return STATUS_INVALID_DEVICE_STATE;
        return Restore(p->base);
    }
    need|=KnDrained|KnLegacyQueue;
    if (phase || (h->flags&need)!=need || (w->protections&HoRequired)!=HoRequired ||
        h->physical!=0x01d84000 || !Op8PrivateRange(h,0x84)) return STATUS_DEVICE_BUSY;
    volatile ULONG *host=h->base,*pcs=p->base;
    /* HCE enabled, both legacy lists stopped and empty. Doorbells alone
     * never establish Hibern8 or exclude concurrent Storport requests. */
    if (READ_REGISTER_ULONG(host+13)!=1 || READ_REGISTER_ULONG(host+22) ||
        READ_REGISTER_ULONG(host+30) || !Bit(host+24,0) || !Bit(host+32,0) ||
        !Bit(pcs+PcsStart,1) || !Bit(pcs+PcsPower,1) ||
        !Bit(pcs+PcsReset,0) || !Bit(pcs+PcsReady,1) ||
        KeQueryInterruptTime()>=h->expires || KeQueryInterruptTime()>=p->expires)
        return STATUS_DEVICE_BUSY;
    holder=p->owner;epoch=p->generation;phase=RestoreNeeded;
    if (Power(pcs,0)) {
        for (ULONG n=0;n<500;n++) {
            if (Bit(pcs+PcsReady,0)) { phase=Asleep;return STATUS_SUCCESS; }
            KeStallExecutionProcessor(1);
        }
    }
    NTSTATUS restore=Restore(pcs);
    return restore==STATUS_SUCCESS?STATUS_TRANSACTION_ABORTED:restore;
}
