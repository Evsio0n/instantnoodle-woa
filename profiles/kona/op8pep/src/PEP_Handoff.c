/* SPDX-License-Identifier: MIT
 *  The driver that owns
 * the device must explicitly lend a window. No raw resource theft.
 */
#include "op8pep.h"
#include "Op8Island.h"
#include "Op8Fabric.h"
#include "Op8UfsDpm.h"
#include "Op8Handoff.h"
#include <devpkey.h>
static KMUTEX lock;
static WDFDEVICE parent;
static OP8_OWNER_PORT ports[HoCount];
static BOOLEAN closing;
static ULONG64 powerTransition,storageUntil;
static ULONG storageLoans;
static BOOLEAN nativeStorage;
static volatile LONG ready,paired,clients;
BOOLEAN Op8HandoffActive(VOID) { return InterlockedCompareExchange(&paired,0,0)!=0; }
BOOLEAN Op8HandoffClaimed(VOID) { return InterlockedCompareExchange(&clients,0,0)!=0; }
static BOOLEAN Match(PDEVICE_OBJECT pdo,ULONG role)
{
    static const PCWSTR service[]={L"QCDX",L"qcsmmu",L"storufs"};
    static const PCWSTR instance[]={L"ACPI\\QCOM253A\\0",
        L"ACPI\\VEN_QCOM&DEV_2509&SUBSYS_MTP08250&REV_0002\\1",L"ACPI\\QCOM24A5\\0"};
    WCHAR buf[160]={0};
    DEVPROPTYPE type;
    ULONG n;
    for (ULONG i=0;i<2;i++) {
        if (IoGetDevicePropertyData(pdo,i?&DEVPKEY_Device_InstanceId:&DEVPKEY_Device_Service,
            LOCALE_NEUTRAL,0,sizeof(buf),buf,&n,&type)!=STATUS_SUCCESS ||
            type!=DEVPROP_TYPE_STRING || n<4 || n>sizeof(buf) || n%2 || buf[n/2-1]) return FALSE;
        UNICODE_STRING expected,actual;
        RtlInitUnicodeString(&expected,i?instance[role]:service[role]);
        RtlInitUnicodeString(&actual,buf);
        if (actual.Length+sizeof(WCHAR)!=n || !RtlEqualUnicodeString(&actual,&expected,TRUE)) return FALSE;
    }
    return TRUE;
}
static VOID Enter(VOID) { KeWaitForSingleObject(&lock,Executive,KernelMode,FALSE,NULL); }
static VOID Exit(VOID) { KeReleaseMutex(&lock,FALSE); }
#define DISPLAY_BITS ((1u<<KnCx)|(1u<<KnGx))
#define MMU_BITS (1u<<KnMmu)
#define STORAGE_BITS (1u<<KnUfs)
static const ULONG bits[HoCount]={DISPLAY_BITS,MMU_BITS,STORAGE_BITS};
static BOOLEAN Online(PVOID device)
{
    return !closing && device && device==parent && device==g_Op8PublishedDevice;
}
static NTSTATUS Join(PVOID dev,const OP8_OWNER_PORT *in)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !in || in->role>=HoCount ||
        !in->pdo || !in->generation || !in->open || !in->close ||
        in->life.Version!=1 || in->life.Size!=sizeof(*in) ||
        !in->life.InterfaceReference || !in->life.InterfaceDereference)
        return STATUS_INVALID_PARAMETER;
    if (in->role==HoStorage && g_Op8Features.UfsPoFx) return STATUS_NOT_SUPPORTED;
    if (in->role==HoMmu1 && Op8MmuBound()) return STATUS_NOT_SUPPORTED;
    if (!Match(in->pdo,in->role)) return STATUS_NO_SUCH_DEVICE;
    NTSTATUS st=STATUS_DEVICE_BUSY;
    Enter();
    OP8_OWNER_PORT *s=ports+in->role;
    if (Online(dev) && !s->pdo && (in->role==HoStorage ||
        !ports[1-in->role].pdo || ports[1-in->role].generation==in->generation)) {
        ULONG held,failed;
        ULONG64 demand;
        InterlockedIncrement(&clients);
        if (Op8NativeSnapshot(dev,&demand,&held,&failed)!=STATUS_SUCCESS || failed) {
            InterlockedDecrement(&clients);
            Exit();
            return STATUS_DEVICE_BUSY;
        }
        in->life.InterfaceReference(in->life.Context);
        ObReferenceObject(in->pdo);
        *s=*in;
        if (ports[HoDisplay].pdo && (Op8MmuBound() || ports[HoMmu1].pdo)) InterlockedExchange(&paired,1);
        st=STATUS_SUCCESS;
    }
    Exit();
    if (st==STATUS_SUCCESS) Op8IslandChanged();
    return st;
}
static VOID Drop(OP8_OWNER_PORT *s)
{
    s->life.InterfaceDereference(s->life.Context);
    ObDereferenceObjectDeferDelete(s->pdo);
    RtlZeroMemory(s,sizeof(*s));
    InterlockedDecrement(&clients);
}
static NTSTATUS Leave(PVOID dev,ULONG role,PDEVICE_OBJECT pdo,ULONG64 gen)
{
    if (role>=HoCount || !pdo || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_PARAMETER;
    Enter();
    OP8_OWNER_PORT *s=ports+role;
    NTSTATUS st=STATUS_DEVICE_BUSY;
    ULONG held=0,failed=0;
    ULONG64 demand=0;
    ULONG mask=role==HoStorage?STORAGE_BITS:DISPLAY_BITS|MMU_BITS;
    if (dev==parent && s->pdo==pdo && s->generation==gen &&
        Op8NativeSnapshot(dev,&demand,&held,&failed)==STATUS_SUCCESS &&
        !((held|failed)&mask) && (role!=HoStorage || !Op8PhyBusy())) {
        if (role!=HoStorage) InterlockedExchange(&paired,0);
        Drop(s);
        st=STATUS_SUCCESS;
    }
    Exit();
    return st;
}
/* Order independent of power direction. First lock display, then SMMU.
 * close receives partial completion even when the transaction is aborted. */
static NTSTATUS Run(PVOID dev,ULONG mask,ULONG idleUs)
{
    /* storufs is the normal AHIT owner. Direct
     * control requires an exclusive diagnostic lease and an explicit policy. */
    if ((mask&STORAGE_BITS) && !g_Op8Features.DirectAhit) return STATUS_NOT_SUPPORTED;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !mask || (mask&~(DISPLAY_BITS|MMU_BITS|STORAGE_BITS)) ||
        ((mask&STORAGE_BITS) && mask!=STORAGE_BITS)) return STATUS_INVALID_PARAMETER;
    OP8_NATIVE_REQUEST w[KnCount]={0};
    OP8_NATIVE_BATCH batch={0};
    OP8_NATIVE_INTERFACE v={0};
    v.header.Context=dev;v.header.Size=sizeof(v);v.header.Version=1;
    v.apply=Op8NativeApply;v.snapshot=Op8NativeSnapshot;
    ULONG opened=0;
    NTSTATUS st=STATUS_DEVICE_NOT_READY;
    Enter();
    if (!Online(dev) || Op8PhyBusy()) goto done;
    if ((mask&(DISPLAY_BITS|MMU_BITS)) && mask!=(DISPLAY_BITS|MMU_BITS)) {
        st=STATUS_INVALID_PARAMETER;goto done;
    }
    /* Keep the complete group as the
     * external request, then only open the loans the board still needs. */
    if (Op8MmuBound()) mask&=~MMU_BITS;
    for (ULONG i=0;i<HoCount;i++) {
        ULONG subset=mask&bits[i];
        if (!subset) continue;
        OP8_OWNER_PORT *s=ports+i;
        if (!s->pdo) { st=STATUS_DEVICE_NOT_READY;goto done; }
        OP8_NATIVE_REQUEST loan[KnCount]={0};
        st=s->open(s->life.Context,s->generation,subset,loan);
        if (st!=STATUS_SUCCESS) goto done;
        opened|=1u<<i;
        for (ULONG j=0;j<KnCount;j++) if (subset&(1u<<j)) {
            if (loan[j].owner!=s->pdo || loan[j].generation!=s->generation) {
                st=STATUS_ACCESS_DENIED;goto done;
            }
            w[j]=loan[j];
        }
    }
    st=Op8ApplyNativeGroup(&v,w,mask,idleUs,&batch);
done:
    for (ULONG i=HoCount;i>0;i--) if (opened&(1u<<(i-1))) {
        OP8_OWNER_PORT *s=ports+i-1;
        s->close(s->life.Context,st,&batch);
    }
    Exit();
    return st;
}
static NTSTATUS Storage(PVOID dev,PDEVICE_OBJECT pdo,ULONG64 gen,const OP8_STORAGE_WINDOW *w,BOOLEAN down)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !w || !pdo || !gen || down>1)
        return STATUS_INVALID_PARAMETER;
    Enter();
    OP8_OWNER_PORT *s=ports+HoStorage;
    NTSTATUS st=STATUS_ACCESS_DENIED;
    if (!powerTransition && dev==parent && s->pdo==pdo && s->generation==gen &&
        w->host.owner==pdo && w->host.generation==gen) {
        ULONG64 demand=0;
        if (down) {
            ULONG held=0,failed=0;
            Op8ThermalRecord t={0};
            Op8IslandThermal(&t);
            if (!Online(dev) || t.veto ||
                Op8NativeSnapshot(dev,&demand,&held,&failed)!=STATUS_SUCCESS ||
                failed || held || !Op8SleepCanEnter(demand)) goto done;
        }
        /* The storage window may only narrow the platform authorization. */
        if (down && !Op8PhyBusy()) { storageUntil=0;storageLoans=0; }
        st=Op8PhySwitch(w,down);
        if (down && st==STATUS_SUCCESS && !Op8SleepCanEnter(demand)) {
            st=Op8PhySwitch(w,FALSE);
            if (st==STATUS_SUCCESS) st=STATUS_RETRY;
        }
        if (down && !NT_SUCCESS(st) && Op8PhyBusy()) st=STATUS_DEVICE_HARDWARE_ERROR;
        if (down && st==STATUS_SUCCESS && Op8PhyAsleep()) {
            storageUntil=min(w->host.expires,w->pcs.expires);
            storageLoans=w->protections&(HoTcuClockWindow|HoTcuGdsWindow);
        } else if (!Op8PhyBusy()) { storageUntil=0;storageLoans=0; }
    }
done:
    Exit();
    return st;
}
/* Serialize a coordinator reservation with
 * actual PCS restore, without holding this mutex during a PDC callback. */
BOOLEAN Op8IdleHold(ULONG64 generation,BOOLEAN take)
{
    if (!generation || ready!=1 || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    Enter();
    BOOLEAN ok=FALSE;
    if (take) {
        if (!powerTransition && Online(parent) && !Op8NativeBusy() &&
            Op8SleepCanEnter(Op8DemandSnapshot())) {
            if (g_Op8Features.UfsPoFx && !ports[HoStorage].pdo && !Op8PhyBusy())
                ok=nativeStorage=Op8UfsNativeHold(generation,TRUE);
            else if (!g_Op8Features.UfsPoFx && ports[HoStorage].pdo && Op8PhyAsleep() &&
                KeQueryInterruptTime()<storageUntil) {nativeStorage=FALSE;ok=TRUE;}
            if (ok) powerTransition=generation;
        }
    } else if (powerTransition==generation && !Op8FabricFrozen()) {
        ok=!nativeStorage || Op8UfsNativeHold(generation,FALSE);
        if (ok) {powerTransition=0;nativeStorage=FALSE;}
    }
    Exit();
    return ok;
}
/* Native PoFx ownership only allows retained
 * link coordination. No translation-unit or PHY register grant follows. */
BOOLEAN Op8IdleStorageHeld(ULONG64 gen)
{
    if (!gen || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    Enter();
    BOOLEAN valid=Online(parent) && powerTransition==gen &&
        (nativeStorage ? Op8UfsNativeHeld(gen) :
         (ports[HoStorage].pdo && Op8PhyAsleep() && KeQueryInterruptTime()<storageUntil));
    Exit();
    return valid;
}
BOOLEAN Op8StorageTcuWindow(ULONG64 platformEpoch,ULONG kind)
{
    if (!platformEpoch || (kind!=1 && kind!=2) || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    Enter();
    ULONG need=HoTcuClockWindow|(kind==2?HoTcuGdsWindow:0);
    /* A native clock loan also needs
     * the external provider's full TcuClockRights at TcuPrepare.
     * No UIC or PHY access is implied by the storage F/D notifications. */
    BOOLEAN held=Online(parent) && powerTransition==platformEpoch &&
        Op8DmaHeld(platformEpoch) &&
        (nativeStorage ? (kind==1 && Op8UfsNativeHeld(platformEpoch)) :
        (ports[HoStorage].pdo && Op8PhyAsleep() && (storageLoans&need)==need &&
        KeQueryInterruptTime()<storageUntil));
    Exit();
    return held;
}
VOID Op8HandoffRun(VOID)
{
    if (Op8HandoffActive() && ready && KeGetCurrentIrql()==PASSIVE_LEVEL) {
        (void)Run(parent,DISPLAY_BITS|MMU_BITS,0);
        if (Op8MmuBound()) Op8MmuDemand();
    }
}
VOID Op8HandoffStop(VOID)
{
    if (ready!=1) return;
    Enter();
    closing=TRUE;
    InterlockedExchange(&paired,0);
    if (!Op8PhyBusy() && !Op8NativeBusy()) {
        for (ULONG i=0;i<HoCount;i++) if (ports[i].pdo) Drop(ports+i);
        InterlockedExchange(&ready,0);
    }
    Exit();
}
NTSTATUS Op8HandoffPublish(WDFDEVICE dev)
{
    if (InterlockedCompareExchange(&ready,-1,0)) return STATUS_DEVICE_BUSY;
    KeInitializeMutex(&lock,0);
    parent=dev;closing=FALSE;
    OP8_HANDOFF v={0};
    v.header.Size=sizeof(v);v.header.Version=1;v.header.Context=dev;
    v.header.InterfaceReference=WdfDeviceInterfaceReferenceNoOp;
    v.header.InterfaceDereference=WdfDeviceInterfaceDereferenceNoOp;
    v.join=Join;v.leave=Leave;v.storage=Storage;v.reconcile=Run;
    WDF_QUERY_INTERFACE_CONFIG cfg;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&cfg,&v.header,&Op8HandoffGuid,NULL);
    NTSTATUS st=WdfDeviceAddQueryInterface(dev,&cfg);
    InterlockedExchange(&ready,NT_SUCCESS(st)?1:0);
    return st;
}
/* Caller owns storage freeze, including the
 * full resume path. The second check after PCS down rolls back if a wake
 * request raced this transaction. A resumed link is owned by storufs. */
BOOLEAN Op8SleepCanEnter(ULONG64 demand)
{
    if (!Op8DisplayDark() || Op8VideoPinned() || !Op8GmuQuiet() || !Op8MdssQuiet() || !Op8MmuRetained())
        return FALSE;
    Op8Demand d=Op8DescribeDemand(demand);
    return d.complete && !(d.clients&(Op8Graphics|Op8GpuMmu)) && demand==Op8DemandSnapshot();
}
