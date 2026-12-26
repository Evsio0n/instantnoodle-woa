/* SPDX-License-Identifier: MIT */
/* Firmware must power and initialize the QCA6390 and QUP0 SE6 UART.
   ACPI\OPN0639 supplies the UART window. Exchange H4 commands, events and ACL
   with the Windows HCI child. No SCO packets or registry settings. Handshake.c
   records transport status and poll counters in the device key. */
#include "Handshake.h"
#include <bthxddi.h>

#define IDLE_TOLERANCE_MS 10
#define IDLE_QUIET_POLLS  3
#define UART_BYTES        0x4000

enum {
    FW_REV = 0x68,
    GENI_STATE = 0x40,
    TX_LEN = 0x270,
    M_CMD = 0x600,
    M_STATUS = 0x610,
    M_CLEAR = 0x618,
    S_CLEAR = 0x648,
    TX_FIFO = 0x700,
    RX_FIFO = 0x780,
    TX_COUNT = 0x800,
    RX_COUNT = 0x804,
    IRQ_ROUTE = 0xe1c,
    DMA_MODE = 0x258
};

static ULONG ReadUartReg(RADIO *r, ULONG offset) { return READ_REGISTER_ULONG(r->uart + offset / 4); }

static void WriteUartReg(RADIO *r, ULONG offset, ULONG value) { WRITE_REGISTER_ULONG(r->uart + offset / 4, value); }

static void PauseTransmit(void)
{
    LARGE_INTEGER delay;
    delay.QuadPart = -5000;
    KeDelayExecutionThread(KernelMode, FALSE, &delay);
}

static BOOLEAN SendBytes(RADIO *r, const UCHAR *bytes, ULONG n)
{
    if (!n || n > MAX_BODY + 1)
        return FALSE;
    WriteUartReg(r, M_CLEAR, 0x31);
    WriteUartReg(r, TX_LEN, n);
    WriteUartReg(r, M_CMD, 1UL << 27);
    ULONG i = 0;
    ULONGLONG end = KeQueryInterruptTime() + 2500000;
    while (KeQueryInterruptTime() < end) {
        ULONG occupied = ReadUartReg(r, TX_COUNT) & 0x0fffffff;
        if (occupied > 16)
            break;
        for (ULONG free = 16 - occupied; free && i < n; free--) {
            ULONG v = 0;
            for (ULONG k = 0; k < 4 && i < n; k++, i++)
                v |= (ULONG)bytes[i] << (8 * k);
            WriteUartReg(r, TX_FIFO, v);
        }
        if (i == n && (ReadUartReg(r, M_STATUS) & 1)) {
            WriteUartReg(r, M_CLEAR, 1);
            return TRUE;
        }
        if (n < 12)
            KeStallExecutionProcessor(3);
        else
            PauseTransmit();
    }
    return FALSE;
}

typedef struct {
    WDFREQUEST request;
    NTSTATUS status;
    size_t size;
} COMPLETION;

typedef struct {
    ULONG used;
    COMPLETION items[24];
} COMPLETIONS;

static void CompleteRequests(COMPLETIONS *c)
{
    for (ULONG i = 0; i < c->used; i++)
        WdfRequestCompleteWithInformation(c->items[i].request, c->items[i].status, c->items[i].size);
}

static void DeliverPacket(RADIO *r, ULONG ix, COMPLETIONS *complete)
{
    FRAME_RING *q = &r->inbox[ix];
    while (q->count && complete->used < RTL_NUMBER_OF(complete->items)) {
        WDFREQUEST request;
        if (!NT_SUCCESS(WdfIoQueueRetrieveNextRequest(r->reads[ix], &request)))
            return;
        H4_FRAME *frame = &q->frames[q->first];
        size_t size = FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + frame->length;
        PBTHX_HCI_READ_WRITE_CONTEXT dst = NULL;
        NTSTATUS st = WdfRequestRetrieveOutputBuffer(request, size, (PVOID *)&dst, NULL);
        if (!NT_SUCCESS(st)) {
            complete->items[complete->used++] = (COMPLETION){request, st, 0};
            continue;
        }
        dst->Type = (UCHAR)(ix ? HciPacketAclData : HciPacketEvent);
        dst->DataLen = frame->length;
        RtlCopyMemory(dst->Data, frame->body, frame->length);
        q->first = (q->first + 1) % RING_SIZE;
        q->count--;
        r->delivered++;
        complete->items[complete->used++] = (COMPLETION){request, STATUS_SUCCESS, size};
    }
}

static BOOLEAN ParseByte(RADIO *r, UCHAR b, COMPLETIONS *complete)
{
    r->rxBytes++; /* Any byte resets the quiet count in Poll. */
    if (!r->type) {
        if (b == 0xfe) {
            r->asleep = TRUE;
            r->ctrlSleeping = TRUE;
            r->pollStats[3]++;
            return TRUE;
        }
        r->ctrlSleeping = FALSE;
        if (b == 0xfd) {
            r->pollStats[4]++;
            UCHAR ack = 0xfc;
            return SendBytes(r, &ack, 1);
        }
        if (b == 0xfc) {
            r->asleep = FALSE;
            r->pollStats[5]++;
            return TRUE;
        }
        if (b != HciPacketEvent && b != HciPacketAclData)
            return FALSE;
        r->type = b;
        r->used = 0;
        r->expected = 0;
        return TRUE;
    }
    if (r->used >= MAX_BODY)
        return FALSE;
    r->partial[r->used++] = b;
    if (r->type == HciPacketEvent && r->used == 2)
        r->expected = 2 + r->partial[1];
    if (r->type == HciPacketAclData && r->used == 4) {
        ULONG length = 4UL + r->partial[2] + ((ULONG)r->partial[3] << 8);
        if (length > MAX_BODY)
            return FALSE;
        r->expected = (USHORT)length;
    }
    if (r->expected && r->used == r->expected) {
        ULONG ix = r->type == HciPacketAclData;
        FRAME_RING *q = &r->inbox[ix];
        DeliverPacket(r, ix, complete);
        if (q->count >= RING_SIZE)
            return FALSE;
        H4_FRAME *f = &q->frames[(q->first + q->count) % RING_SIZE];
        f->length = r->used;
        RtlCopyMemory(f->body, r->partial, r->used);
        q->count++;
        if (ix)
            r->aclRx++;
        else {
            r->events++;
            if (r->used >= 6 && r->partial[0] == 0x0e) {
                r->lastEventOp = r->partial[3] | ((ULONG)r->partial[4] << 8);
                r->lastHciStatus = r->partial[5];
            }
        }
        r->type = 0;
        DeliverPacket(r, ix, complete);
    }
    return TRUE;
}

static BOOLEAN DrainReceiver(RADIO *r, COMPLETIONS *complete)
{
    for (ULONG batch = 0; batch < 4; batch++) {
        ULONG flags = ReadUartReg(r, RX_COUNT), words = flags & 0x01ffffff;
        if (!words)
            return TRUE;
        if (words > 32)
            return FALSE;
        for (ULONG j = 0; j < words; j++) {
            ULONG v = ReadUartReg(r, RX_FIFO), n = 4;
            if (j + 1 == words && (flags >> 31) && ((flags >> 28) & 7))
                n = (flags >> 28) & 7;
            if (n > 4)
                return FALSE;
            for (ULONG k = 0; k < n; k++)
                if (!ParseByte(r, (UCHAR)(v >> (8 * k)), complete))
                    return FALSE;
        }
        WriteUartReg(r, S_CLEAR, (1UL << 26) | (1UL << 27));
    }
    return TRUE;
}

static void RejectReads(RADIO *r, NTSTATUS st)
{
    for (ULONG i = 0; i < 2; i++) {
        WDFREQUEST req;
        while (r->reads[i] && NT_SUCCESS(WdfIoQueueRetrieveNextRequest(r->reads[i], &req)))
            WdfRequestComplete(req, st);
    }
}

/* With the lock held, slow down only after 0xfe (sleep) and three quiet polls. */
static void StartPollTimer(RADIO *r)
{
    BOOLEAN slow = r->ctrlSleeping && r->quietPolls >= IDLE_QUIET_POLLS;
    r->slowArmed = slow;
    if (slow) {
        r->pollStats[2]++;
        WdfTimerStart(r->idle, WDF_REL_TIMEOUT_IN_MS(IDLE_POLL_MS));
    } else {
        r->pollStats[1]++;
        WdfTimerStart(r->poll, WDF_REL_TIMEOUT_IN_MS(1));
    }
}

static EVT_WDF_TIMER Poll;

static VOID Poll(WDFTIMER timer)
{
    COMPLETIONS complete = {0};
    RADIO *r = GetRadio((WDFDEVICE)WdfTimerGetParentObject(timer));
    WdfWaitLockAcquire(r->lock, NULL);
    ULONG seen = r->rxBytes;
    if (r->running && !r->failed) {
        DeliverPacket(r, 0, &complete);
        DeliverPacket(r, 1, &complete);
        if (!DrainReceiver(r, &complete)) {
            r->failed = TRUE;
            r->parseErrors++;
        }
    }
    if (r->rxBytes != seen)
        r->quietPolls = 0;
    else if (r->quietPolls < 0xffffffffUL)
        r->quietPolls++;
    ULONGLONG now = KeQueryInterruptTime();
    BOOLEAN save = now >= r->nextSnapshot;
    if (save)
        r->nextSnapshot = now + 50000000;
    BOOLEAN again = r->running && !r->failed, failed = r->failed;
    WdfWaitLockRelease(r->lock);
    CompleteRequests(&complete);
    if (failed)
        RejectReads(r, STATUS_DEVICE_DATA_ERROR);
    if (save || failed)
        SnapshotTransport((WDFDEVICE)WdfTimerGetParentObject(timer));
    if (again) {
        WdfWaitLockAcquire(r->lock, NULL);
        if (r->running && !r->failed)
            StartPollTimer(r);
        WdfWaitLockRelease(r->lock);
    }
}

static NTSTATUS WritePacket(RADIO *r, WDFREQUEST request, SIZE_T *info, COMPLETIONS *complete)
{
    PBTHX_HCI_READ_WRITE_CONTEXT src = NULL;
    size_t n = 0, off = FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data);
    ULONG *out = NULL;
    NTSTATUS st = WdfRequestRetrieveInputBuffer(request, off + 1, (PVOID *)&src, &n);
    if (!NT_SUCCESS(st))
        return st;
    st = WdfRequestRetrieveOutputBuffer(request, sizeof(ULONG), (PVOID *)&out, NULL);
    if (!NT_SUCCESS(st))
        return st;
    if (src->DataLen > MAX_BODY || src->DataLen > n - off)
        return STATUS_INVALID_BUFFER_SIZE;
    ULONG bytes = src->DataLen;
    UCHAR pkt[MAX_BODY + 1];
    pkt[0] = src->Type;
    RtlCopyMemory(pkt + 1, src->Data, bytes);
    if (pkt[0] == HciPacketCommand) {
        if (bytes < 3 || bytes != 3UL + pkt[3])
            return STATUS_INVALID_PARAMETER;
    } else if (pkt[0] == HciPacketAclData) {
        if (bytes < 4 || bytes != 4UL + pkt[3] + ((ULONG)pkt[4] << 8))
            return STATUS_INVALID_PARAMETER;
    } else
        return STATUS_INVALID_PARAMETER;
    if (r->asleep) {
        UCHAR wake = 0xfd;
        BOOLEAN awake = FALSE;
        for (ULONG ntry = 0; ntry < 8 && !awake; ntry++) {
            if (!SendBytes(r, &wake, 1))
                break;
            ULONGLONG end = KeQueryInterruptTime() + 200000;
            while (KeQueryInterruptTime() < end) {
                if (!DrainReceiver(r, complete))
                    return STATUS_DEVICE_DATA_ERROR;
                if (!r->asleep) {
                    awake = TRUE;
                    break;
                }
                PauseTransmit();
            }
        }
        if (!awake)
            return STATUS_IO_TIMEOUT;
    }
    if (!SendBytes(r, pkt, bytes + 1))
        return STATUS_IO_TIMEOUT;
    if (r->slowArmed && WdfTimerStop(r->idle, FALSE)) {
        r->pollStats[6]++;
        r->quietPolls = 0;
        StartPollTimer(r);
    } /* Resume fast polling for the reply. */
    if (pkt[0] == HciPacketCommand) {
        r->commands++;
        r->lastOp = pkt[1] | ((ULONG)pkt[2] << 8);
    } else
        r->aclTx++;
    *out = bytes;
    *info = sizeof(*out);
    return STATUS_SUCCESS;
}

static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL HciIo;

static VOID HciIo(WDFQUEUE queue, WDFREQUEST request, size_t outSize, size_t inSize, ULONG code)
{
    UNREFERENCED_PARAMETER(outSize);
    UNREFERENCED_PARAMETER(inSize);

    COMPLETIONS pending = {0};
    COMPLETIONS *complete = &pending;
    WDFDEVICE child = WdfIoQueueGetDevice(queue);
    RADIO *r = GetRadio(WdfPdoGetParent(child));
    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    size_t info = 0;
    WdfWaitLockAcquire(r->lock, NULL);
    if (WdfRequestGetRequestorMode(request) != KernelMode) {
        r->denied++;
        st = STATUS_ACCESS_DENIED;
        goto done;
    }
    r->lastControl = code;
    switch (code) {
    case IOCTL_BTHX_GET_VERSION:
        r->calls[0]++;
        break;
    case IOCTL_BTHX_SET_VERSION:
        r->calls[1]++;
        break;
    case IOCTL_BTHX_QUERY_CAPABILITIES:
        r->calls[2]++;
        break;
    case IOCTL_BTHX_WRITE_HCI:
        r->calls[3]++;
        break;
    case IOCTL_BTHX_READ_HCI:
        r->calls[4]++;
        break;
    }
    if (!r->running || r->failed) {
        st = STATUS_DEVICE_NOT_READY;
        goto done;
    }
    switch (code) {
    case IOCTL_BTHX_GET_VERSION: {
        PBTHX_VERSION v;
        st = WdfRequestRetrieveOutputBuffer(request, sizeof(*v), (PVOID *)&v, NULL);
        if (NT_SUCCESS(st)) {
            v->Version = BTHX_DDI_VERSION_1;
            info = sizeof(*v);
        }
        break;
    }
    // Only version 1 is supported, so negotiation needs no state change.
    case IOCTL_BTHX_SET_VERSION: {
        PBTHX_VERSION v;
        st = WdfRequestRetrieveInputBuffer(request, sizeof(*v), (PVOID *)&v, NULL);
        if (NT_SUCCESS(st) && v->Version != BTHX_DDI_VERSION_1)
            st = STATUS_REVISION_MISMATCH;
        break;
    }
    case IOCTL_BTHX_QUERY_CAPABILITIES: {
        PBTHX_CAPABILITIES cap;
        st = WdfRequestRetrieveOutputBuffer(request, sizeof(*cap), (PVOID *)&cap, NULL);
        if (NT_SUCCESS(st)) {
            RtlZeroMemory(cap, sizeof(*cap));
            cap->MaxAclTransferInSize = MAX_BODY; // Advertise SCO bypass. This UART carries no SCO audio.
            cap->ScoSupport = ScoSupportHCIBypass;
            cap->MaxScoChannels = 1;
            r->sawGetCaps = 1;
            info = sizeof(*cap);
        }
        break;
    }
    case IOCTL_BTHX_WRITE_HCI:
        st = WritePacket(r, request, &info, complete);
        break;
    case IOCTL_BTHX_READ_HCI: {
        BTHX_HCI_PACKET_TYPE *type;
        st = WdfRequestRetrieveInputBuffer(request, sizeof(*type), (PVOID *)&type, NULL);
        if (!NT_SUCCESS(st))
            break;
        if (*type != HciPacketAclData && *type != HciPacketEvent) {
            st = STATUS_INVALID_PARAMETER;
            break;
        }
        ULONG ix = (*type == HciPacketAclData);
        st = WdfRequestForwardToIoQueue(request, r->reads[ix]);
        if (!NT_SUCCESS(st))
            break;
        DeliverPacket(r, ix, complete);
        WdfWaitLockRelease(r->lock);
        CompleteRequests(complete);
        return;
    }
    }
done:
    r->lastStatus = st;
    if (!NT_SUCCESS(st) && !r->firstFailure)
        r->firstFailure = st;
    WdfWaitLockRelease(r->lock);
    CompleteRequests(complete);
    WdfRequestCompleteWithInformation(request, st, info);
}

static NTSTATUS CreateRadio(WDFDEVICE device, RADIO *r)
{
    DECLARE_CONST_UNICODE_STRING(hardware, L"OP8BTH\\QCA6390");
    DECLARE_CONST_UNICODE_STRING(compat, L"MS_BTHX_BTHMINI");
    DECLARE_CONST_UNICODE_STRING(instance, L"1");
    PWDFDEVICE_INIT init = WdfPdoInitAllocate(device);
    if (!init)
        return STATUS_INSUFFICIENT_RESOURCES;
    WdfDeviceInitSetDeviceType(init, FILE_DEVICE_BLUETOOTH);
    NTSTATUS st = WdfPdoInitAssignDeviceID(init, &hardware);
    if (NT_SUCCESS(st))
        st = WdfPdoInitAddHardwareID(init, &hardware);
    if (NT_SUCCESS(st))
        st = WdfPdoInitAddCompatibleID(init, &compat);
    if (NT_SUCCESS(st))
        st = WdfPdoInitAssignInstanceID(init, &instance);
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ExecutionLevel = WdfExecutionLevelPassive;
    WDFDEVICE child = NULL;
    if (NT_SUCCESS(st))
        st = WdfDeviceCreate(&init, &attrs, &child);
    if (!NT_SUCCESS(st)) {
        if (init)
            WdfDeviceInitFree(init);
        return st;
    }
    WDF_IO_QUEUE_CONFIG cfg;
    for (ULONG i = 0; i < 2 && NT_SUCCESS(st); i++) {
        WDF_IO_QUEUE_CONFIG_INIT(&cfg, WdfIoQueueDispatchManual);
        cfg.PowerManaged = WdfFalse;
        st = WdfIoQueueCreate(child, &cfg, WDF_NO_OBJECT_ATTRIBUTES, &r->reads[i]);
    }
    if (NT_SUCCESS(st)) {
        WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&cfg, WdfIoQueueDispatchParallel);
        cfg.PowerManaged = WdfFalse;
        cfg.EvtIoDeviceControl = HciIo;
        cfg.EvtIoInternalDeviceControl = HciIo;
        st = WdfIoQueueCreate(child, &cfg, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    }
    if (NT_SUCCESS(st)) {
        WDF_DEVICE_PNP_CAPABILITIES caps;
        WDF_DEVICE_PNP_CAPABILITIES_INIT(&caps);
        caps.Removable = WdfFalse;
        caps.SurpriseRemovalOK = WdfTrue;
        caps.Address = 1;
        caps.UINumber = 1;
        WdfDeviceSetPnpCapabilities(child, &caps);
    }
    if (NT_SUCCESS(st))
        st = WdfFdoAddStaticChild(device, child);
    if (!NT_SUCCESS(st)) {
        WdfObjectDelete(child);
        return st;
    }
    r->child = child;
    return STATUS_SUCCESS;
}

static EVT_WDF_DEVICE_PREPARE_HARDWARE Prepare;

static NTSTATUS Prepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST resources)
{
    UNREFERENCED_PARAMETER(raw);
    RADIO *r = GetRadio(dev);
    if (WdfCmResourceListGetCount(resources) != 1)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR m = WdfCmResourceListGetDescriptor(resources, 0);
    if (!m || m->Type != CmResourceTypeMemory || m->u.Memory.Start.QuadPart != 0x00998000 ||
        m->u.Memory.Length != UART_BYTES)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    r->uart = MmMapIoSpaceEx(m->u.Memory.Start, UART_BYTES, PAGE_READWRITE | PAGE_NOCACHE);
    return r->uart ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

static EVT_WDF_DEVICE_D0_ENTRY Start;

static NTSTATUS Start(WDFDEVICE dev, WDF_POWER_DEVICE_STATE prev)
{
    UNREFERENCED_PARAMETER(prev);
    RADIO *r = GetRadio(dev);
    if (((ReadUartReg(r, FW_REV) >> 8) & 255) != 2 || !(ReadUartReg(r, GENI_STATE) & (1u << 12)) ||
        ReadUartReg(r, DMA_MODE) & 1 || ReadUartReg(r, IRQ_ROUTE) != 0)
        return STATUS_DEVICE_NOT_READY;
    WdfWaitLockAcquire(r->lock, NULL);
    r->running = TRUE;
    r->failed = FALSE;
    r->slowArmed = FALSE;
    r->quietPolls = 0;
    WdfWaitLockRelease(r->lock);
    NTSTATUS st = r->child ? STATUS_SUCCESS : CreateRadio(dev, r);
    if (NT_SUCCESS(st))
        WdfTimerStart(r->poll, WDF_REL_TIMEOUT_IN_MS(1));
    else
        r->running = FALSE;
    return st;
}

static EVT_WDF_DEVICE_D0_EXIT Stop;

static NTSTATUS Stop(WDFDEVICE dev, WDF_POWER_DEVICE_STATE next)
{
    UNREFERENCED_PARAMETER(next);
    RADIO *r = GetRadio(dev);
    WdfWaitLockAcquire(r->lock, NULL);
    r->running = FALSE;
    WdfWaitLockRelease(r->lock);
    WdfTimerStop(r->poll, TRUE);
    WdfTimerStop(r->idle, TRUE);
    for (ULONG i = 0; i < 2; i++)
        if (r->reads[i]) {
            WDFREQUEST q;
            while (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(r->reads[i], &q)))
                WdfRequestComplete(q, STATUS_DEVICE_NOT_READY);
        }
    return STATUS_SUCCESS;
}

static EVT_WDF_DEVICE_RELEASE_HARDWARE Release;

static NTSTATUS Release(WDFDEVICE dev, WDFCMRESLIST res)
{
    UNREFERENCED_PARAMETER(res);
    RADIO *r = GetRadio(dev);
    if (r->uart) {
        MmUnmapIoSpace((PVOID)r->uart, UART_BYTES);
        r->uart = NULL;
    }
    return STATUS_SUCCESS;
}

static EVT_WDF_DRIVER_DEVICE_ADD Add;

static NTSTATUS Add(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    UNREFERENCED_PARAMETER(driver);
    WDF_PNPPOWER_EVENT_CALLBACKS cb;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&cb);
    cb.EvtDevicePrepareHardware = Prepare;
    cb.EvtDeviceReleaseHardware = Release;
    cb.EvtDeviceD0Entry = Start;
    cb.EvtDeviceD0Exit = Stop;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &cb);
    WDF_OBJECT_ATTRIBUTES a;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, RADIO);
    a.ExecutionLevel = WdfExecutionLevelPassive;
    WDFDEVICE d;
    NTSTATUS st = WdfDeviceCreate(&init, &a, &d);
    if (!NT_SUCCESS(st))
        return st;
    static const GUID serialBus = {0x4D36E978, 0xE325, 0x11CE, {0xBF, 0xC1, 0x08, 0x00, 0x2B, 0xE1, 0x03, 0x18}};
    PNP_BUS_INFORMATION bus = {0};
    bus.BusTypeGuid = serialBus;
    bus.LegacyBusType = PNPBus;
    bus.BusNumber = 0;
    WdfDeviceSetBusInformationForChildren(d, &bus);
    RADIO *r = GetRadio(d);
    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.ParentObject = d;
    st = WdfWaitLockCreate(&a, &r->lock);
    if (!NT_SUCCESS(st))
        return st;
    WDF_TIMER_CONFIG tc;
    WDF_TIMER_CONFIG_INIT(&tc, Poll);
    tc.AutomaticSerialization = FALSE;
    tc.UseHighResolutionTimer = WdfTrue;
    a.ExecutionLevel = WdfExecutionLevelPassive;
    st = WdfTimerCreate(&tc, &a, &r->poll);
    if (!NT_SUCCESS(st))
        return st;
    /* The idle timer allows coalescing. */
    WDF_TIMER_CONFIG_INIT(&tc, Poll);
    tc.AutomaticSerialization = FALSE;
    tc.TolerableDelay = IDLE_TOLERANCE_MS;
    return WdfTimerCreate(&tc, &a, &r->idle);
}

DRIVER_INITIALIZE DriverEntry;

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG c;
    WDF_DRIVER_CONFIG_INIT(&c, Add);
    return WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &c, WDF_NO_HANDLE);
}
