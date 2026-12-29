/* SPDX-License-Identifier: MIT
 *  Consume a PnP reference only.
 * The lower device must serialize its TCS with other providers. UFS and
 * QCDX remain the owners of their own DMA paths.
 */
#include "op8pep.h"
#include "Op8PlatformV1.h"
#include "Op8Fabric.h"
#include "Op8UfsDpm.h"
#include "Op8Handoff.h"
static OP8_PLATFORM_V1 hw;
static volatile LONG attached;
static NTSTATUS queryStatus=STATUS_DEVICE_NOT_READY;
static KMUTEX transition;
static ULONG flags,steps;
static BOOLEAN failed,subscribed,nativeIdle;
enum { Wake=1, Saved=2, Routed=4, Retained=8, Votes=16, Storage=32, Epss=64, Tcu=128, Masters=256, HostDsp=512 };
#include "PEP_DspPark.inc"
#include "PEP_DspIdle.inc"
static BOOLEAN NoReset(ULONG64 gen) { UNREFERENCED_PARAMETER(gen);return FALSE; }

VOID Op8PlatformStart(WDFDEVICE device)
{
    OP8_PLATFORM_V1 v={0};
    KeInitializeMutex(&transition,0);
    /* Retained idle is independent of the
     * absent full-rail provider. It has no power-off rights. */
    if (g_Op8Features.DspIdle) {
        queryStatus=STATUS_NOT_SUPPORTED;
        DspEnable(device);
        return;
    }
    /* Opt-in only. No installed producer
     * currently provides this interface. Never use speculative system addresses. */
    queryStatus=STATUS_NOT_SUPPORTED;
    WDFKEY config;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(g_Driver,KEY_READ,WDF_NO_OBJECT_ATTRIBUTES,&config))) return;
    DECLARE_CONST_UNICODE_STRING(name,L"KonaProviderV1");
    ULONG enabled=0;
    NTSTATUS status=WdfRegistryQueryULong(config,&name,&enabled);
    WdfRegistryClose(config);
    /* The native GPU path already owns MMU1.
     * A sleep-only subscription must not claim a second island provider. */
    nativeIdle=g_Op8Features.SleepTcs && Op8MmuBound();
    if (!nativeIdle && (status!=STATUS_SUCCESS || enabled!=1)) return;
    queryStatus=WdfFdoQueryForInterface(device,&Op8PlatformV1Guid,&v.iface,
        (USHORT)sizeof(v),1,NULL);
    if (queryStatus!=STATUS_SUCCESS) return;
    if (v.iface.Size!=sizeof(v) || v.iface.Version!=1 || !v.iface.InterfaceReference ||
        !v.iface.InterfaceDereference || v.iface.Context!=v.port.device ||
        (nativeIdle ? (!v.port.device || !v.port.generation || !v.port.ready ||
           !v.subscribe || !v.unsubscribe || !v.readyForIdle || !v.armWake ||
           !v.routeWake || !v.setRetention || !v.saveContext || !v.restoreContext) :
           !Op8KonaAttach(&v.port))) {
        if (v.iface.InterfaceDereference) v.iface.InterfaceDereference(v.iface.Context);
        queryStatus=STATUS_DEVICE_CONFIGURATION_ERROR;
        return;
    }
    hw=v;
    if (nativeIdle && g_Op8Features.DmaGuard) DspChannels(TRUE);
    InterlockedExchange(&attached,1);
    if (hw.subscribe && hw.unsubscribe)
        subscribed=hw.subscribe(hw.port.device,Op8PlatformIdle,nativeIdle?NoReset:Op8KonaRecover);
}

static NTSTATUS ResumeBody(VOID);
static PKTHREAD resumeThread;
static NTSTATUS Resume(VOID)
{
    /* A platform callback must not recursively
     * authorize a D0 while context recovery is still in flight. */
    if (resumeThread) return STATUS_DEVICE_BUSY;
    resumeThread=KeGetCurrentThread();
    NTSTATUS result=ResumeBody();
    resumeThread=NULL;
    return result;
}
static NTSTATUS ResumeBody(VOID)
{
    PVOID dev=hw.port.device;
    ULONG64 gen=hw.port.generation;
    if (peers.quarantine) goto fault;
    if (steps&Retained) {
        if (!hw.setRetention(dev,gen,FALSE)) goto fault;
        steps&=~Retained;
    }
    if (steps&Votes) {
        ULONG granted=0;
        if (!hw.readyForIdle(dev,gen,&granted) ||
            (granted&(RscOwner|Drv2Slot2|Drv2Slot5|PdcFenced|ActiveWritersStopped))!=
            (RscOwner|Drv2Slot2|Drv2Slot5|PdcFenced|ActiveWritersStopped) ||
            Op8FabricRetention(gen,FALSE)!=STATUS_SUCCESS) goto fault;
        steps&=~Votes;
    }
    /* Return the TCU clock before the
     * owner can restore translation context or release the DMA fence. */
    if (steps&Tcu) {
        if (!Op8TcuResume(gen)) goto fault;
        steps&=~Tcu;
    }
    if (steps&Saved) {
        if (!hw.restoreContext(dev,gen) || !hw.port.ready(dev)) goto fault;
        steps&=~Saved;
    }
    /* Verify after context restoration
     * and before the first fence release, including cancelled entries. */
    if ((steps&Masters) && !Op8RoutesRestored(gen)) goto fault;
    if (steps&Routed) {
        if (!hw.routeWake(dev,gen,FALSE)) goto fault;
        steps&=~Routed;
    }
    if (steps&Wake) {
        if (!hw.armWake(dev,gen,FALSE)) goto fault;
        steps&=~Wake;
    }
    if (steps&Storage) {
        if (!Op8IdleHold(gen,FALSE)) goto fault;
        steps&=~Storage;
    }
    /* Resume the host only after the
     * TCU context and storage resume path are usable. */
    if (steps&HostDsp) {
        if (!Op8Q6ReleaseReady() || !ReleasePeers()) goto fault;
        steps&=~HostDsp;
    }
    if (steps&Masters) {
        if (!Op8DmaWindow(gen,FALSE)) goto fault;
        steps&=~Masters;
    }
    /* Do not leave storage blocked solely
     * because the EPSS LUT changed across standby. Keep CPU writes parked. */
    if (steps&Epss) {
        if (!Op8EmbeddedRetention(FALSE)) goto fault;
        steps&=~Epss;
    }
    return STATUS_SUCCESS;
fault:
    if (steps&HostDsp) IsolateHeld();
    failed=TRUE;
    return STATUS_DEVICE_HARDWARE_ERROR;
}

/* Entry point for a passive system-idle coordinator AFTER storage quiesce.
 * A screen-off event alone never calls it. Callbacks returning FALSE must
 * either have no effect, or mark the provider failed and retain the floor. */
NTSTATUS Op8PlatformIdle(BOOLEAN enter,ULONG64 generation)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !attached) return STATUS_DEVICE_NOT_READY;
    KeWaitForSingleObject(&transition,Executive,KernelMode,FALSE,NULL);
    NTSTATUS st=STATUS_DEVICE_NOT_READY;
    ULONG64 g=hw.port.generation;
    PVOID d=hw.port.device;
    if (!attached || generation!=g || !hw.readyForIdle || !hw.armWake ||
        !hw.saveContext || !hw.restoreContext || !hw.setRetention || !hw.routeWake) goto done;
    if (!enter) {
        if (!steps) goto done;
        st=Resume();
        if (!nativeIdle && !Op8IslandResetDone(g,NT_SUCCESS(st))) st=STATUS_DEVICE_HARDWARE_ERROR;
        goto done;
    }
    flags=0;
    /* The foreground listener and audio
     * commands must be allowed to finish before the remote owner can
     * confirm quiescence. Defer only that bit, never a hardware grant. */
    BOOLEAN draining=nativeIdle && (g_Op8Features.TcuRetention || g_Op8Features.DmaGuard);
    ULONG preliminary=draining?(IdleRequirements&~DspQuiescent):IdleRequirements;
    if (failed || steps || !Op8DisplayDark() || !hw.readyForIdle(d,g,&flags) ||
        (flags&preliminary)!=preliminary) goto done;
    OP8_ISLAND_STATUS snapshot={0};
    if (nativeIdle) {
        /* Freeze clients before reserving
         * storage. A D0Entry invalidates this transaction immediately. */
        if (g_Op8Features.TcuRetention || g_Op8Features.DmaGuard) {
            if (!Op8DmaWindow(g,TRUE)) goto done;
            steps|=Masters;
        }
        if (steps&Masters) {
            steps|=HostDsp;
            if (!ParkPeers(g)) goto cancel;
            flags=0;
            if (!hw.readyForIdle(d,g,&flags) || (flags&IdleRequirements)!=IdleRequirements ||
                !Op8DmaHeld(g) || !ParkBoth() || !Op8DisplayDark()) goto cancel;
        }
        if (!Op8IdleHold(g,TRUE)) goto cancel;
        steps|=Storage;
    } else {
        if (!Op8IslandResetBegin(g)) goto done;
        Op8IslandStatus(&snapshot);
    }
    ULONG64 word=Op8DemandSnapshot();
    Op8Demand request=Op8DescribeDemand(word);
    Op8ThermalRecord therm;
    Op8IslandThermal(&therm);
    if (therm.veto || !request.complete) goto cancel;
    if (nativeIdle) {
        if (!Op8SleepCanEnter(word)) goto cancel;
    } else if (request.clients || snapshot.applied.demand!=word || snapshot.applied.active ||
               snapshot.applied.unknown || snapshot.applied.retention) goto cancel;
    if (!hw.armWake(d,g,TRUE)) goto cancel;
    steps|=Wake;
    if (!hw.saveContext(d,g)) goto cancel;
    steps|=Saved;
    if (!hw.routeWake(d,g,TRUE)) goto cancel;
    steps|=Routed;
    flags=0;
    Op8IslandThermal(&therm);
    if (therm.veto || !hw.readyForIdle(d,g,&flags) || (flags&IdleRequirements)!=IdleRequirements ||
        !Op8DisplayDark() || word!=Op8DemandSnapshot()) goto cancel;
    if ((steps&Masters) && (!Op8DmaHeld(g) || !ParkBoth())) goto cancel;
    if (g_Op8Features.SleepTcs) {
        if ((flags&RetentionRequirements)!=RetentionRequirements || !Op8GmuQuiet() ||
            (nativeIdle && !Op8SleepCanEnter(word))) goto cancel;
        st=Op8FabricRetention(g,TRUE);
        if (st!=STATUS_SUCCESS) {
            if (Op8FabricFrozen()) {
                failed=TRUE;steps|=Votes;st=STATUS_DEVICE_HARDWARE_ERROR;
                if (steps&HostDsp) IsolateHeld();
                goto done;
            }
            goto cancel;
        }
        steps|=Votes;
        flags=0;
        Op8IslandThermal(&therm);
        if (therm.veto || !hw.readyForIdle(d,g,&flags) ||
            (flags&RetentionRequirements)!=RetentionRequirements ||
            (nativeIdle && !Op8SleepCanEnter(word))) goto cancel;
    }
    if (nativeIdle && g_Op8Features.TcuRetention) {
        /* Recheck the lower device and both remote transports after
         * staging the votes, immediately before the MMU0 transition. */
        if (!(steps&Masters) || !Op8DmaHeld(g) || !ParkBoth() ||
            !Op8IdleStorageHeld(g) || !Op8DisplayDark()) goto cancel;
        NTSTATUS t=Op8TcuPrepare(g,word,flags);
        if (t==STATUS_SUCCESS) steps|=Tcu;
        else if (t==STATUS_DEVICE_HARDWARE_ERROR) {
            steps|=Tcu;failed=TRUE;goto cancel;
        } else goto cancel;
    }
    /* Park only after the last fresh
     * thermal check. Display-off alone must not stop TSENS sampling. */
    if (g_Op8Features.EmbeddedGovernor) {
        steps|=Epss;
        if (!Op8EmbeddedRetention(TRUE)) goto cancel;
    }
    if ((steps&Masters) && (!Op8DmaHeld(g) || !ParkBoth())) goto cancel;
    if ((steps&Storage) && !Op8IdleStorageHeld(g)) goto cancel;
    if ((steps&Tcu) && !Op8TcuConfirm(g,word)) goto cancel;
    if (!Op8DisplayDark() || word!=Op8DemandSnapshot() || !hw.setRetention(d,g,TRUE)) goto cancel;
    steps|=Retained;
    if ((steps&Masters) && (!Op8DmaHeld(g) || !ParkBoth())) goto cancel;
    if ((steps&Storage) && (!Op8IdleStorageHeld(g) || !Op8DisplayDark() ||
        word!=Op8DemandSnapshot() || ((steps&Tcu) && !Op8TcuConfirm(g,word)))) goto cancel;
    st=STATUS_SUCCESS;
    goto done;
cancel:
    st=Resume();
    if (!nativeIdle && !Op8IslandResetDone(g,NT_SUCCESS(st))) st=STATUS_DEVICE_HARDWARE_ERROR;
    else if (st==STATUS_SUCCESS) st=STATUS_DEVICE_BUSY;
done:
    KeReleaseMutex(&transition,FALSE);
    return st;
}

/* No wait in the storage power callback.
 * The native miniport retains its own resources. Reconcile hardware
 * only on the passive worker, against the same reservation. */
/* The lower stack must not launch DMA
 * ahead of TCU restoration. Called with neither the MMU nor the
 * storage lock. Crossing this mutex also joins a cancelled entry. */
BOOLEAN Op8PlatformDmaWake(VOID)
{
    if (!attached || !nativeIdle || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    KeWaitForSingleObject(&transition,Executive,KernelMode,FALSE,NULL);
    BOOLEAN ok=attached && !failed;
    if (ok && steps) ok=Resume()==STATUS_SUCCESS;
    KeReleaseMutex(&transition,FALSE);
    return ok;
}
VOID Op8PlatformWakeStorage(VOID)
{
    if (!attached || !nativeIdle || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    KeWaitForSingleObject(&transition,Executive,KernelMode,FALSE,NULL);
    if (attached && !failed && (steps&Storage) &&
        (((steps&Masters) && (!Op8DmaHeld(hw.port.generation) || !ParkBoth())) ||
         !Op8IdleStorageHeld(hw.port.generation) || !Op8DisplayDark() ||
         (Op8DescribeDemand(Op8DemandSnapshot()).clients&(Op8Graphics|Op8GpuMmu))))
        (void)Resume();
    KeReleaseMutex(&transition,FALSE);
}
BOOLEAN Op8SampleMmu1(PHYSICAL_ADDRESS pa,ULONG *value)
{
    BOOLEAN valid=FALSE;
    if (!attached || !value || pa.QuadPart!=0x0017d000 || KeGetCurrentIrql()!=PASSIVE_LEVEL)
        return FALSE;
    KeWaitForSingleObject(&transition,Executive,KernelMode,FALSE,NULL);
    if (attached && !nativeIdle && !steps && !failed && hw.sampleMmu1)
        valid=hw.sampleMmu1(hw.port.device,hw.port.generation,pa,value);
    KeReleaseMutex(&transition,FALSE);
    return valid;
}

VOID Op8PlatformReport(ULONG *out)
{
    out[0]=1;out[1]=(ULONG)queryStatus;out[2]=(ULONG)attached;
    out[3]=0;out[4]=0;out[5]=0;out[6]=0;
    if (!attached) return;
    KeWaitForSingleObject(&transition,Executive,KernelMode,FALSE,NULL);
    out[6]=subscribed;out[3]=flags;out[4]=steps;out[5]=failed;
    KeReleaseMutex(&transition,FALSE);
}
VOID Op8PlatformDrain(VOID)
{
    DspDisable();
    if (!attached) return;
    if (subscribed) { hw.unsubscribe(hw.port.device);subscribed=FALSE; }
    KeWaitForSingleObject(&transition,Executive,KernelMode,FALSE,NULL);
    if (steps) (void)Resume();
    KeReleaseMutex(&transition,FALSE);
}
VOID Op8PlatformStop(VOID)
{
    if (!InterlockedExchange(&attached,0)) return;
    KeWaitForSingleObject(&transition,Executive,KernelMode,FALSE,NULL);
    DspChannels(FALSE);
    hw.iface.InterfaceDereference(hw.iface.Context);
    RtlZeroMemory(&hw,sizeof(hw));
    KeReleaseMutex(&transition,FALSE);
}
