/* SPDX-License-Identifier: MIT
 *  Combine a boot-specific PDC route with
 * live KMDF wake policy and actual IRQ ownership at PonWake. Never map
 * a PMIC or assert control of PDC sequencer triggers from this evidence.
 */
#include "op8pep.h"
#include "Op8Fabric.h"
#include "Op8Island.h"
#include "Op8WakeChannel.h"

static struct {
    PCALLBACK_OBJECT event;
    PVOID listener;
    volatile LONG live;
    volatile LONG64 sequence;
    ULONG fw[6];
    NTSTATUS status;
    volatile LONG arms,trips,revoked;
} key;

static BOOLEAN ReadRoute(WDFDEVICE device)
{
    UCHAR buf[96]={0};
    ULONG got=0,count=0;
    OP8_ARGS args;
    key.status=Op8AcpiEvaluate(device,'1VWP',buf,sizeof(buf),&got);
    if (key.status!=STATUS_SUCCESS) return FALSE;
    key.status=STATUS_DATA_ERROR;
    if (got>sizeof(buf) || Op8ArgsBegin(buf,got,&args,&count)!=STATUS_SUCCESS || count!=1) return FALSE;
    const ACPI_METHOD_ARGUMENT UNALIGNED *a=Op8ArgsNext(&args);
    if (!a || a->Type!=ACPI_METHOD_ARGUMENT_BUFFER || a->DataLength!=sizeof(key.fw) ||
        args.Cur!=args.End || args.End!=buf+got) return FALSE;
    RtlCopyMemory(key.fw,(const VOID *)a->Data,sizeof(key.fw));
    return key.fw[0]==1 && key.fw[1]==513 && key.fw[2]==13 && key.fw[3]==4 &&
           key.fw[4]==2 && key.fw[5]==0xc6d0000;
}
static ULONG64 Snapshot(VOID)
{
    return (ULONG64)InterlockedCompareExchange64(&key.sequence,0,0);
}
static VOID KeyEvent(PVOID context,PVOID tag,PVOID arg)
{
    UNREFERENCED_PARAMETER(context);
    if ((ULONG_PTR)tag!=OP8_PON_MAGIC || KeGetCurrentIrql()>DISPATCH_LEVEL) return;
    ULONG flags=(ULONG_PTR)arg<32?(ULONG)(ULONG_PTR)arg:PonTripped;
    ULONG64 old=Snapshot(),next;
    for (;;) {
        if ((old&0xff)==flags && !(flags&PonTripped)) return;
        if ((old>>8)==(MAXULONGLONG>>8)) {
            InterlockedExchange(&key.live,0);
            Op8StorageChanged();
            return;
        }
        next=(((old>>8)+1)<<8)|flags;
        ULONG64 seen=(ULONG64)InterlockedCompareExchange64(&key.sequence,(LONG64)next,(LONG64)old);
        if (seen==old) break;
        old=seen;
    }
    if (flags==PonRequired) InterlockedIncrement(&key.arms);
    if (flags&PonTripped) InterlockedIncrement(&key.trips);
    if ((old&0xff)==PonRequired && flags!=PonRequired) InterlockedIncrement(&key.revoked);
    /* May be called with the key driver's spin lock held. No registry,
     * policy callback, ACPI evaluation, MMIO or synchronous wait here. */
    Op8StorageChanged();
}
VOID Op8KeyStart(WDFDEVICE device)
{
    key.status=STATUS_NOT_SUPPORTED;
    if (!g_Op8Features.WakeGuard || !device || device!=g_Op8PublishedDevice ||
        key.event || !ReadRoute(device)) return;
    key.status=STATUS_DEVICE_NOT_READY;
    key.event=Op8KeyChannel(OP8_PON_EVENT);
    if (!key.event) return;
    key.listener=ExRegisterCallback(key.event,KeyEvent,NULL);
    if (!key.listener) {
        ObDereferenceObject(key.event);key.event=NULL;
        key.status=STATUS_OBJECT_NAME_COLLISION;
        return;
    }
    InterlockedExchange(&key.live,1);
    /* Handle either load order. An absent subscriber reports no state. */
    PCALLBACK_OBJECT request=Op8KeyChannel(OP8_PON_PROBE);
    if (request) {
        ExNotifyCallback(request,(PVOID)(ULONG_PTR)OP8_PON_MAGIC,NULL);
        ObDereferenceObject(request);
    }
    key.status=STATUS_SUCCESS;
}
VOID Op8KeyStop(VOID)
{
    InterlockedExchange(&key.live,0);
    if (key.listener) {ExUnregisterCallback(key.listener);key.listener=NULL;}
    if (key.event) {ObDereferenceObject(key.event);key.event=NULL;}
    InterlockedExchange64(&key.sequence,0);
}
ULONG64 Op8KeyToken(VOID)
{
    ULONG64 word=Snapshot();
    return (word&0xff)==PonRequired && InterlockedCompareExchange(&key.live,0,0)?word:0;
}
VOID Op8KeyReport(ULONG *out)
{
    ULONG64 word=Snapshot();
    ULONG data[]={1,g_Op8Features.WakeGuard,(ULONG)key.status,key.live!=0,
        (ULONG)(word&0xff),(ULONG)(word>>8),(ULONG)(word>>40),
        (ULONG)key.arms,(ULONG)key.trips,(ULONG)key.revoked};
    RtlCopyMemory(out,data,sizeof(data));
    RtlCopyMemory(out+RTL_NUMBER_OF(data),key.fw,sizeof(key.fw));
}
