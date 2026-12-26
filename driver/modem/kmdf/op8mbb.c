/* SPDX-License-Identifier: MIT */
/*
 * op8mbb.c -- the device as Windows' cellular interface, through
 * MbbCx, the class extension Windows' own mobile-broadband driver uses (on top of KMDF and NetAdapterCx).
 *
 * MbbCx is what Windows' cellular service (WwanSvc: the Settings page, the signal bars, the connection) talks to. It
 * speaks MBIM to its client driver whatever the modem speaks: a message fragment comes in through SendFragment, and
 * when the driver says "a response is available" MbbCx fetches one through ReceiveFragment. Here both ends are queues:
 * the modem's thread takes Windows' messages, answers them (../src/mdm_mbim.c, from what the modem said over QMI) and
 * puts the answers and notifications in the other queue. The queues are copied under one spin lock.
 *
 * The order of calls is the one of Microsoft's guide ("Writing an MBBCx client driver") and its sample
 * (Windows-driver-samples network/wwan/cxwmbclass: driver.cpp, device.cpp): NetDeviceInitConfig and
 * MbbDeviceInitConfig before the device is made, MbbDeviceInitialize after, MbbDeviceSetMbimParameters in
 * PrepareHardware; the adapter is made only when MbbCx asks, then MbbAdapterInitialize, then started.
 *
 * The binding to MbbCx is the record below (op8bind.h): "MbbCx" 1.0, 15 functions (the kit's mbbfuncenum.h), the same
 * that Windows' own client of it carries.
 *
 * Nothing here logs or keeps a message longer than it waits in its queue: the messages hold the identifiers Windows
 * asks for.
 */
#include <ntddk.h>
#include <wdf.h>
#include <netadaptercx.h>
#include <mbbcx.h>
#include "op8bind.h"
#include "op8netcx.h"
#include "op8mbb.h"

PMBB_DRIVER_GLOBALS MbbDriverGlobals;
MBBFUNC MbbFunctions[MbbFunctionTableNumEntries];
C_ASSERT(MbbFunctionTableNumEntries == 15);
__declspec(allocate(".kmdfclassbind$b")) OP8_CLASS_BIND Op8MbbClassBind = {
    sizeof(OP8_CLASS_BIND),     L"MbbCx",          1,    0,    0,    MbbFunctions,
    MbbFunctionTableNumEntries, &MbbDriverGlobals, NULL, NULL, NULL,
};

#define MESSAGE \
    4096u /* the longest message either way: what Windows is told in Op8MbbPrepare (../inc/mdm.h MDM_MBIM_MESSAGE) */
#define INQ  8u
#define OUTQ 32u

struct op8mbb {
    WDFDEVICE dev;
    struct op8net *net;
    PKEVENT wake;
    KSPIN_LOCK lock;
    UCHAR (*in)[MESSAGE], (*out)[MESSAGE];
    USHORT in_len[INQ], out_len[OUTQ];
    ULONG in_head, in_tail, out_head, out_tail;
    BOOLEAN serving;
    struct op8mbb_counts n;
};

/* (a second context of the device object: how the callbacks below find the queues) */
typedef struct {
    struct op8mbb *mbb;
} MBB;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MBB, Mbb)

/* A message fragment from Windows: copied for the modem's thread, and done. */
static VOID SendFragment(WDFDEVICE dev, MBBREQUEST request)
{
    struct op8mbb *b = Mbb(dev)->mbb;
    size_t size = 0;
    PVOID buffer = MbbRequestGetBuffer(request, &size);
    NTSTATUS s = STATUS_SUCCESS;
    KIRQL irql;

    KeAcquireSpinLock(&b->lock, &irql);
    if (!b->serving) {
        b->n.refused++;
        s = STATUS_DEVICE_NOT_READY;
    } else if (!buffer || size == 0 || size > MESSAGE || b->in_head - b->in_tail >= INQ) {
        b->n.in_lost++;
        s = STATUS_INSUFFICIENT_RESOURCES;
    } else {
        RtlCopyMemory(b->in[b->in_head % INQ], buffer, size);
        b->in_len[b->in_head % INQ] = (USHORT)size;
        b->in_head++;
        b->n.in++;
    }
    KeReleaseSpinLock(&b->lock, irql);
    MbbRequestComplete(request, s);
    if (NT_SUCCESS(s))
        KeSetEvent(b->wake, IO_NO_INCREMENT, FALSE);
}

/* Windows fetches a message: the oldest one waiting; none waiting is a fetch of no bytes. */
static VOID ReceiveFragment(WDFDEVICE dev, MBBREQUEST request)
{
    struct op8mbb *b = Mbb(dev)->mbb;
    size_t size = 0;
    PVOID buffer = MbbRequestGetBuffer(request, &size);
    NTSTATUS s = STATUS_SUCCESS;
    ULONG length = 0;
    KIRQL irql;

    KeAcquireSpinLock(&b->lock, &irql);
    if (b->out_tail == b->out_head) {
        b->n.empty++;
    } else {
        length = b->out_len[b->out_tail % OUTQ];
        if (!buffer || length > size) {
            /* (it stays in the queue; Windows was told 4096 and gives buffers of that size) */
            length = 0;
            s = STATUS_BUFFER_TOO_SMALL;
        } else {
            RtlCopyMemory(buffer, b->out[b->out_tail % OUTQ], length);
            RtlZeroMemory(b->out[b->out_tail % OUTQ], length);
            b->out_tail++;
            b->n.out++;
        }
    }
    KeReleaseSpinLock(&b->lock, irql);
    MbbRequestCompleteWithInformation(request, s, length);
}

/* Device service streams: none is offered (the answer to DEVICE_SERVICES says so). */
static VOID SendServiceData(WDFDEVICE dev, DSS_SESSION_ID session, WDFMEMORY data)
{
    UNREFERENCED_PARAMETER(dev);
    UNREFERENCED_PARAMETER(session);
    MbbDeviceSendDeviceServiceSessionDataComplete(data, STATUS_NOT_SUPPORTED);
}

/* Windows wants the adapter of a session. There is one session, so one adapter: a second request is refused before
   anything is made (Op8NetAdapterCreate). */
static NTSTATUS CreateAdapter(WDFDEVICE dev, NETADAPTER_INIT *init)
{
    struct op8mbb *b = Mbb(dev)->mbb;
    NETADAPTER adapter;
    NTSTATUS s = Op8NetAdapterCreate(b->net, init, &adapter);
    if (NT_SUCCESS(s))
        s = MbbAdapterInitialize(adapter);
    if (NT_SUCCESS(s))
        s = Op8NetAdapterStart(b->net, adapter);
    b->n.asked++;
    if (b->n.asked == 1 || NT_SUCCESS(s))
        b->n.adapter = (ULONG)s;
    return s;
}

NTSTATUS Op8MbbDeviceInit(PWDFDEVICE_INIT init)
{
    NTSTATUS s = NetDeviceInitConfig(init);
    return NT_SUCCESS(s) ? MbbDeviceInitConfig(init) : s;
}

NTSTATUS Op8MbbCreate(WDFDEVICE dev, PKEVENT wake, struct op8net *net, struct op8mbb **out)
{
    WDF_OBJECT_ATTRIBUTES attrs;
    MBB_DEVICE_CONFIG config;
    struct op8mbb *b;
    MBB *context;
    NTSTATUS s;

    *out = NULL;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, MBB);
    s = WdfObjectAllocateContext(dev, &attrs, (PVOID *)&context);
    if (!NT_SUCCESS(s))
        return s;
    b = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*b), 'bdm8');
    if (!b)
        return STATUS_INSUFFICIENT_RESOURCES;
    b->in = ExAllocatePool2(POOL_FLAG_NON_PAGED, (SIZE_T)INQ * MESSAGE, 'bdm8');
    b->out = ExAllocatePool2(POOL_FLAG_NON_PAGED, (SIZE_T)OUTQ * MESSAGE, 'bdm8');
    if (!b->in || !b->out) {
        Op8MbbFree(b);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    b->dev = dev;
    b->net = net;
    b->wake = wake;
    b->n.adapter = 0xffffffffu;
    KeInitializeSpinLock(&b->lock);
    context->mbb = b;
    *out = b; /* (the caller frees it with the device, also when the next call fails) */
    MBB_DEVICE_CONFIG_INIT(&config, SendFragment, ReceiveFragment, SendServiceData, CreateAdapter);
    return MbbDeviceInitialize(dev, &config);
}

void Op8MbbFree(struct op8mbb *b)
{
    /* (wiped: a message may still wait in them) */
    if (b->in) {
        RtlZeroMemory(b->in, (SIZE_T)INQ * MESSAGE);
        ExFreePoolWithTag(b->in, 'bdm8');
    }
    if (b->out) {
        RtlZeroMemory(b->out, (SIZE_T)OUTQ * MESSAGE);
        ExFreePoolWithTag(b->out, 'bdm8');
    }
    ExFreePoolWithTag(b, 'bdm8');
}

void Op8MbbPrepare(struct op8mbb *b)
{
    MBB_DEVICE_MBIM_PARAMETERS p;
    /* MBIM 1.0 with its errata, no extension: ../src/mdm_mbim.c answers Basic Connect of 1.0 */
    MBB_DEVICE_MBIM_PARAMETERS_INIT(&p, MbbMbimVersion1Dot0Errata, MESSAGE, MbbMbimExtendedVersion1Dot0);
    MbbDeviceSetMbimParameters(b->dev, &p);
}

void Op8MbbServe(struct op8mbb *b, BOOLEAN on)
{
    KIRQL irql;
    KeAcquireSpinLock(&b->lock, &irql);
    b->serving = on;
    if (!on) {
        /* what Windows sent and nobody will answer */
        RtlZeroMemory(b->in, (SIZE_T)INQ * MESSAGE);
        b->in_tail = b->in_head;
    }
    KeReleaseSpinLock(&b->lock, irql);
}

ULONG Op8MbbTake(struct op8mbb *b, UCHAR *message, ULONG size)
{
    ULONG length = 0;
    KIRQL irql;
    KeAcquireSpinLock(&b->lock, &irql);
    if (b->in_tail != b->in_head) {
        length = b->in_len[b->in_tail % INQ];
        if (length <= size)
            RtlCopyMemory(message, b->in[b->in_tail % INQ], length);
        else
            length = 0;
        RtlZeroMemory(b->in[b->in_tail % INQ], b->in_len[b->in_tail % INQ]);
        b->in_tail++;
    }
    KeReleaseSpinLock(&b->lock, irql);
    return length;
}

void Op8MbbGive(struct op8mbb *b, const UCHAR *message, ULONG length)
{
    BOOLEAN queued = FALSE;
    KIRQL irql;
    KeAcquireSpinLock(&b->lock, &irql);
    if (length == 0 || length > MESSAGE || b->out_head - b->out_tail >= OUTQ) {
        b->n.out_lost++;
    } else {
        RtlCopyMemory(b->out[b->out_head % OUTQ], message, length);
        b->out_len[b->out_head % OUTQ] = (USHORT)length;
        b->out_head++;
        queued = TRUE;
    }
    KeReleaseSpinLock(&b->lock, irql);
    if (queued)
        MbbDeviceResponseAvailable(b->dev);
}

void Op8MbbCounts(struct op8mbb *b, struct op8mbb_counts *out)
{
    KIRQL irql;
    KeAcquireSpinLock(&b->lock, &irql);
    *out = b->n;
    KeReleaseSpinLock(&b->lock, irql);
}
