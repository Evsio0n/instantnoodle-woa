/* SPDX-License-Identifier: MIT
 *  One opt-in native587 consumer. Restrict
 * cooling allowance, never issue an HFI message alongside QCDX. All
 * callbacks to the graphics stack run at PASSIVE without GovLock.
 */
#include "Op8GpuLimit.h"
#include "Op8Island.h"
#include "Op8MmuGate.h"
ULONG64 Op8BcmEpoch(VOID);
static volatile LONG64 gpuEdge;
static struct {
    WDFDEVICE ctl;
    PCALLBACK_OBJECT bus;
    KMUTEX serial;
    ULONG high,low,row,up,down;
    ULONGLONG sample,peak,rest,epoch;
    BOOLEAN selected,bound,managed;
    OP8_GPU_ENVELOPE log;
} env;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL EnvelopeIo;
static EVT_WDF_FILE_CLEANUP EnvelopeClose;

static VOID EnvLock(VOID) {KeWaitForSingleObject(&env.serial,Executive,KernelMode,FALSE,NULL);}
static VOID EnvUnlock(VOID) {KeReleaseMutex(&env.serial,FALSE);}
static BOOLEAN CurrentEnv(WDFDEVICE ctl)
{
    return ctl && ctl==env.ctl && opened && env.bus && device && device==g_Op8PublishedDevice;
}
static BOOLEAN LimitCall(ULONG operation,ULONG percent,ULONGLONG deadline)
{
    OP8_COOL_MESSAGE m={operation,percent,deadline,STATUS_DEVICE_NOT_READY,0,0,MAXULONG,MAXULONG,0};
    ExNotifyCallback(env.bus,(PVOID)(ULONG_PTR)OP8_LIMIT_TAG,&m);
    env.log.connected=m.active;env.log.seen=m.seen;
    env.log.windows=m.os;env.log.effective=m.effective;env.log.expired=m.expired;
    if (m.status!=STATUS_SUCCESS || !m.active || !m.seen || m.os>100) return FALSE;
    if (operation==LimitApply) {
        env.managed=TRUE;
        env.log.requested=percent;
        if (m.os<percent) env.log.limited++;
        return m.effective==min(percent,m.os);
    }
    return TRUE;
}
static VOID ClearWindow(ULONG why)
{
    env.row=env.up=env.down=0;env.sample=env.peak=env.epoch=0;
    env.log.reason=why;
    if (env.managed) {
        (void)LimitCall(LimitWithdraw,0,0);
        env.managed=FALSE;
    }
    env.log.requested=MAXULONG;
}
static BOOLEAN PolicyAlive(VOID)
{
    return awake && opened && !Op8FabricFrozen() && !Op8DisplayDark() &&
        Op8NativeDcvs() && status[3]==31 && status[4]==STATUS_SUCCESS &&
        Op8EmbeddedRunning() && !g_Op8KernelMissing && g_Op8Registered &&
        Op8SmmcState()==OP8_SMMC_ACCEPTED && Op8MmuReady() &&
        Op8NativeBcmReady() && Op8FabricMediaReady();
}
static ULONG CoolingBand(VOID)
{
    Op8ThermalRecord t;
    Op8IslandThermal(&t);
    ULONGLONG edge=(ULONGLONG)InterlockedCompareExchange64(&gpuEdge,0,0);
    ULONGLONG now=KeQueryInterruptTime()/10000;
    if (t.veto || !edge || now<(edge>>8) || now-(edge>>8)>200) return 4;
    ULONG b=t.sensor.deciC>=700?3:t.sensor.deciC>=650?2:t.sensor.deciC>=600?1:0;
    return max(b,(ULONG)(edge&255));
}
static BOOLEAN Qualify(VOID)
{
    if (!PolicyAlive()) return FALSE;
    if (!env.selected) {
        ULONG state=0;
        if (Select(device,0,&state)!=STATUS_SUCCESS || state!=2 || !PolicyAlive()) return FALSE;
        env.selected=TRUE;
    }
    return TRUE;
}
static VOID ThermalLimit(VOID)
{
    if (!env.ctl || !opened || !awake) return;
    EnvLock();
    if (env.managed && CurrentEnv(env.ctl) && awake) {
        ULONG band=CoolingBand();
        if (band) {
            ULONG ceiling=band>=3?0:band==2?49:86;
            if (ceiling<env.log.requested) {
                env.up=env.down=0;env.peak=0;
                env.row=band>=3?0:3-band;
                env.log.reason=CapThermal;
                if (!LimitCall(LimitApply,ceiling,KeQueryInterruptTime()+2000000ULL))
                    ClearWindow(CapLost);
            }
        }
    }
    EnvUnlock();
}
static BOOLEAN BoardRate(ULONGLONG hz)
{
    return hz==305000000 || hz==400000000 || hz==490000000 || hz==587000000;
}
static VOID Sample(const OP8_GPU_READING *r)
{
    static const ULONG cap[]={26,49,86,100};
    ULONGLONG now=KeQueryInterruptTime();
    env.log.frequency=r->frequency;
    if ((!r->low && !r->high) || r->load>100 || !BoardRate(r->frequency) ||
        !BoardRate(r->maximum) || r->frequency>r->maximum ||
        (env.bound && (r->high!=env.high || r->low!=env.low))) {
        ClearWindow(CapMismatch);return;
    }
    if (!Qualify() || !LimitCall(LimitInspect,0,0)) {ClearWindow(CapUnavailable);return;}
    ULONGLONG epoch=Op8BcmEpoch();
    if (!epoch || (env.sample && (epoch!=env.epoch || now<env.sample ||
        now-env.sample<400000ULL || now-env.sample>2200000ULL))) {
        ClearWindow(CapStale);return;
    }
    env.bound=TRUE;env.high=r->high;env.low=r->low;
    env.epoch=epoch;env.sample=now;env.log.samples++;
    ULONG band=CoolingBand();
    ULONG top=band>=3?0:band==2?1:band==1?2:3;
    while (top && cap[top]>env.log.windows) top--;
    while (top && (top==3?587000000ULL:top==2?490000000ULL:400000000ULL)>r->maximum) top--;
    if (env.row==3 && (now>=env.peak || top<3 || r->load<70)) {
        env.row=2;env.peak=0;env.up=env.down=0;
    }
    if (env.row>top) {env.row=top;env.up=env.down=0;env.peak=0;}
    if (r->load>=85 && env.row<top) {
        env.down=0;
        if (env.row<2) {
            if (++env.up>=2) {env.row++;env.up=0;}
        } else if (r->frequency==490000000 && now>=env.rest) {
            if (++env.up>=5) {
                env.peak=now+2500000ULL;env.rest=env.peak+10000000ULL;
                env.row=3;env.up=0;env.log.peaks++;
            }
        } else env.up=0;
    } else if (r->load<=35 && env.row) {
        env.up=0;
        if (++env.down>=3) {env.down=0;env.row--;}
    } else env.up=env.down=0;
    ULONG goal=band>=3?0:cap[env.row];
    env.log.reason=band>=3?CapThermal:band?CapWarm:env.row?CapLoad:CapIdle;
    ULONGLONG deadline=now+2400000ULL;
    if (env.row==3) deadline=min(deadline,env.peak);
    if (!PolicyAlive() || epoch!=Op8BcmEpoch() || CoolingBand()>band ||
        KeQueryInterruptTime()>=deadline || !LimitCall(LimitApply,goal,deadline))
        ClearWindow(CapLost);
    else if (!PolicyAlive() || epoch!=Op8BcmEpoch() || CoolingBand()>band)
        ClearWindow(CapLost);
}
static VOID EnvelopeIo(WDFQUEUE queue,WDFREQUEST request,size_t outBytes,size_t inBytes,ULONG code)
{
    OP8_GPU_READING in={0},*src;
    OP8_GPU_ENVELOPE *dst;
    NTSTATUS st=STATUS_INVALID_PARAMETER;
    ULONG_PTR written=0;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || outBytes!=sizeof(*dst) ||
        (code!=OP8_GPU_QUERY && code!=OP8_GPU_SAMPLE && code!=OP8_GPU_END)) goto done;
    if (code==OP8_GPU_SAMPLE) {
        if (inBytes!=sizeof(in) || WdfRequestRetrieveInputBuffer(request,sizeof(in),
            (PVOID *)&src,NULL)!=STATUS_SUCCESS) goto done;
        in=*src;
        if (in.version!=OP8_GPU_VER) goto done;
    } else if (inBytes) goto done;
    if (WdfRequestRetrieveOutputBuffer(request,sizeof(*dst),(PVOID *)&dst,NULL)!=STATUS_SUCCESS) goto done;
    st=STATUS_DEVICE_NOT_READY;
    if (!opened || !ExAcquireRundownProtection(&policyReads)) goto done;
    if (CurrentEnv(WdfIoQueueGetDevice(queue))) {
        EnvLock();
        env.log.awake=(ULONG)awake;
        if (code==OP8_GPU_END) ClearWindow(CapIdle);
        else if (code==OP8_GPU_QUERY) {
            if (!Qualify() || !LimitCall(LimitInspect,0,0)) {
                ClearWindow(CapUnavailable);
                env.log.connected=0;
            } else if (!env.managed) env.log.reason=CapIdle;
        } else Sample(&in);
        *dst=env.log;written=sizeof(*dst);st=STATUS_SUCCESS;
        EnvUnlock();
    }
    ExReleaseRundownProtection(&policyReads);
done:
    WdfRequestCompleteWithInformation(request,st,written);
}
static VOID EnvelopeClose(WDFFILEOBJECT file)
{
    if (!opened || !ExAcquireRundownProtection(&policyReads)) return;
    if (CurrentEnv(WdfFileObjectGetDevice(file))) {
        EnvLock();ClearWindow(CapIdle);env.bound=FALSE;EnvUnlock();
    }
    ExReleaseRundownProtection(&policyReads);
}
static VOID EnvelopeStop(VOID)
{
    if (env.ctl) {
        ClearWindow(CapLost);
        WdfObjectDelete(env.ctl);env.ctl=NULL;
    }
    if (env.bus) {ObDereferenceObject(env.bus);env.bus=NULL;}
}
static VOID EnvelopeStart(VOID)
{
    if (!g_Op8Features.GpuEnvelope || !g_Op8Features.EmbeddedGovernor ||
        status[4]!=STATUS_SUCCESS || (status[5]!=1 && status[5]!=2)) return;
    DECLARE_CONST_UNICODE_STRING(acl,L"D:P(A;;GA;;;SY)(A;;GA;;;BA)");
    DECLARE_CONST_UNICODE_STRING(name,L"\\Device\\IN2010GpuLoad");
    DECLARE_CONST_UNICODE_STRING(link,L"\\DosDevices\\Global\\Op8GpuLoad");
    RtlZeroMemory(&env,sizeof(env));KeInitializeMutex(&env.serial,0);
    env.log.version=OP8_GPU_VER;env.log.reason=CapUnavailable;
    env.log.requested=env.log.windows=env.log.effective=MAXULONG;
    env.bus=Op8LimitLink();
    if (!env.bus) return;
    PWDFDEVICE_INIT init=WdfControlDeviceInitAllocate(g_Driver,&acl);
    if (!init) goto fail;
    WdfDeviceInitSetExclusive(init,TRUE);
    WdfDeviceInitSetIoType(init,WdfDeviceIoBuffered);
    WdfDeviceInitSetDeviceType(init,FILE_DEVICE_UNKNOWN);
    WdfDeviceInitSetCharacteristics(init,FILE_DEVICE_SECURE_OPEN,TRUE);
    WDF_FILEOBJECT_CONFIG files;
    WDF_FILEOBJECT_CONFIG_INIT(&files,NULL,NULL,EnvelopeClose);
    WdfDeviceInitSetFileObjectConfig(init,&files,WDF_NO_OBJECT_ATTRIBUTES);
    if (!NT_SUCCESS(WdfDeviceInitAssignName(init,&name))) goto fail;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);attr.ExecutionLevel=WdfExecutionLevelPassive;
    attr.SynchronizationScope=WdfSynchronizationScopeNone;
    if (!NT_SUCCESS(WdfDeviceCreate(&init,&attr,&env.ctl))) goto fail;
    WDF_IO_QUEUE_CONFIG q;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&q,WdfIoQueueDispatchSequential);
    q.PowerManaged=WdfFalse;q.EvtIoDeviceControl=EnvelopeIo;
    if (!NT_SUCCESS(WdfIoQueueCreate(env.ctl,&q,WDF_NO_OBJECT_ATTRIBUTES,WDF_NO_HANDLE)) ||
        !NT_SUCCESS(WdfDeviceCreateSymbolicLink(env.ctl,&link))) goto fail;
    WdfControlFinishInitializing(env.ctl);return;
fail:
    if (init) WdfDeviceInitFree(init);
    EnvelopeStop();
}
static VOID EnvelopePause(VOID)
{
    InterlockedExchange64(&gpuEdge,0);
    if (env.ctl && opened && ExAcquireRundownProtection(&policyReads)) {
        EnvLock();ClearWindow(CapLost);env.selected=FALSE;EnvUnlock();
        ExReleaseRundownProtection(&policyReads);
    }
}
static VOID EnvelopeSave(WDFKEY key)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !opened || !ExAcquireRundownProtection(&policyReads)) return;
    if (CurrentEnv(env.ctl)) {
        EnvLock();OP8_GPU_ENVELOPE snap=env.log;EnvUnlock();
        PutBinary(key,L"Status_GpuEnvelopeV1",&snap,sizeof(snap));
    }
    ExReleaseRundownProtection(&policyReads);
}
