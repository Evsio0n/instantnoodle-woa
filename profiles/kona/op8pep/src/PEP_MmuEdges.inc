/* SPDX-License-Identifier: MIT
 *  Lower-stack D3 completion for GPU0,
 * MMU0 and MMU1 on the matched power profile. The passive D0Exit
 * callback precedes the bus driver. Never retire on that callback
 * alone. No new MMIO or IRP completion in the notification.
 */
#include "Op8PcieEdge.h"
enum { MpApps=1u<<GateApps,MpAll=MpApps|GateBoth };
static struct {
    KSPIN_LOCK lock;
    ULONG64 ticket[3],seq[3],pending[3];
    volatile LONG complete;
    ULONG left,done,begun,confirmed,revoked,ignored,late,triggered;
} mp;
static BOOLEAN MpEnabled(VOID)
{
    return g_Op8Features.ExitFence || g_Op8Features.TcuRetention;
}
/* PRE_EXECUTE can run above
 * DISPATCH. Only this nonpaged snapshot is usable there. */
BOOLEAN Op8MmuEdgesDone(VOID)
{
    return !MpEnabled() || InterlockedCompareExchange(&mp.complete,0,0)==MpAll;
}
static VOID MpResetLocked(ULONG role)
{
    InterlockedExchange(&mp.complete,0);
    mp.left&=~(1u<<role);mp.done&=~(1u<<role);mp.pending[role]=0;
}
/* Only the gate owner changes bindings, under smLock. */
static VOID MpAttach(ULONG role,ULONG64 id)
{
    KIRQL old;
    KeAcquireSpinLock(&mp.lock,&old);
    MpResetLocked(role);
    mp.seq[role]=0;mp.ticket[role]=id;
    KeReleaseSpinLock(&mp.lock,old);
}
static VOID MpEdge(PVOID context,ULONG role,ULONG64 key,ULONG event,ULONG64 seq)
{
    if (KeGetCurrentIrql()!=DISPATCH_LEVEL || role>GateMmu1 || !key) return;
    ULONG bit=1u<<role;
    KeAcquireSpinLockAtDpcLevel(&mp.lock);
    if (!context || context!=g_Op8PublishedDevice || mp.ticket[role]!=key) {
        mp.ignored++;KeReleaseSpinLockFromDpcLevel(&mp.lock);return;
    }
    BOOLEAN completed=event==PcEndD3 && seq && mp.pending[role]==seq && (mp.left&bit);
    if (completed) {
        mp.pending[role]=0;mp.done|=bit;mp.confirmed++;
        if ((mp.done&mp.left)==MpAll) InterlockedExchange(&mp.complete,MpAll);
    } else {
        MpResetLocked(role);
        if (event==PcBeginD3 && seq>mp.seq[role]) {
            mp.seq[role]=mp.pending[role]=seq;mp.begun++;
        } else {
            mp.revoked++;
            if (event!=PcCancel && event!=PcDemand) mp.ignored++;
        }
    }
    KeReleaseSpinLockFromDpcLevel(&mp.lock);
    if (!completed) Op8LpiResumeBoundary();
    Op8StorageChanged();
}
/* No lower-stack credit may cross a binding or transfer from a
 * prior exit. Return TRUE on an uninstrumented legacy profile. */
static BOOLEAN MpLeft(ULONG role,ULONG64 key,BOOLEAN retired)
{
    if (!MpEnabled()) return retired;
    KIRQL old;
    KeAcquireSpinLock(&mp.lock,&old);
    BOOLEAN ok=retired && mp.ticket[role]==key && mp.pending[role];
    if (ok) mp.left|=1u<<role;
    else {
        if (retired) mp.late++;
        MpResetLocked(role);
    }
    KeReleaseSpinLock(&mp.lock,old);
    return ok;
}
static BOOLEAN MpLocked(ULONG bits,BOOLEAN complete)
{
    if ((mp.left&bits)!=bits || (complete && (mp.done&bits)!=bits)) return FALSE;
    for (ULONG i=0;i<3;i++) if (bits&(1u<<i)) {
        if (!mp.ticket[i] || mp.ticket[i]!=sm.ticket[i] ||
            (complete && mp.pending[i])) return FALSE;
    }
    return TRUE;
}
static BOOLEAN MpCheck(ULONG bits,BOOLEAN complete)
{
    if (!MpEnabled()) return TRUE;
    KIRQL old;
    KeAcquireSpinLock(&mp.lock,&old);
    BOOLEAN ok=MpLocked(bits,complete);
    KeReleaseSpinLock(&mp.lock,old);
    return ok;
}
/* Close the check/write race against a new pre-forward D0. The
 * spin lock covers exactly the final GCC re-read and store. RSC
 * admission, polling, barriers and recovery stay outside the lock. */
static BOOLEAN MpReleaseWord(ULONG index,ULONG expected,ULONG value)
{
    ULONG required=(index==MgClock || index==MgGpuDomain)?GateBoth:MpAll;
    if (required==MpAll && index!=MgTcu && index!=MgTcuDomain) return FALSE;
    KIRQL old;
    KeAcquireSpinLock(&mp.lock,&old);
    BOOLEAN ok=MpLocked(required,TRUE) && Sample(index)==expected;
    if (ok) {
        mp.triggered++;
        WRITE_REGISTER_ULONG((volatile ULONG *)sm.map[index],value);
        KeMemoryBarrier();
    }
    KeReleaseSpinLock(&mp.lock,old);
    return ok;
}
static NTSTATUS MpPublish(WDFDEVICE d,const INTERFACE *header)
{
    if (!MpEnabled()) return STATUS_SUCCESS;
    OP8_PCIE_EDGE v={0};
    v.header=*header;v.header.Size=sizeof(v);v.edge=MpEdge;
    WDF_QUERY_INTERFACE_CONFIG cfg;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&cfg,&v.header,&Op8MmuEdgeGuid,NULL);
    return WdfDeviceAddQueryInterface(d,&cfg);
}
VOID Op8MmuEdgeReport(ULONG *out)
{
    KIRQL old;
    KeAcquireSpinLock(&mp.lock,&old);
    ULONG bound=0,pending=0;
    for (ULONG i=0;i<3;i++) {
        if (mp.ticket[i]) bound|=1u<<i;
        if (mp.pending[i]) pending|=1u<<i;
    }
    ULONG r[12]={1,MpEnabled(),bound,pending,mp.left,mp.done,mp.begun,mp.confirmed,
                 mp.revoked,mp.ignored,mp.late,mp.triggered};
    RtlCopyMemory(out,r,sizeof(r));
    KeReleaseSpinLock(&mp.lock,old);
}
