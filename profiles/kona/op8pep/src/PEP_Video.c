/* SPDX-License-Identifier: MIT
 *  op8venus owns the video PLL. op8pep
 * owns the active RPMh slot and the apps SMMU reservation. Neither
 * dereferences a buffer supplied by the other after ExNotifyCallback.
 */
/* needs the documented kernel handle API. */
#ifdef OP8_VCM_RATE_V2
#include <ntifs.h>
#endif
#include "op8pep.h"
#include "Op8Fabric.h"
#include "Op8Island.h"
#include "Op8VideoPower.h"
static struct {
    KMUTEX lock;
    PCALLBACK_OBJECT channel;
    PVOID subscription;
    PKTHREAD thread;
    ULONG64 serial,lease;
    ULONG stage[10],width,height,rate,opens,closes,declined,thermal,abandoned;
    NTSTATUS last;
    BOOLEAN loaded,quarantined,stopped;
    ULONG confirmed;
} media;
static CALLBACK_FUNCTION VideoRequest;
#ifdef OP8_VCM_RATE_V2
/* Separate kernel channel, never treat VCLK zeros
 * as firmware evidence. VCM validates its actual powered route at open. */
#include "Op8VcmRate.h"
static CALLBACK_FUNCTION VcmRequest;
/* the subscription survived but the last
 * handle closed before the decoder could find the callback by name.
 * Keep a kernel handle only while this provider is published. */
static HANDLE vcmNameHandle;
static NTSTATUS HoldVcmName(PCALLBACK_OBJECT channel,PUNICODE_STRING name)
{
    HANDLE handle=NULL;
    NTSTATUS st=ObOpenObjectByPointer(channel,OBJ_KERNEL_HANDLE,NULL,DELETE,NULL,KernelMode,&handle);
    if (!NT_SUCCESS(st)) return st;
    /* The handle now keeps the name alive. No permanent object after removal. */
    st=ZwMakeTemporaryObject(handle);
    if (NT_SUCCESS(st)) {
        OBJECT_ATTRIBUTES attr;
        PCALLBACK_OBJECT reopened=NULL;
        InitializeObjectAttributes(&attr,name,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,NULL,NULL);
        st=ExCreateCallback(&reopened,&attr,FALSE,FALSE);
        if (NT_SUCCESS(st)) {
            if (reopened!=channel) st=STATUS_OBJECT_TYPE_MISMATCH;
            ObDereferenceObject(reopened);
        }
    }
    if (!NT_SUCCESS(st)) {ZwClose(handle);return st;}
    vcmNameHandle=handle;
    return STATUS_SUCCESS;
}
static VOID ReleaseVcmName(VOID)
{
    if (vcmNameHandle) {
        ZwClose(vcmNameHandle);
        vcmNameHandle=NULL;
    }
}
#endif
static BOOLEAN Handoff(WDFDEVICE device)
{
    UCHAR buf[128]={0};
    ULONG got=0,n=0;
    OP8_ARGS it;
    if (Op8AcpiEvaluate(device,'KLCV',buf,sizeof(buf),&got)!=STATUS_SUCCESS ||
        got>sizeof(buf) || Op8ArgsBegin(buf,got,&it,&n)!=STATUS_SUCCESS || n!=1) return FALSE;
    const ACPI_METHOD_ARGUMENT UNALIGNED *a=Op8ArgsNext(&it);
    if (!a || a->Type!=ACPI_METHOD_ARGUMENT_BUFFER || a->DataLength!=sizeof(media.stage) ||
        it.Cur!=it.End || it.End!=buf+got) return FALSE;
    ULONG *t=media.stage;
    RtlCopyMemory(t,(const VOID *)a->Data,sizeof(media.stage));
    return t[0]==1 && t[1]==720000000 && (t[2]&3)==1 && (t[3]&3)==2 &&
        !(t[4]&0x80000001u) && (t[5]&0x371fu)==0x101 && (t[6]&3)==3 &&
        (t[7]&0x80000002u)==0x80000002u && t[8]==15 && t[9]==8;
}
VOID Op8VideoInit(VOID)
{
    KeInitializeMutex(&media.lock,0);
    media.last=STATUS_NOT_SUPPORTED;
}
VOID Op8VideoStart(WDFDEVICE device)
{
    if (!g_Op8Features.VideoRate || !device || device!=g_Op8PublishedDevice) return;
    BOOLEAN fw=Handoff(device);
#ifdef OP8_VCM_RATE_V2
    BOOLEAN direct=g_Op8Features.NativeGpu && g_Op8Features.EmbeddedGovernor &&
        g_Op8Features.SmmuVotes && g_Op8Features.FabricVotes && !g_Op8Features.ExitFence &&
        !g_Op8Features.TcuRetention && !g_Op8Features.DmaGuard && !g_Op8Features.SleepTcs &&
        !g_Op8Features.MediaBcm && !g_Op8Features.RetainedLpi;
#else
    BOOLEAN direct=FALSE;
#endif
    if (!direct && (!fw || !Op8FabricMediaReady())) return;
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attr;
    PCALLBACK_FUNCTION client=VideoRequest;
    RtlInitUnicodeString(&name,OP8_VIDEO_CHANNEL);
#ifdef OP8_VCM_RATE_V2
    if (direct){RtlInitUnicodeString(&name,OP8_VCM_CHANNEL);client=VcmRequest;}
#endif
    InitializeObjectAttributes(&attr,&name,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,NULL,NULL);
#ifdef OP8_VCM_RATE_V2
    /* ExCreateCallback itself does not return an open object handle. */
    if (direct) attr.Attributes|=OBJ_PERMANENT;
#endif
    if (media.lease || media.quarantined || media.channel) return;
    media.stopped=FALSE;
    media.last=ExCreateCallback(&media.channel,&attr,TRUE,FALSE);
    if (media.last!=STATUS_SUCCESS) return;
#ifdef OP8_VCM_RATE_V2
    if (direct) {
        media.last=HoldVcmName(media.channel,&name);
        if (media.last!=STATUS_SUCCESS) {
            ObDereferenceObject(media.channel);media.channel=NULL;
            return;
        }
    }
#endif
    media.subscription=ExRegisterCallback(media.channel,client,NULL);
    if (!media.subscription) {
#ifdef OP8_VCM_RATE_V2
        ReleaseVcmName();
#endif
        ObDereferenceObject(media.channel);media.channel=NULL;
        media.last=STATUS_INSUFFICIENT_RESOURCES;
    }
}
static BOOLEAN VoteRate(ULONG rate)
{
    /* MX is the PLL rail. MMCX is the shared MVS root rail.
     * The physical shared floor may exceed either client's vote. */
    switch (rate) {
    case 240:return Op8FabricVote(RailVideo,0,128,64);
    case 338:return Op8FabricVote(RailVideo,0,128,128);
    case 366:return Op8FabricVote(RailVideo,0,192,192);
    case 444:return Op8FabricVote(RailVideo,0,192,256);
    default:return FALSE;
    }
}
static ULONG Limit(VOID)
{
    Op8ThermalRecord t={0};
    Op8IslandThermal(&t);
    if (t.veto || t.sensor.deciC>=650 || Op8DisplayDark()) return 240;
    if (t.sensor.deciC>=600) return 338;
    return g_Op8Features.VideoRate;
}
static NTSTATUS Quarantine(VOID)
{
    media.abandoned++;media.quarantined=TRUE;
    return STATUS_DEVICE_HARDWARE_ERROR;
}
#ifdef OP8_VCM_RATE_V2
#include "PEP_VcmRate.inc"
#endif
static NTSTATUS Vote(OP8_VIDEO_POWER *p)
{
    if (media.stopped || media.quarantined || !g_Op8PublishedDevice)
        return STATUS_DEVICE_NOT_READY;
    if (p->operation==VcAcquire) {
        if (media.lease || p->lease || media.serial==MAXULONGLONG || !p->width || !p->height ||
            p->width>4096 || p->height>4096 || (ULONG64)p->width*p->height>4096ULL*2304 ||
            !Op8FabricMediaReady() || Op8SmmcState()!=OP8_SMMC_ACCEPTED ||
            !Op8MmuVideoPin(TRUE)) return STATUS_DEVICE_BUSY;
        /* The board's pil-venus proxy peak
         * travels VIDEO0 -> SF -> LLCC -> EBI. It is not a measured
         * bitrate. Retain it until the real decoder has stopped DMA. */
        if (g_Op8Features.MediaBcm && !Op8MediaBandwidth(TrafficPil,0,304000000ULL)) {
            if (!Op8FabricMediaReady() || !Op8MmuVideoPin(FALSE)) return Quarantine();
            return STATUS_DEVICE_NOT_READY;
        }
        if (!VoteRate(240)) {
            if (!Op8FabricVote(RailVideo,0,0,0)) return Quarantine();
            if (g_Op8Features.MediaBcm && !Op8MediaBandwidth(TrafficPil,0,0)) return Quarantine();
            if (!Op8MmuVideoPin(FALSE)) return Quarantine();
            return STATUS_DEVICE_NOT_READY;
        }
        media.thread=KeGetCurrentThread();
        media.width=p->width;media.height=p->height;media.loaded=FALSE;
        media.opens++;media.confirmed=0;media.rate=p->rate=240;
        media.lease=p->lease=++media.serial;
        return STATUS_SUCCESS;
    }
    if (!p->lease || p->lease!=media.lease || KeGetCurrentThread()!=media.thread)
        return STATUS_INVALID_DEVICE_STATE;
    if (p->operation==VcQuarantine) return Quarantine();
    /* Refuse new submissions and preserve
     * the floor on MMU0 generation loss, including the teardown edge. */
    if (!Op8MmuVideoReady()) return Quarantine();
    if (p->operation==VcCheck) return Op8FabricMediaReady()?STATUS_SUCCESS:STATUS_DEVICE_NOT_READY;
    if (p->operation==VcRelease) {
        /* The decoder returns 240 only after readback or if no change
         * was made. The PAS owner must have released the engine first. */
        if (p->rate!=240 || !Op8FabricVote(RailVideo,0,0,0) ||
            (g_Op8Features.MediaBcm && !Op8MediaBandwidth(TrafficPil,0,0)) || !Op8MmuVideoPin(FALSE))
            return Quarantine();
        media.closes++;media.confirmed=0;media.thread=NULL;media.rate=0;media.lease=0;media.loaded=FALSE;
        return STATUS_SUCCESS;
    }
    if (p->operation==VcLoaded && !media.loaded && p->rate==240) {
        ULONG64 pixels=(ULONG64)media.width*media.height;
        /* Per-session policy, not a per-frame clock switch. */
        ULONG request=pixels>2560ULL*1440?444:pixels>1920ULL*1080?366:
            pixels>1280ULL*720?338:240;
        ULONG limit=Limit();
        if (request>g_Op8Features.VideoRate) request=g_Op8Features.VideoRate;
        if (request>limit) request=limit;
        if (request>240 && !VoteRate(request)) {
            if (!VoteRate(240) || !Op8FabricMediaReady()) return Quarantine();
            request=240;
        }
        media.loaded=TRUE;
        p->rate=media.rate=request;
        return STATUS_SUCCESS;
    }
    if (p->operation==VcBaseline && media.loaded && !media.confirmed && p->rate==240) {
        if (!VoteRate(240)) return Quarantine();
        media.rate=240;
        return STATUS_SUCCESS;
    }
    /* A granted floor alone does not say
     * that the decoder actually selected the matching divider. */
    if ((p->operation==VcFrame || p->operation==VcConfirmed) && media.loaded &&
        media.rate==p->rate && Op8VideoPinned()) {
        if (Op8FabricFrozen() || !Op8FabricMediaReady()) return STATUS_DEVICE_NOT_READY;
        if (media.rate>Limit()) {media.thermal++;return STATUS_DEVICE_BUSY;}
        if (p->operation==VcConfirmed) media.confirmed=media.rate;
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_DEVICE_STATE;
}
static VOID VideoRequest(PVOID ctx,PVOID tag,PVOID data)
{
    UNREFERENCED_PARAMETER(ctx);
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || (ULONG_PTR)tag!=OP8_VIDEO_TAG || !data) return;
    OP8_VIDEO_POWER *p=data;
    if (p->size!=sizeof(*p)) return;
    KeWaitForSingleObject(&media.lock,Executive,KernelMode,FALSE,NULL);
    p->status=media.last=Vote(p);
    if (p->status!=STATUS_SUCCESS) media.declined++;
    KeReleaseMutex(&media.lock,FALSE);
}
VOID Op8VideoStop(VOID)
{
    if (media.subscription) {ExUnregisterCallback(media.subscription);media.subscription=NULL;}
    KeWaitForSingleObject(&media.lock,Executive,KernelMode,FALSE,NULL);
    media.stopped=TRUE;
    if (media.lease && !media.quarantined) (void)Quarantine();
    KeReleaseMutex(&media.lock,FALSE);
#ifdef OP8_VCM_RATE_V2
    ReleaseVcmName();
#endif
    if (media.channel) {ObDereferenceObject(media.channel);media.channel=NULL;}
}
VOID Op8VideoReport(ULONG *out)
{
    KeWaitForSingleObject(&media.lock,Executive,KernelMode,FALSE,NULL);
    ULONG words[15]={1,!!media.subscription,g_Op8Features.VideoRate,media.stage[0],
        (ULONG)media.last,media.opens,media.closes,media.declined,media.abandoned,
        media.rate,media.thermal,!!media.lease,media.loaded,media.quarantined,media.confirmed};
    RtlCopyMemory(out,words,sizeof(words));
    KeReleaseMutex(&media.lock,FALSE);
}
