/* SPDX-License-Identifier: MIT
 *  One firmware-selected control plane per boot.
 * Native QCDX remains the only HFI writer. Windows owns its thermal
 * interface. We grant only a PMCL ceiling, never an observed clock.
 */
#include "op8pep.h"
#include "Op8Fabric.h"
#include "Op8Bandwidth.h"

enum { Native587=0x4e470701u, OwnerLab=0x4c470701u };
static volatile LONG mode,opened;
static EX_RUNDOWN_REF policyReads;
static WDFDEVICE device;
static ULONG status[10]={1};
static WDFWORKITEM cooling;
static volatile LONG awake,queued,lastBand=-1,sent,dropped,source,lastCode;
static EVT_WDF_WORKITEM ThermalWorker;
static NTSTATUS IntegerResult(UCHAR *buf,ULONG bytes,ULONG *out)
{
    OP8_ARGS it;ULONG count=0;
    if (Op8ArgsBegin(buf,bytes,&it,&count)!=STATUS_SUCCESS || count!=1)
        return STATUS_DATA_ERROR;
    const ACPI_METHOD_ARGUMENT UNALIGNED *a=Op8ArgsNext(&it);
    if (!a || it.Cur!=it.End || it.End!=buf+bytes || a->Type!=ACPI_METHOD_ARGUMENT_INTEGER ||
        (a->DataLength!=4 && a->DataLength!=8)) return STATUS_DATA_ERROR;
    ULONG64 val=0;
    RtlCopyMemory(&val,(const VOID *)a->Data,a->DataLength);
    if (val>MAXULONG) return STATUS_INTEGER_OVERFLOW;
    *out=(ULONG)val;
    return STATUS_SUCCESS;
}
static NTSTATUS Select(WDFDEVICE d,ULONG arg,ULONG *value)
{
    ACPI_EVAL_INPUT_BUFFER_SIMPLE_INTEGER_V1_EX in={0};
    WDF_MEMORY_DESCRIPTOR input,output;
    WDF_REQUEST_SEND_OPTIONS options;
    UCHAR buf[96]={0};
    ULONG_PTR n=0;
    in.Signature=ACPI_EVAL_INPUT_BUFFER_SIMPLE_INTEGER_SIGNATURE_V1_EX;
    RtlCopyMemory(in.MethodName,"GSEL",4);
    in.IntegerArgument=arg;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&input,&in,sizeof(in));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&output,buf,sizeof(buf));
    WDF_REQUEST_SEND_OPTIONS_INIT(&options,
        WDF_REQUEST_SEND_OPTION_IGNORE_TARGET_STATE|WDF_REQUEST_SEND_OPTION_TIMEOUT);
    options.Timeout=WDF_REL_TIMEOUT_IN_SEC(2);
    NTSTATUS s=WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(d),NULL,
        IOCTL_ACPI_EVAL_METHOD_EX,&input,&output,&options,&n);
    if (s!=STATUS_SUCCESS) return s;
    return n>sizeof(buf)?STATUS_DATA_ERROR:IntegerResult(buf,(ULONG)n,value);
}
BOOLEAN Op8CooperativeHfi(VOID)
{
    return InterlockedCompareExchange(&mode,0,0)==OwnerLab;
}
BOOLEAN Op8NativeDcvs(VOID)
{
    return InterlockedCompareExchange(&mode,0,0)==Native587;
}
#include "PEP_GpuEnvelope.inc"
/* Fresh TSENS edges expedite the OS
 * passive cooling loop. Only ACPI reads feed temperature to Windows.
 * Never perform an ACPI IOCTL while the governor holds its own mutex. */
VOID Op8GpuPolicyD0(BOOLEAN active)
{
    InterlockedExchange(&awake,active?1:0);
    InterlockedExchange(&lastBand,-1);
    if (!active && cooling) WdfWorkItemFlush(cooling);
    if (!active) EnvelopePause();
}
VOID Op8GpuThermalEdge(LONG hottest,BOOLEAN valid,BOOLEAN direct)
{
    if (!Op8NativeDcvs() || !awake || !opened || KeGetCurrentIrql()>DISPATCH_LEVEL ||
        !ExAcquireRundownProtection(&policyReads)) return;
    if (cooling && opened && awake && !Op8FabricFrozen()) {
        LONG band=!valid?4:hottest>=700?3:hottest>=650?2:hottest>=600?1:0;
        InterlockedExchange64(&gpuEdge,direct?(LONG64)((KeQueryInterruptTime()/10000)<<8)|band:0);
        LONG prior=InterlockedExchange(&lastBand,band);
        InterlockedExchange(&source,direct?2:1);
        if (prior!=band && !InterlockedExchange(&queued,1)) WdfWorkItemEnqueue(cooling);
    }
    ExReleaseRundownProtection(&policyReads);
}
static VOID ThermalWorker(WDFWORKITEM item)
{
    UNREFERENCED_PARAMETER(item);
    InterlockedExchange(&queued,0);
    if (!opened || !ExAcquireRundownProtection(&policyReads)) return;
    NTSTATUS st=STATUS_DEVICE_NOT_READY;
    if (awake && opened && device==g_Op8PublishedDevice && !Op8FabricFrozen()) {
        ThermalLimit();
        ULONG state=0;
        st=Select(device,0x80,&state);
        if (st==STATUS_SUCCESS && state>3) st=STATUS_DATA_ERROR;
    }
    InterlockedExchange(&lastCode,st);
    if (st==STATUS_SUCCESS) InterlockedIncrement(&sent);
    else InterlockedIncrement(&dropped);
    ExReleaseRundownProtection(&policyReads);
}
VOID Op8GpuPolicyStart(WDFDEVICE d)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !d || d!=g_Op8PublishedDevice) return;
    UCHAR buf[96]={0};
    ULONG bytes=0,id=0;
    NTSTATUS s=Op8AcpiEvaluate(d,'DMPG',buf,sizeof(buf),&bytes);
    if (s==STATUS_SUCCESS)
        s=bytes>sizeof(buf)?STATUS_DATA_ERROR:IntegerResult(buf,bytes,&id);
    RtlZeroMemory(status,sizeof(status));status[0]=1;
    status[1]=(ULONG)s;status[2]=id;
    ExInitializeRundownProtection(&policyReads);device=d;
    InterlockedExchange(&opened,1);
    if (s!=STATUS_SUCCESS || (id!=Native587 && id!=OwnerLab)) return;
    if (InterlockedCompareExchange(&mode,(LONG)id,0)) return;
    if (id!=Native587) return;
    WDF_WORKITEM_CONFIG work;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_WORKITEM_CONFIG_INIT(&work,ThermalWorker);
    work.AutomaticSerialization=FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject=d;
    NTSTATUS worker=WdfWorkItemCreate(&work,&attr,&cooling);
    if (worker!=STATUS_SUCCESS) {status[4]=(ULONG)worker;return;}
    /* The native BDS publishes this identity only after board validation.
     * Both full and reduced PMCL tables keep the 305 MHz starting row.
     * A refused or missing request leaves the existing upper bound intact. */
    ULONG grant=0;
    if (g_Op8Features.NativeGpu && g_Op8Features.DynamicBcm) grant|=1;
    if (g_Op8Features.AcceptDevices && g_Op8Registered && !g_Op8KernelMissing &&
        g_Op8GpuSchema==OP8_GPU_SCHEMA_VALID) grant|=2;
    if (Op8MmuPrepared()) grant|=4;
    if (Op8FabricGpuReady()) grant|=8;
    if (Op8BandwidthReady()) grant|=16;
    status[3]=grant;
    if (grant!=31) {status[4]=STATUS_DEVICE_NOT_READY;return;}
    status[4]=(ULONG)Select(d,Native587,&status[5]);
    EnvelopeStart();
}
VOID Op8GpuPolicyStop(WDFDEVICE d)
{
    if (device==d && InterlockedExchange(&opened,0)) {
        InterlockedExchange(&awake,0);
        ExWaitForRundownProtectionRelease(&policyReads);
        if (cooling) WdfWorkItemFlush(cooling);
        EnvelopeStop();
        cooling=NULL;device=NULL;
        InterlockedExchange(&mode,0);
    }
}
VOID Op8GpuPolicySave(WDFKEY key)
{
    ULONG copy[RTL_NUMBER_OF(status)];
    RtlCopyMemory(copy,status,sizeof(copy));
    copy[6]=STATUS_NOT_SUPPORTED;
    if (Op8NativeDcvs() && KeGetCurrentIrql()==PASSIVE_LEVEL &&
        InterlockedCompareExchange(&opened,0,0) && ExAcquireRundownProtection(&policyReads)) {
        if (device==g_Op8PublishedDevice) copy[6]=(ULONG)Select(device,0,&copy[7]);
        ExReleaseRundownProtection(&policyReads);
    }
    copy[8]=Op8BcmDynamicPublished();
    copy[9]=Op8CooperativeHfi();
    PutBinary(key,L"Status_GpuPolicyV1",copy,sizeof(copy));
    ULONG notify[7]={1,(ULONG)awake,(ULONG)source,(ULONG)lastBand,(ULONG)sent,(ULONG)dropped,(ULONG)lastCode};
    PutBinary(key,L"Status_GpuThermalV1",notify,sizeof(notify));
    EnvelopeSave(key);
}
