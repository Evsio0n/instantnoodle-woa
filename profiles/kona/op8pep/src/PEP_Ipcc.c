/* SPDX-License-Identifier: MIT
 *  IN2010 IPW0. MPROC is one level
 * interrupt. Only the four DSP receivers are ours. No TX writes,
 * global reset, AOP acknowledgement, DSP register, or DMA access.
 * The secondary PDO is independent of PEP0. Its failure vetoes root
 * idle, not the primary PEP's boot or the ordinary DSP poll path.
 */
#include "op8pep.h"
#include "Op8Fabric.h"
#include "Op8Island.h"
#include "Op8DspPark.h"

enum { IpId,IpEnable,IpDisable,IpAck,IpWords };
enum { IpNew,IpBound,IpLive,IpUnknown,IpStorm,IpGone,IpOff,IpUnmapped,IpConflict };
static const ULONG signals[]={0x30000,0x30002,0x40000,0x40002};
typedef struct {
    volatile ULONG *rx;
    PCALLBACK_OBJECT peer[2];
    WDFWORKITEM dispatch;
    WDFINTERRUPT irq;
    volatile LONG gone,pending,error,owned;
} IP_DEVICE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(IP_DEVICE,IpContext)

/* These are the only fields visible in PRE_EXECUTE. No KMDF handles,
 * SMEM pointers or speculative register reads on the high-IRQL path. */
static struct {
    PVOID volatile owner;
    volatile LONG64 seq,hold;
    volatile LONG online,armed,reason,setup,rx[4],rejects,storms,wakes,cancel,claims,failures;
} ip;
static BOOLEAN IpSelected(VOID)
{
    return g_Op8Features.ExitFence && g_Op8Features.RootSets && g_Op8Features.DspIdle;
}
static ULONG64 IpSequence(VOID)
{
    return (ULONG64)InterlockedCompareExchange64(&ip.seq,0,0);
}
BOOLEAN Op8IpccOnline(VOID)
{
    return !IpSelected() || InterlockedCompareExchange(&ip.online,0,0)==1;
}
ULONG64 Op8IpccSnapshot(VOID)
{
    if (!IpSelected()) return 1;
    ULONG64 seq=IpSequence();
    return seq && ip.online && ip.armed && seq==IpSequence()?seq:0;
}
BOOLEAN Op8IpccHeld(VOID)
{
    if (!IpSelected()) return TRUE;
    ULONG64 hold=(ULONG64)InterlockedCompareExchange64(&ip.hold,0,0);
    return hold && hold==Op8IpccSnapshot() && hold==(ULONG64)InterlockedCompareExchange64(&ip.hold,0,0);
}
VOID Op8IpccUnseal(VOID) {InterlockedExchange64(&ip.hold,0);}
BOOLEAN Op8IpccSeal(ULONG64 token)
{
    if (!IpSelected()) return TRUE;
    if (!token || token!=Op8IpccSnapshot() ||
        InterlockedCompareExchange64(&ip.hold,(LONG64)token,0)) return FALSE;
    if (Op8IpccHeld()) {InterlockedIncrement(&ip.claims);return TRUE;}
    InterlockedCompareExchange64(&ip.hold,0,(LONG64)token);return FALSE;
}
static VOID IpInvalidate(VOID)
{
    InterlockedIncrement64(&ip.seq);
    if (InterlockedExchange64(&ip.hold,0)) {
        InterlockedIncrement(&ip.cancel);
        /* The passive worker restores ARC, BCM and MMU state before
         * releasing either parked consumer. No synchronous PnP here. */
        Op8LpiResumeBoundary();
        Op8DspIdleEvent(OP8_WAKE_TAG);
    }
}
static ULONG IpIndex(ULONG id)
{
    for (ULONG i=0;i<RTL_NUMBER_OF(signals);i++) if (id==signals[i]) return i;
    return MAXULONG;
}
static VOID IpMask(IP_DEVICE *c)
{
    LONG owned=InterlockedExchange(&c->owned,0);
    if (!c->rx || c->gone) return;
    for (ULONG i=0;i<RTL_NUMBER_OF(signals);i++)
        if (owned&(1u<<i)) WRITE_REGISTER_ULONG(c->rx+IpDisable,signals[i]);
    KeMemoryBarrier();
}
static VOID IpCancel(IP_DEVICE *c,ULONG reason)
{
    if (ip.owner!=c) return;
    InterlockedExchange(&ip.online,0);
    InterlockedExchange(&ip.armed,0);
    InterlockedExchange(&ip.reason,(LONG)reason);
    IpInvalidate();
}
static EVT_WDF_WORKITEM IpDeliver;
static VOID IpDeliver(WDFWORKITEM item)
{
    WDFDEVICE d=(WDFDEVICE)WdfWorkItemGetParentObject(item);
    IP_DEVICE *c=IpContext(d);
    LONG pending=InterlockedExchange(&c->pending,0);
    if (c->gone || c!=ip.owner) return;
    if (c->error) {
        /* A foreign summary cannot be acknowledged on its owner's
         * behalf. Withdraw this dedicated PDO without restarting PEP0. */
        if (InterlockedCompareExchange(&c->error,2,1)==1) {
            InterlockedIncrement(&ip.failures);
            WdfDeviceSetFailed(d,WdfDeviceFailedNoRestart);
        }
        return;
    }
    for (ULONG i=0;i<2;i++)
        if (c->peer[i] && (pending&(1u<<i)))
            ExNotifyCallback(c->peer[i],(PVOID)(ULONG_PTR)OP8_DSP_PULSE_TAG,NULL);
}
static EVT_WDF_INTERRUPT_ISR IpReceive;
static BOOLEAN IpReceive(WDFINTERRUPT irq,ULONG index)
{
    UNREFERENCED_PARAMETER(index);
    IP_DEVICE *c=IpContext(WdfInterruptGetDevice(irq));
    if (!c->rx || c->gone || ip.owner!=c || c->error) return FALSE;
    ULONG mask=0,reason=0;
    for (ULONG n=0;n<=16;n++) {
        ULONG id=READ_REGISTER_ULONG(c->rx+IpId);
        if (id==MAXULONG) break;
        ULONG i=IpIndex(id);
        if (i==MAXULONG || !(c->owned&(1u<<i))) {
            reason=IpUnknown;InterlockedIncrement(&ip.rejects);break;
        }
        if (n==16) {reason=IpStorm;InterlockedIncrement(&ip.storms);break;}
        /* Invalidate the sleep decision BEFORE acknowledging the
         * actual packed ID. Per-peer payload stays in the GLINK FIFO. */
        IpInvalidate();
        WRITE_REGISTER_ULONG(c->rx+IpAck,id);
        KeMemoryBarrier();
        InterlockedIncrement(&ip.rx[i]);
        mask|=1u<<(i>>1);
    }
    if (reason) {
        InterlockedExchange(&c->error,1);
        IpCancel(c,reason);IpMask(c);
    }
    if (mask || reason) {
        InterlockedOr(&c->pending,(LONG)mask);
        WdfWorkItemEnqueue(c->dispatch);
    }
    return mask!=0;
}
static EVT_WDF_INTERRUPT_ENABLE IpOn;
static NTSTATUS IpOn(WDFINTERRUPT irq,WDFDEVICE device)
{
    UNREFERENCED_PARAMETER(irq);
    IP_DEVICE *c=IpContext(device);
    if (!c->rx || ip.owner!=c || c->gone || c->error) return STATUS_DEVICE_NOT_READY;
    ULONG id=READ_REGISTER_ULONG(c->rx+IpId);
    if (id!=MAXULONG && (!c->owned || IpIndex(id)==MAXULONG)) {
        InterlockedIncrement(&ip.rejects);
        IpCancel(c,IpConflict);IpMask(c);return STATUS_DEVICE_BUSY;
    }
    for (ULONG i=0;i<RTL_NUMBER_OF(signals);i++) {
        WRITE_REGISTER_ULONG(c->rx+IpEnable,signals[i]);
        InterlockedOr(&c->owned,1L<<i);
    }
    KeMemoryBarrier();
    IpInvalidate();
    InterlockedExchange(&ip.reason,IpLive);
    /* A late arrival must let a previously
     * refused dark-screen opportunity retry once, without polling. */
    if (!InterlockedExchange(&ip.online,1) && Op8DspIdleStarted())
        Op8DspIdleEvent(OP8_QUIET_TAG);
    return STATUS_SUCCESS;
}
static EVT_WDF_INTERRUPT_DISABLE IpOffLine;
static NTSTATUS IpOffLine(WDFINTERRUPT irq,WDFDEVICE device)
{
    UNREFERENCED_PARAMETER(irq);
    IP_DEVICE *c=IpContext(device);
    if (ip.owner!=c) return STATUS_SUCCESS;
    /* The APSS page remains powered in S0. Wake-capable Dx must
     * leave the four sources enabled. Stop/removal masks them below. */
    if (!ip.armed || c->gone || c->error || WdfDeviceGetSystemPowerAction(device)!=PowerActionNone) {
        IpCancel(c,c->error?(ULONG)ip.reason:IpOff);IpMask(c);
    }
    return STATUS_SUCCESS;
}
static EVT_WDF_DEVICE_ARM_WAKE_FROM_S0 IpArm;
static NTSTATUS IpArm(WDFDEVICE d)
{
    IP_DEVICE *c=IpContext(d);
    if (ip.owner!=c || !ip.online || c->gone || c->error || c->owned!=15)
        return STATUS_DEVICE_NOT_READY;
    IpInvalidate();
    InterlockedExchange(&ip.armed,1);
    if (ip.owner!=c || !ip.online || c->gone || c->error) {
        InterlockedExchange(&ip.armed,0);return STATUS_DEVICE_NOT_READY;
    }
    if (Op8DspIdleStarted() && Op8DisplayDark()) Op8DspIdleEvent(OP8_PARK_ACK_TAG);
    return STATUS_SUCCESS;
}
static EVT_WDF_DEVICE_DISARM_WAKE_FROM_S0 IpDisarm;
static VOID IpDisarm(WDFDEVICE d)
{
    if (ip.owner==IpContext(d)) {InterlockedExchange(&ip.armed,0);IpInvalidate();}
}
static EVT_WDF_DEVICE_WAKE_FROM_S0_TRIGGERED IpWake;
static VOID IpWake(WDFDEVICE d)
{
    if (ip.owner!=IpContext(d)) return;
    InterlockedIncrement(&ip.wakes);
    InterlockedExchange(&ip.armed,0);
    IpInvalidate();
}
static EVT_WDF_DEVICE_SURPRISE_REMOVAL IpSurprise;
static VOID IpSurprise(WDFDEVICE d)
{
    IP_DEVICE *c=IpContext(d);
    InterlockedExchange(&c->gone,1);
    IpCancel(c,IpGone);
}
static EVT_WDF_DEVICE_RELEASE_HARDWARE IpRelease;
static NTSTATUS IpRelease(WDFDEVICE d,WDFCMRESLIST tr)
{
    UNREFERENCED_PARAMETER(tr);
    IP_DEVICE *c=IpContext(d);
    if (ip.owner!=c) return STATUS_SUCCESS;
    IpCancel(c,c->error?(ULONG)ip.reason:IpUnmapped);
    IpMask(c);
    if (c->dispatch) WdfWorkItemFlush(c->dispatch);
    for (ULONG i=0;i<2;i++) {
        if (c->peer[i]) ObDereferenceObject(c->peer[i]);
        c->peer[i]=NULL;
    }
    if (c->rx) MmUnmapIoSpace((PVOID)c->rx,IpWords*sizeof(ULONG));
    c->rx=NULL;c->irq=NULL;
    InterlockedCompareExchangePointer(&ip.owner,NULL,c);
    return STATUS_SUCCESS;
}
static NTSTATUS IpMap(WDFDEVICE d,WDFCMRESLIST raw,WDFCMRESLIST tr)
{
    IP_DEVICE *c=IpContext(d);
    if (!raw || !tr || WdfCmResourceListGetCount(raw)!=3 || WdfCmResourceListGetCount(tr)!=3 ||
        c->gone || c->error || InterlockedCompareExchangePointer(&ip.owner,c,NULL))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR ver=NULL,rx=NULL,rawIrq=NULL,irq=NULL;
    for (ULONG i=0;i<3;i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR a=WdfCmResourceListGetDescriptor(raw,i);
        PCM_PARTIAL_RESOURCE_DESCRIPTOR b=WdfCmResourceListGetDescriptor(tr,i);
        if (!a || !b || a->Type!=b->Type || a->ShareDisposition!=CmResourceShareDeviceExclusive ||
            b->ShareDisposition!=a->ShareDisposition) return STATUS_DEVICE_CONFIGURATION_ERROR;
        if (a->Type==CmResourceTypeMemory) {
            if (a->u.Memory.Start.QuadPart!=b->u.Memory.Start.QuadPart ||
                a->u.Memory.Length!=b->u.Memory.Length || a->Flags!=b->Flags)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            if (!ver && a->u.Memory.Start.QuadPart==0x408000 && a->u.Memory.Length==4 &&
                a->Flags==CM_RESOURCE_MEMORY_READ_ONLY) ver=b;
            else if (!rx && a->u.Memory.Start.QuadPart==0x408010 &&
                a->u.Memory.Length==IpWords*4 && a->Flags==CM_RESOURCE_MEMORY_READ_WRITE) rx=b;
            else return STATUS_DEVICE_CONFIGURATION_ERROR;
        } else if (!irq && a->Type==CmResourceTypeInterrupt &&
            a->u.Interrupt.Vector==261 && (a->Flags&CM_RESOURCE_INTERRUPT_WAKE_HINT) &&
            !((a->Flags|b->Flags)&(CM_RESOURCE_INTERRUPT_MESSAGE|CM_RESOURCE_INTERRUPT_LATCHED))) {
            rawIrq=a;irq=b;
        } else return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (!ver || !rx || !irq) return STATUS_DEVICE_CONFIGURATION_ERROR;
    volatile ULONG *version=MmMapIoSpaceEx(ver->u.Memory.Start,4,PAGE_READONLY|PAGE_NOCACHE);
    if (!version) return STATUS_INSUFFICIENT_RESOURCES;
    BOOLEAN match=READ_REGISTER_ULONG(version)==0x10000u;
    KeMemoryBarrier();
    if (READ_REGISTER_ULONG(version)!=0x10000u) match=FALSE;
    MmUnmapIoSpace((PVOID)version,4);
    if (!match) return STATUS_REVISION_MISMATCH;
    c->rx=MmMapIoSpaceEx(rx->u.Memory.Start,IpWords*4,PAGE_READWRITE|PAGE_NOCACHE);
    if (!c->rx) return STATUS_INSUFFICIENT_RESOURCES;
    if (READ_REGISTER_ULONG(c->rx+IpId)!=MAXULONG) return STATUS_DEVICE_BUSY;
    for (ULONG i=0;i<2;i++)
        if (!NT_SUCCESS(Op8ParkObject(i+1,&c->peer[i]))) return STATUS_INSUFFICIENT_RESOURCES;
    WDF_INTERRUPT_CONFIG config;
    WDF_INTERRUPT_CONFIG_INIT(&config,IpReceive,NULL);
    config.PassiveHandling=TRUE;config.CanWakeDevice=TRUE;
    config.InterruptRaw=rawIrq;config.InterruptTranslated=irq;
    config.EvtInterruptEnable=IpOn;config.EvtInterruptDisable=IpOffLine;
    NTSTATUS status=WdfInterruptCreate(d,&config,WDF_NO_OBJECT_ATTRIBUTES,&c->irq);
    if (NT_SUCCESS(status)) InterlockedExchange(&ip.reason,IpBound);
    return status;
}
static EVT_WDF_DEVICE_PREPARE_HARDWARE IpPrepare;
static NTSTATUS IpPrepare(WDFDEVICE d,WDFCMRESLIST raw,WDFCMRESLIST tr)
{
    NTSTATUS st=IpMap(d,raw,tr);
    InterlockedExchange(&ip.setup,(LONG)st);
    if (!NT_SUCCESS(st)) (void)IpRelease(d,tr);
    return st;
}
NTSTATUS Op8IpccAdd(PWDFDEVICE_INIT init)
{
    if (!IpSelected()) return STATUS_NOT_SUPPORTED;
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware=IpPrepare;pnp.EvtDeviceReleaseHardware=IpRelease;
    pnp.EvtDeviceSurpriseRemoval=IpSurprise;
    WdfDeviceInitSetPnpPowerEventCallbacks(init,&pnp);
    WDF_POWER_POLICY_EVENT_CALLBACKS pp;
    WDF_POWER_POLICY_EVENT_CALLBACKS_INIT(&pp);
    pp.EvtDeviceArmWakeFromS0=IpArm;pp.EvtDeviceDisarmWakeFromS0=IpDisarm;
    pp.EvtDeviceWakeFromS0Triggered=IpWake;
    WdfDeviceInitSetPowerPolicyEventCallbacks(init,&pp);
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs,IP_DEVICE);
    attrs.ExecutionLevel=WdfExecutionLevelPassive;
    WDFDEVICE d;
    NTSTATUS st=WdfDeviceCreate(&init,&attrs,&d);
    if (!NT_SUCCESS(st)) return st;
    WDF_WORKITEM_CONFIG cfg;
    WDF_WORKITEM_CONFIG_INIT(&cfg,IpDeliver);
    cfg.AutomaticSerialization=FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);attrs.ParentObject=d;
    st=WdfWorkItemCreate(&cfg,&attrs,&IpContext(d)->dispatch);
    if (!NT_SUCCESS(st)) return st;
    WDF_DEVICE_POWER_POLICY_IDLE_SETTINGS idle;
    WDF_DEVICE_POWER_POLICY_IDLE_SETTINGS_INIT(&idle,IdleCanWakeFromS0);
    idle.ExcludeD3Cold=WdfTrue;idle.DxState=PowerDeviceD3;
    idle.IdleTimeoutType=DriverManagedIdleTimeout;idle.IdleTimeout=50;
    return WdfDeviceAssignS0IdleSettings(d,&idle);
}
VOID Op8IpccReport(ULONG *out)
{
    ULONG v[18]={1,IpSelected(),(ULONG)ip.setup,(ULONG)ip.reason,(ULONG)ip.online,
        (ULONG)ip.armed,Op8IpccHeld() && IpSelected(),(ULONG)ip.rx[0],(ULONG)ip.rx[1],
        (ULONG)ip.rx[2],(ULONG)ip.rx[3],(ULONG)ip.rejects,(ULONG)ip.storms,
        (ULONG)ip.wakes,(ULONG)ip.claims,(ULONG)ip.cancel,(ULONG)ip.failures,(ULONG)IpSequence()};
    RtlCopyMemory(out,v,sizeof(v));
}
