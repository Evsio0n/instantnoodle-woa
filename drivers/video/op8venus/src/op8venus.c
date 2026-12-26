/* SPDX-License-Identifier: GPL-2.0-only */
/* Legacy device for a single file-owned decoder. No ISR or parallel requests.
   OPEN starts the decoder thread. DECODE waits for NV12 output. CLOSE and
   cleanup wait for teardown. Parameters\Trace enables per-session registry
   writes. DriverEntry writes ResultBytes on load. */
#include "venus.h"
#include "op8venus.h"
#include "platform.h"
#include "hfi.h"
#include "session.h"
#include "common/venus_ioctl.h"
#include "stream.h"

static HANDLE ParametersKey;

static NTSTATUS WriteValue(PCWSTR name, ULONG type, const VOID *data, ULONG bytes)
{
    UNICODE_STRING value;
    RtlInitUnicodeString(&value, name);
    return ZwSetValueKey(ParametersKey, &value, 0, type, (PVOID)data, bytes);
}

static ULONG ReadOption(PCWSTR name)
{
    UNICODE_STRING value;
    UCHAR buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    ULONG got = 0;
    RtlInitUnicodeString(&value, name);
    PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)buffer;
    if (!NT_SUCCESS(ZwQueryValueKey(ParametersKey, &value, KeyValuePartialInformation, info, sizeof(buffer), &got)) ||
        info->Type != REG_DWORD || info->DataLength != sizeof(ULONG))
        return 0;
    return *(ULONG *)info->Data;
}

/* Keep the stage in memory even when registry tracing is disabled. */
static BOOLEAN Trace;

void SetResultProgress(VD4_RESULT *r, ULONG stage, BOOLEAN flush)
{
    r->Stage = stage;
    if (!flush || !Trace)
        return;
    WriteValue(L"Progress", REG_DWORD, &stage, sizeof(stage));
    WriteValue(L"Partial", REG_BINARY, r, sizeof(*r));
    ZwFlushKey(ParametersKey);
}

/* S.Lock serializes the IOCTLs and cleanup. The worker waits without it. */
static struct {
    PDRIVER_OBJECT Driver;
    PDEVICE_OBJECT Device;
    KEVENT Lock; /* synchronization event used as a lock */
    KEVENT Ready, Work, Done;
    PFILE_OBJECT Owner;
    PKTHREAD Thread;
    ULONG Codec, Width, Height, InputMax;
    BOOLEAN Opened; /* the session took its first wait: OPEN succeeded */
    volatile LONG Closing;
    BOOLEAN Leaked; /* the firmware could not be stopped: its memory stays, no further decoder in this boot */
    ULONG StartUs;
    SRV_REQ Req;
} S;

static CTX Context; /* one decoder; too big for the kernel stack with the output ring */

SRV_REQ *SrvNext(CTX *c)
{
    if (!S.Opened) {
        S.InputMax = c->inputSize;
        S.StartUs = c->r->ReadyUs = Since(c);
        S.Opened = TRUE;
        KeSetEvent(&S.Ready, IO_NO_INCREMENT, FALSE);
    }
    KeWaitForSingleObject(&S.Work, Executive, KernelMode, FALSE, NULL);
    return InterlockedCompareExchange(&S.Closing, 0, 0) ? NULL : &S.Req;
}

void SrvDone(CTX *c, SRV_REQ *q, NTSTATUS status)
{
    UNREFERENCED_PARAMETER(c);
    q->status = status;
    KeSetEvent(&S.Done, IO_VIDEO_INCREMENT, FALSE);
}

static KSTART_ROUTINE Decoder;

static VOID Decoder(PVOID context)
{
    VD4_RESULT *r = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(VD4_RESULT), 'rdV8');
    UNREFERENCED_PARAMETER(context);
    if (r) {
        CTX *const c = &Context;
        ULONG64 ctr;
        RtlZeroMemory(c, sizeof(*c));
        c->r = r;
        c->t0 = NowUs();
        c->deadline = MAIN_DEADLINE_US;
        __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
        c->cacheLine = 4u << ((ctr >> 16) & 15); /* DminLine */
        r->CacheLine = c->cacheLine;
        r->Magic = VD4_MAGIC;
        r->Version = VD4_VERSION;
        r->Bytes = sizeof(*r);
        Trace = ReadOption(L"Trace") == 1;
        r->FwDebugMask = DEFAULT_FW_DEBUG;
        r->DrainAddr = 0xdeadb000u;
        r->QueryStatus = r->CbStatus = r->PowerOn = r->Activate = r->Back = r->Unback = STATUS_NOT_SUPPORTED;
        r->Unreserve = r->Deactivate = r->Deassoc = r->Free = r->PowerOff = r->MapStatus = STATUS_NOT_SUPPORTED;
        r->PilList = r->PilOpen = r->PilLoad = r->PilAuth = r->PilUnload = r->PilClose = STATUS_NOT_SUPPORTED;
        r->BufBack = r->BufUnback = r->BufUnreserve = r->BufMapStatus = r->PictureWrite = STATUS_NOT_SUPPORTED;
        r->PicBack = r->PicMapStatus = r->PicUnback = r->PicUnreserve = STATUS_NOT_SUPPORTED;
        c->codedWidth = r->StreamWidth = S.Width;
        c->codedHeight = r->StreamHeight = S.Height;
        c->codec = r->Codec = S.Codec;
        c->arenaBytes = PlanBytes(S.Codec, S.Width, S.Height) - PlanPictures(S.Codec, S.Width, S.Height) +
                        0x10000;                         /* rounding of both plans */
        r->TimerRes = ExSetTimerResolution(10000, TRUE); /* 1 ms: WaitForEvents() and the waits sleep 1 ms at a time */
        ULONG k = StepBegin(c, VD4_STEP_GATE, TRUE);
        PowerGate(r);
        StepEnd(c, k, r->GateOk ? 0 : VD4_ST_FAILED, r->GateMask);
        r->Status = Probe(S.Driver, c);
        ExSetTimerResolution(0, FALSE);
        if (r->Leaked)
            S.Leaked = TRUE;
        r->WorkerUs = Since(c);
        SetProgress(c, VD4_STEP_DONE, FALSE);
        if (Trace) {
            WriteValue(L"Result", REG_BINARY, r, sizeof(*r)); /* most recent decoder record */
            ZwFlushKey(ParametersKey);
        }
        if (!r->Leaked)
            ExFreePool(r);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static void Enter(void)
{
    KeEnterCriticalRegion();
    KeWaitForSingleObject(&S.Lock, Executive, KernelMode, FALSE, NULL);
}

static void Leave(void)
{
    KeSetEvent(&S.Lock, IO_NO_INCREMENT, FALSE);
    KeLeaveCriticalRegion();
}

/* Under the lock: end the decoder of `file` (any owner when NULL) and wait until its thread is gone. */
static void StopSession(PFILE_OBJECT file)
{
    if (!S.Thread || (file && S.Owner != file))
        return;
    InterlockedExchange(&S.Closing, 1);
    KeSetEvent(&S.Work, IO_NO_INCREMENT, FALSE);
    KeWaitForSingleObject(S.Thread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(S.Thread);
    S.Thread = NULL;
    S.Owner = NULL;
}

/* Wait for `event` or for the decoder thread to end. TRUE = the event. */
static BOOLEAN WaitOrGone(PKEVENT event)
{
    PVOID objects[2] = {event, S.Thread};
    return KeWaitForMultipleObjects(2, objects, WaitAny, Executive, KernelMode, FALSE, NULL, NULL) == STATUS_WAIT_0;
}

static NTSTATUS OpenSession(PFILE_OBJECT file, const OP8V_OPEN *in, OP8V_OPENED *out)
{
    OBJECT_ATTRIBUTES attrs;
    HANDLE thread;
    NTSTATUS status;
    const BOOLEAN h264 = in->Codec == OP8V_CODEC_H264, hevc = in->Codec == OP8V_CODEC_HEVC;
    if (in->Version != OP8V_VERSION || (in->Codec != OP8V_CODEC_VP9 && !h264 && !hevc))
        return STATUS_NOT_SUPPORTED;
    if (in->Reserved[0] | in->Reserved[1] | in->Reserved[2] | in->Reserved[3])
        return STATUS_INVALID_PARAMETER;
    if (in->Width < 128 || in->Width > 4096 || in->Height < 128 || in->Height > 2304 ||
        ((in->Width | in->Height) &
         (h264   ? 15
          : hevc ? 7
                 : 1)))              /* the coded size: whole macroblocks, or smallest coding blocks for HEVC */
        return STATUS_NOT_SUPPORTED; /* v6 VP9 minimum, 4K buffers */
    if (S.Leaked)
        return STATUS_DEVICE_NOT_READY;
    if (S.Thread)
        return S.Owner == file ? STATUS_INVALID_DEVICE_STATE : STATUS_DEVICE_BUSY;
    S.Codec = h264 ? HFI_VIDEO_CODEC_H264 : hevc ? HFI_VIDEO_CODEC_HEVC : HFI_VIDEO_CODEC_VP9;
    S.Width = in->Width;
    S.Height = in->Height;
    S.Opened = FALSE;
    S.Closing = 0;
    S.InputMax = S.StartUs = 0;
    KeClearEvent(&S.Ready);
    KeClearEvent(&S.Work);
    KeClearEvent(&S.Done);
    InitializeObjectAttributes(&attrs, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    status = PsCreateSystemThread(&thread, SYNCHRONIZE, &attrs, NULL, NULL, Decoder, NULL);
    if (!NT_SUCCESS(status))
        return status;
    status = ObReferenceObjectByHandle(thread, SYNCHRONIZE, *PsThreadType, KernelMode, (PVOID *)&S.Thread, NULL);
    if (!NT_SUCCESS(status)) { /* cannot happen with a fresh kernel handle; do not leave it running */
        InterlockedExchange(&S.Closing, 1);
        KeSetEvent(&S.Work, IO_NO_INCREMENT, FALSE);
        ZwWaitForSingleObject(thread, FALSE, NULL);
        ZwClose(thread);
        S.Thread = NULL;
        return status;
    }
    ZwClose(thread);
    S.Owner = file;
    if (!WaitOrGone(&S.Ready) || !S.Opened) {
        StopSession(NULL);
        return STATUS_DEVICE_NOT_READY;
    }
    out->Version = OP8V_VERSION;
    out->MaxFrameBytes = S.InputMax;
    out->StartUs = S.StartUs;
    out->Reserved = 0;
    return STATUS_SUCCESS;
}

static NTSTATUS Decode(PFILE_OBJECT file, const OP8V_DECODE *in, ULONG inBytes, PMDL mdl, ULONG outBytes,
                       ULONG_PTR *done)
{
    const UCHAR *frame = (const UCHAR *)(in + 1);
    if (!S.Thread || S.Owner != file)
        return STATUS_INVALID_DEVICE_STATE;
    if (in->Version != OP8V_VERSION || in->Reserved[0] | in->Reserved[1] | in->Reserved[2] | in->Reserved[3])
        return STATUS_INVALID_PARAMETER;
    if (!in->FrameBytes || in->FrameBytes != inBytes - sizeof(*in))
        return STATUS_INVALID_PARAMETER;
    if (in->FrameBytes > S.InputMax)
        return STATUS_INVALID_BUFFER_SIZE;
    if (S.Codec == HFI_VIDEO_CODEC_H264) {
        if (in->ShowSlot != OP8V_NO_SLOT || !h264_starts_with_nal(frame, in->FrameBytes))
            return STATUS_INVALID_PARAMETER;
    } else if (S.Codec == HFI_VIDEO_CODEC_HEVC) {
        if (in->ShowSlot != OP8V_NO_SLOT || !hevc_starts_with_nal(frame, in->FrameBytes))
            return STATUS_INVALID_PARAMETER;
    } else {
        if (in->ShowSlot != OP8V_NO_SLOT && in->ShowSlot > 7)
            return STATUS_INVALID_PARAMETER;
        if (vp9_is_superframe(frame, in->FrameBytes))
            return STATUS_INVALID_PARAMETER;
    }
    if (in->OutPitch < S.Width || in->OutPitch > 65536)
        return STATUS_INVALID_PARAMETER;
    ULONG64 need = (ULONG64)in->OutPitch * (S.Height + S.Height / 2);
    if (!mdl || outBytes < need)
        return STATUS_BUFFER_TOO_SMALL;
    UCHAR *out = MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority | MdlMappingNoExecute);
    if (!out)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(&S.Req, sizeof(S.Req));
    S.Req.data = frame;
    S.Req.size = in->FrameBytes;
    S.Req.packets = in->ShowSlot == OP8V_NO_SLOT ? 1 : 2;
    S.Req.showByte = (UCHAR)(0x88 | (in->ShowSlot & 7)); /* frame_marker 2, profile 0, show_existing_frame, slot */
    S.Req.out = out;
    S.Req.pitch = in->OutPitch;
    S.Req.status = STATUS_UNSUCCESSFUL;
    KeClearEvent(&S.Done);
    KeSetEvent(&S.Work, IO_NO_INCREMENT, FALSE);
    if (!WaitOrGone(&S.Done))
        return STATUS_DEVICE_NOT_READY; /* an earlier error already ended the thread */
    if (NT_SUCCESS(S.Req.status) || S.Req.status == STATUS_DATA_ERROR)
        *done = (ULONG_PTR)need;
    return S.Req.status;
}

static DRIVER_DISPATCH Dispatch;

static NTSTATUS Dispatch(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION at = IoGetCurrentIrpStackLocation(irp);
    NTSTATUS status = STATUS_SUCCESS;
    ULONG_PTR done = 0;
    UNREFERENCED_PARAMETER(device);
    switch (at->MajorFunction) {
    case IRP_MJ_CREATE: /* who may open it is the device's security descriptor, see Protect() */
        if (at->FileObject->FileName.Length)
            status = STATUS_OBJECT_NAME_NOT_FOUND;
        break;
    case IRP_MJ_CLEANUP:
        Enter();
        StopSession(at->FileObject);
        Leave();
        break;
    case IRP_MJ_CLOSE: /* CLEANUP already releases the file-owned decoder */
        break;
    case IRP_MJ_DEVICE_CONTROL: {
        ULONG in = at->Parameters.DeviceIoControl.InputBufferLength,
              out = at->Parameters.DeviceIoControl.OutputBufferLength;
        PVOID buffer = irp->AssociatedIrp.SystemBuffer;
        Enter();
        switch (at->Parameters.DeviceIoControl.IoControlCode) {
        case IOCTL_OP8V_OPEN: {
            if (in != sizeof(OP8V_OPEN) || out < sizeof(OP8V_OPENED)) {
                status = STATUS_INVALID_PARAMETER;
                break;
            }
            OP8V_OPEN o = *(OP8V_OPEN *)buffer;
            status = OpenSession(at->FileObject, &o, buffer);
            if (NT_SUCCESS(status))
                done = sizeof(OP8V_OPENED);
            break;
        }
        case IOCTL_OP8V_DECODE:
            if (in <= sizeof(OP8V_DECODE)) {
                status = STATUS_INVALID_PARAMETER;
                break;
            }
            status = Decode(at->FileObject, buffer, in, irp->MdlAddress, out, &done);
            break;
        case IOCTL_OP8V_CLOSE:
            if (!S.Thread || S.Owner != at->FileObject)
                status = STATUS_INVALID_DEVICE_STATE;
            else
                StopSession(at->FileObject);
            break;
        default:
            status = STATUS_INVALID_DEVICE_REQUEST;
        }
        Leave();
        break;
    }
    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
    }
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = done;
    IoCompleteRequest(irp, done ? IO_VIDEO_INCREMENT : IO_NO_INCREMENT);
    return status;
}

static const UNICODE_STRING DeviceName = RTL_CONSTANT_STRING(L"\\Device\\Op8Venus");
static const UNICODE_STRING LinkName = RTL_CONSTANT_STRING(L"\\DosDevices\\Op8Venus");

/* Allow low-integrity browser GPU processes and app containers to open
   the device. Build the descriptor directly for the mandatory label.
   D:(A;;FA;;;SY)(A;;FA;;;BA)(A;;FRFW;;;BU)(A;;FRFW;;;AC)S:(ML;;NW;;;LW) */
static NTSTATUS Protect(PDEVICE_OBJECT device)
{
    DECLSPEC_ALIGN(8) UCHAR dacl[256], sacl[128], ace[64];
    SYSTEM_MANDATORY_LABEL_ACE *label = (SYSTEM_MANDATORY_LABEL_ACE *)ace;
    ULONG sid = RtlLengthSid(SeExports->SeLowMandatorySid);
    SECURITY_DESCRIPTOR sd;
    HANDLE handle;
    NTSTATUS status = RtlCreateSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
    if (NT_SUCCESS(status))
        status = RtlCreateAcl((PACL)dacl, sizeof(dacl), ACL_REVISION);
    if (NT_SUCCESS(status))
        status = RtlAddAccessAllowedAce((PACL)dacl, ACL_REVISION, FILE_ALL_ACCESS, SeExports->SeLocalSystemSid);
    if (NT_SUCCESS(status))
        status = RtlAddAccessAllowedAce((PACL)dacl, ACL_REVISION, FILE_ALL_ACCESS, SeExports->SeAliasAdminsSid);
    if (NT_SUCCESS(status))
        status = RtlAddAccessAllowedAce((PACL)dacl, ACL_REVISION, FILE_GENERIC_READ | FILE_GENERIC_WRITE,
                                        SeExports->SeAliasUsersSid);
    if (NT_SUCCESS(status))
        status = RtlAddAccessAllowedAce((PACL)dacl, ACL_REVISION, FILE_GENERIC_READ | FILE_GENERIC_WRITE,
                                        SeExports->SeAllAppPackagesSid);
    if (NT_SUCCESS(status))
        status = RtlSetDaclSecurityDescriptor(&sd, TRUE, (PACL)dacl, FALSE);
    if (NT_SUCCESS(status))
        status = RtlCreateAcl((PACL)sacl, sizeof(sacl), ACL_REVISION);
    if (!NT_SUCCESS(status))
        return status;
    if (sid > sizeof(ace) - FIELD_OFFSET(SYSTEM_MANDATORY_LABEL_ACE, SidStart))
        return STATUS_INVALID_SID;
    RtlZeroMemory(ace, sizeof(ace));
    label->Header.AceType = SYSTEM_MANDATORY_LABEL_ACE_TYPE;
    label->Header.AceSize = (USHORT)(FIELD_OFFSET(SYSTEM_MANDATORY_LABEL_ACE, SidStart) + sid);
    label->Mask = SYSTEM_MANDATORY_LABEL_NO_WRITE_UP;
    RtlCopyMemory(&label->SidStart, SeExports->SeLowMandatorySid, sid);
    status = RtlAddAce((PACL)sacl, ACL_REVISION, 0, ace, label->Header.AceSize);
    if (!NT_SUCCESS(status))
        return status;
    sd.Sacl = (PACL)sacl;
    sd.Control |= SE_SACL_PRESENT;
    status = ObOpenObjectByPointer(device, OBJ_KERNEL_HANDLE, NULL, WRITE_DAC | WRITE_OWNER, NULL, KernelMode, &handle);
    if (!NT_SUCCESS(status))
        return status;
    status = ZwSetSecurityObject(handle, DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION, &sd);
    ZwClose(handle);
    return status;
}

static DRIVER_UNLOAD Unload;

static VOID Unload(PDRIVER_OBJECT driver) /* only once every handle is closed, so no decoder is left */
{
    UNREFERENCED_PARAMETER(driver);
    IoDeleteSymbolicLink((PUNICODE_STRING)&LinkName);
    IoDeleteDevice(S.Device);
    ZwClose(ParametersKey);
}

DRIVER_INITIALIZE DriverEntry;

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING serviceKey)
{
    OBJECT_ATTRIBUTES attrs;
    HANDLE parent = NULL;
    UNICODE_STRING parameters = RTL_CONSTANT_STRING(L"Parameters");
    InitializeObjectAttributes(&attrs, serviceKey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS status = ZwOpenKey(&parent, KEY_CREATE_SUB_KEY, &attrs);
    if (!NT_SUCCESS(status))
        return status;
    InitializeObjectAttributes(&attrs, &parameters, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, parent, NULL);
    status =
        ZwCreateKey(&ParametersKey, KEY_SET_VALUE | KEY_QUERY_VALUE, &attrs, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    ZwClose(parent);
    if (!NT_SUCCESS(status))
        return status;
    ULONG layout = sizeof(VD4_RESULT);
    WriteValue(L"ResultBytes", REG_DWORD, &layout, sizeof(layout));
    S.Driver = driver;
    KeInitializeEvent(&S.Lock, SynchronizationEvent, TRUE);
    KeInitializeEvent(&S.Ready, NotificationEvent, FALSE);
    KeInitializeEvent(&S.Work, SynchronizationEvent, FALSE);
    KeInitializeEvent(&S.Done, NotificationEvent, FALSE);
    status = IoCreateDevice(driver, 0, (PUNICODE_STRING)&DeviceName, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN,
                            FALSE, &S.Device);
    if (!NT_SUCCESS(status)) {
        ZwClose(ParametersKey);
        return status;
    }
    status = Protect(S.Device); /* before the link exists and the device takes opens */
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(S.Device);
        ZwClose(ParametersKey);
        return status;
    }
    driver->MajorFunction[IRP_MJ_CREATE] = driver->MajorFunction[IRP_MJ_CLEANUP] = driver->MajorFunction[IRP_MJ_CLOSE] =
        driver->MajorFunction[IRP_MJ_DEVICE_CONTROL] = Dispatch;
    driver->DriverUnload = Unload;
    status = IoCreateSymbolicLink((PUNICODE_STRING)&LinkName, (PUNICODE_STRING)&DeviceName);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(S.Device);
        ZwClose(ParametersKey);
        return status;
    }
    S.Device->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}
