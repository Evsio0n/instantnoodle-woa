/* SPDX-License-Identifier: MIT
 *  Board rundown has one UFS0 component, two
 * idle states and no performance sets. storufs is the only UIC and AHIT
 * writer on this route. A post-driver F1 indication is a necessary event,
 * not a claim that Hibern8 succeeded, or that DMA is frozen. The platform
 * owner independently supplies those conditions. The TCU stays pinned.
 */
#include "op8pep.h"
#include "Op8Fabric.h"
#include "Op8Island.h"
#include "Op8UfsDpm.h"
static KSPIN_LOCK storageLock;
static struct {
    ULONG generation,sequence,entries,wakes,grants,rejects,aborts;
    ULONG64 hold;
    BOOLEAN prepared,registered,started,idle,d3,entering,revoked;
    volatile LONG dump;
} disk;
VOID Op8UfsDpmInit(VOID) { KeInitializeSpinLock(&storageLock); }
static BOOLEAN UfsId(PCUNICODE_STRING id)
{
    UNICODE_STRING name,instance;
    RtlInitUnicodeString(&name,L"\\_SB.UFS0");
    RtlInitUnicodeString(&instance,L"ACPI\\QCOM24A5\\0");
    return id && id->Buffer && id->Length<=id->MaximumLength && !(id->Length&1) &&
        (RtlEqualUnicodeString(id,&name,TRUE) || RtlEqualUnicodeString(id,&instance,TRUE));
}
static BOOLEAN Enabled(VOID)
{
    /* Native storage can share a
     * clock-only interval with the lower D3 guard and the independent
     * platform fence. Never let this configuration lend out the GDS. */
    return g_Op8Features.UfsPoFx && (!g_Op8Features.TcuRetention ||
           (g_Op8Features.TcuRetention==1 && g_Op8Features.DmaGuard && g_Op8Features.SleepTcs)) &&
           !g_Op8Features.DirectAhit && g_Op8Features.AcceptDevices;
}
static PEPHANDLE Handle(VOID)
{
    return (PEPHANDLE)(ULONG_PTR)(((ULONG64)disk.generation<<8)|0xd5u);
}
static VOID Revoke(VOID)
{
    if (disk.hold && !disk.revoked) {
        disk.aborts++;disk.revoked=TRUE;
        Op8QueueReconcile();
    }
    disk.sequence++;
}
static VOID Invalidate(VOID)
{
    Revoke();
    disk.prepared=disk.registered=disk.started=FALSE;
    disk.idle=disk.d3=disk.entering=FALSE;
}
static BOOLEAN Busy(VOID)
{
    return !Enabled() || !disk.registered || !disk.started || !disk.idle || !disk.d3 ||
           disk.entering || disk.dump || disk.revoked;
}
BOOLEAN Op8UfsIdleReady(VOID)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    KIRQL irql;
    KeAcquireSpinLock(&storageLock,&irql);
    BOOLEAN ready=!Busy() && !disk.hold;
    KeReleaseSpinLock(&storageLock,irql);
    return ready;
}
BOOLEAN Op8UfsNativeHold(ULONG64 gen,BOOLEAN take)
{
    if (!gen || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    KIRQL irql;
    KeAcquireSpinLock(&storageLock,&irql);
    BOOLEAN ok=FALSE;
    if (take) {
        if (!disk.hold && !Busy()) {disk.hold=gen;disk.grants++;ok=TRUE;}
        else disk.rejects++;
    } else if (disk.hold==gen) {
        disk.hold=0;disk.revoked=FALSE;ok=TRUE;
    }
    KeReleaseSpinLock(&storageLock,irql);
    return ok;
}
BOOLEAN Op8UfsNativeHeld(ULONG64 gen)
{
    if (!gen || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    KIRQL irql;
    KeAcquireSpinLock(&storageLock,&irql);
    BOOLEAN ok=disk.hold==gen && !Busy();
    KeReleaseSpinLock(&storageLock,irql);
    return ok;
}
static BOOLEAN Lifecycle(ULONG n,PVOID data,BOOLEAN *handled)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !Enabled()) return FALSE;
    PCUNICODE_STRING id=n==PEP_DPM_PREPARE_DEVICE?((PPEP_PREPARE_DEVICE)data)->DeviceId:
        n==PEP_DPM_REGISTER_DEVICE?((PPEP_REGISTER_DEVICE_V2)data)->DeviceId:
        ((PPEP_ABANDON_DEVICE)data)->DeviceId;
    if (!UfsId(id)) return FALSE;
    KIRQL irql;
    KeAcquireSpinLock(&storageLock,&irql);
    if (n==PEP_DPM_ABANDON_DEVICE) {
        ((PPEP_ABANDON_DEVICE)data)->DeviceAccepted=disk.prepared && !disk.registered;
        if (!disk.registered) Invalidate();
    } else if (n==PEP_DPM_PREPARE_DEVICE) {
        BOOLEAN accept=!disk.hold && !disk.registered && !disk.dump &&
            disk.generation!=MAXULONG;
        ((PPEP_PREPARE_DEVICE)data)->DeviceAccepted=accept;
        if (accept) {Invalidate();disk.prepared=TRUE;}
    } else {
        PPEP_REGISTER_DEVICE_V2 r=data;
        r->DeviceAccepted=PepDeviceNotAccepted;r->DeviceHandle=NULL;
        if (disk.prepared && !disk.hold && !disk.registered && !disk.dump &&
            disk.generation!=MAXULONG && r->KernelHandle && r->Register &&
            r->Register->ComponentCount==1 && r->Register->Components[0] &&
            r->Register->Components[0]->IdleStateCount==2 && r->Register->Components[0]->IdleStates) {
            disk.generation++;disk.registered=TRUE;disk.prepared=FALSE;
            r->DeviceAccepted=PepDeviceAccepted;r->DeviceHandle=Handle();
        } else disk.rejects++;
    }
    KeReleaseSpinLock(&storageLock,irql);
    *handled=TRUE;return TRUE;
}
BOOLEAN Op8UfsDpm(ULONG n,PVOID data,BOOLEAN *result)
{
    if (!data || !result) return FALSE;
    if (n==PEP_DPM_PREPARE_DEVICE || n==PEP_DPM_REGISTER_DEVICE || n==PEP_DPM_ABANDON_DEVICE)
        return Lifecycle(n,data,result);
    if (!g_Op8Features.UfsPoFx) return FALSE;
    PEPHANDLE h;
    switch (n) {
    case PEP_DPM_REGISTER_CRASHDUMP_DEVICE:
        h=((PPEP_REGISTER_CRASHDUMP_DEVICE)data)->DeviceHandle;
        if (((ULONG_PTR)h&255)!=0xd5) return FALSE;
        /* No false PowerOn promise at HIGH_LEVEL. The inbox paths keep
         * their dump duties, and suspend reservations are vetoed. */
        InterlockedExchange(&disk.dump,1);
        Op8TcuEarlyDemand();
        Op8UfsDumpReclaim();
        Op8StorageChanged();
        *result=FALSE;return TRUE;
    case PEP_DPM_UNREGISTER_DEVICE:
    case PEP_DPM_DEVICE_STARTED:
    case PEP_DPM_NOTIFY_COMPONENT_IDLE_STATE:
    case PEP_DPM_DEVICE_POWER_STATE:
    case PEP_DPM_DEVICE_IDLE_CONSTRAINTS:
    case PEP_DPM_COMPONENT_IDLE_CONSTRAINTS:
    case PEP_DPM_QUERY_COMPONENT_PERF_CAPABILTIES:
        h=*(PEPHANDLE *)data;break;
    default:return FALSE;
    }
    if (((ULONG_PTR)h&255)!=0xd5 || KeGetCurrentIrql()>DISPATCH_LEVEL) return FALSE;
    KIRQL irql;
    KeAcquireSpinLock(&storageLock,&irql);
    *result=FALSE;
    BOOLEAN prior=!Busy();
    if (!disk.registered || h!=Handle()) goto done;
    switch(n) {
    case PEP_DPM_UNREGISTER_DEVICE:Invalidate();break;
    case PEP_DPM_DEVICE_STARTED:disk.started=TRUE;break;
    case PEP_DPM_NOTIFY_COMPONENT_IDLE_STATE: {
        PPEP_NOTIFY_COMPONENT_IDLE_STATE p=data;
        if (p->Component || p->IdleState>1 || p->DriverNotified>1) {Revoke();disk.idle=FALSE;goto done;}
        if (!p->IdleState || !p->DriverNotified) {
            if (!p->IdleState && disk.idle) disk.wakes++;
            disk.idle=FALSE;Revoke();
        } else {
            disk.idle=TRUE;disk.entries++;disk.sequence++;
        }
        /* The miniport performs UIC 0x17/0x18. The PEP has no F-state
         * writes to defer in retained mode. */
        p->Completed=TRUE;
        break;
    }
    case PEP_DPM_DEVICE_POWER_STATE: {
        PPEP_DEVICE_POWER_STATE p=data;
        BOOLEAN d3=p->PowerState==PowerDeviceD3 && !p->SystemTransition;
        if (d3 && p->Complete && disk.entering) {
            disk.d3=TRUE;disk.entering=FALSE;disk.sequence++;
        } else {
            disk.entering=d3 && !p->Complete;disk.d3=FALSE;Revoke();
        }
        break;
    }
    case PEP_DPM_DEVICE_IDLE_CONSTRAINTS: {
        PPEP_DEVICE_PLATFORM_CONSTRAINTS p=data;
        if (p->PlatformStateCount && !p->MinimumDStates) goto done;
        for (ULONG i=0;i<p->PlatformStateCount;i++) p->MinimumDStates[i]=PowerDeviceD3;
        break;
    }
    case PEP_DPM_COMPONENT_IDLE_CONSTRAINTS: {
        PPEP_COMPONENT_PLATFORM_CONSTRAINTS p=data;
        if (p->Component || (p->PlatformStateCount && !p->MinimumFStates)) goto done;
        for (ULONG i=0;i<p->PlatformStateCount;i++) p->MinimumFStates[i]=1;
        break;
    }
    case PEP_DPM_QUERY_COMPONENT_PERF_CAPABILTIES: {
        PPEP_QUERY_COMPONENT_PERF_CAPABILITIES p=data;
        if (p->Component) goto done;
        p->SetCount=0;break;
    }
    default:goto done;
    }
    *result=TRUE;
done: ;
    BOOLEAN update=prior!=!Busy();
    KeReleaseSpinLock(&storageLock,irql);
    if (update) {
        /* The first revoked F1 or D3
         * invalidates a queued TCU loan before the passive callback. */
        if (prior) Op8TcuEarlyDemand();
        Op8StorageChanged();
    }
    return TRUE;
}
VOID Op8UfsDpmReport(ULONG *words)
{
    KIRQL irql;
    KeAcquireSpinLock(&storageLock,&irql);
    ULONG row[OP8_UFS_DPM_WORDS]={1,Enabled(),disk.prepared,disk.registered,disk.started,disk.generation,
        disk.sequence,disk.idle,disk.d3,(ULONG)disk.dump,disk.entries,disk.wakes,disk.grants,
        disk.rejects,disk.aborts,!!disk.hold};
    RtlCopyMemory(words,row,sizeof(row));
    KeReleaseSpinLock(&storageLock,irql);
}

/* Two D3 periods separated by even a
 * short wake must never share a clock transition. */
ULONG64 Op8UfsIdleEpoch(VOID)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return 0;
    KIRQL irql;
    KeAcquireSpinLock(&storageLock,&irql);
    ULONG64 epoch=Busy() || disk.hold ? 0:(((ULONG64)disk.generation<<32)|disk.sequence);
    KeReleaseSpinLock(&storageLock,irql);
    return epoch;
}
