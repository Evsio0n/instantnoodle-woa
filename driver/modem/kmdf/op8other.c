/* SPDX-License-Identifier: MIT */
/*
 * op8other.c -- Windows' second cellular interface. Windows' mobile-broadband service keeps one card's network and
 * signal per interface, so the other card gets an interface of its own: a device without hardware, for which Windows
 * loads this same driver.
 *
 * It must not be a child of the modem's device: Windows' service refuses an interface whose parent device is a network
 * adapter ("a PNP child interface arrival with NDIS70 or above"), and then shows the first
 * card's data for it. So the Wi-Fi calling service makes it, as a software device below the root (OP8MDM\CELL2),
 * once this driver says that the other card is ready (struct mdm_phone, second).
 *
 * It is a client of MbbCx as the modem's own device is (op8mbb.c, op8net.c). Its messages are taken and answered by the
 * modem's thread. Either device can go before the other, so what they share is the driver's own: the pointer to this
 * device's queues, under a lock, and the event that ends the thread's sleep.
 * No session is offered on it (data goes over one card at a time), so its packet queues stay down.
 */
#include <ntddk.h>
#include <wdf.h>
#include "op8mbb.h"
#include "op8net.h"
#include "op8other.h"

#define HARDWARE_ID L"OP8MDM\\CELL2"

static KEVENT wake;
static FAST_MUTEX lock;
static struct op8mbb *queues; /* the interface's; NULL: Windows has none now */

typedef struct {
    struct op8mbb *mbb;
    struct op8net *net;
} CELL2;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(CELL2, Cell2)

void Op8OtherInit(void)
{
    KeInitializeEvent(&wake, SynchronizationEvent, FALSE);
    ExInitializeFastMutex(&lock);
}

PKEVENT Op8OtherWake(void) { return &wake; }

ULONG Op8OtherTake(UCHAR *message, ULONG size)
{
    ULONG n = 0;
    ExAcquireFastMutex(&lock);
    if (queues)
        n = Op8MbbTake(queues, message, size);
    ExReleaseFastMutex(&lock);
    return n;
}

void Op8OtherGive(const UCHAR *message, ULONG length)
{
    ExAcquireFastMutex(&lock);
    if (queues)
        Op8MbbGive(queues, message, length);
    ExReleaseFastMutex(&lock);
}

BOOLEAN Op8OtherIs(PWDFDEVICE_INIT init)
{
    static const WCHAR its[] = HARDWARE_ID;
    WCHAR id[128] = {0}; /* (a list of strings; the first is the one the service gave) */
    ULONG got = 0;
    NTSTATUS s = WdfFdoInitQueryProperty(init, DevicePropertyHardwareID, sizeof(id) - sizeof(WCHAR), id, &got);
    return NT_SUCCESS(s) && got >= sizeof(its) && RtlCompareMemory(id, its, sizeof(its)) == sizeof(its);
}

static void Attach(struct op8mbb *mbb)
{
    ExAcquireFastMutex(&lock);
    queues = mbb;
    ExReleaseFastMutex(&lock);
}

static NTSTATUS CellPrepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(raw);
    UNREFERENCED_PARAMETER(translated);
    Op8MbbPrepare(Cell2(dev)->mbb);
    return STATUS_SUCCESS;
}

static NTSTATUS CellD0Entry(WDFDEVICE dev, WDF_POWER_DEVICE_STATE from)
{
    UNREFERENCED_PARAMETER(from);
    Op8MbbServe(Cell2(dev)->mbb, TRUE);
    Attach(Cell2(dev)->mbb);
    return STATUS_SUCCESS;
}

static NTSTATUS CellD0Exit(WDFDEVICE dev, WDF_POWER_DEVICE_STATE to)
{
    UNREFERENCED_PARAMETER(to);
    Attach(NULL);
    Op8MbbServe(Cell2(dev)->mbb, FALSE);
    return STATUS_SUCCESS;
}

/* (after everything that hung on the device: what they pointed at; D0Exit took it from the modem's thread before) */
static VOID CellDestroy(WDFOBJECT dev)
{
    CELL2 *c = Cell2((WDFDEVICE)dev);
    if (c->mbb)
        Op8MbbFree(c->mbb);
    c->mbb = NULL;
    if (c->net)
        Op8NetFree(c->net);
    c->net = NULL;
}

NTSTATUS Op8OtherAdd(PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDFDEVICE dev;
    CELL2 *c;
    NTSTATUS s = Op8MbbDeviceInit(init);

    if (!NT_SUCCESS(s))
        return s;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = CellPrepare;
    pnp.EvtDeviceD0Entry = CellD0Entry;
    pnp.EvtDeviceD0Exit = CellD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, CELL2);
    attrs.EvtDestroyCallback = CellDestroy;
    s = WdfDeviceCreate(&init, &attrs, &dev);
    if (!NT_SUCCESS(s))
        return s;
    c = Cell2(dev);
    s = Op8NetCreate(&wake, &c->net);
    if (NT_SUCCESS(s))
        s = Op8MbbCreate(dev, &wake, c->net, &c->mbb);
    return s;
}
