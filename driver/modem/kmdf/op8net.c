/* SPDX-License-Identifier: MIT */
/*
 * op8net.c -- the modem's data session as the network adapter of Windows' cellular interface, through NetAdapterCx
 * (the class extension Windows' own network drivers use on top of KMDF).
 * The adapter is made when Windows' mobile-broadband class extension asks for it (op8mbb.c), as Microsoft's sample does
 * (Windows-driver-samples network/wwan/cxwmbclass, adapter.cpp): its packets are IP packets with nothing in front, it
 * has no address of its own and declares no receive filter, and its link state is told by the class extension, not here.
 *
 * Packets Windows sends are copied into a queue the modem's thread empties (../src/mdm_run.c net_poll); packets for
 * Windows are copied into a second queue the receive callback empties. Both copies are under one spin lock; the
 * modem's thread is the only one that touches the modem. The two queues belong to the device, not to the adapter:
 * the class extension may take the adapter away while the modem's thread still runs.
 *
 * The binding to NetAdapterCx is the record below (op8bind.h): the name, version 2.1, 122 functions, a pointer to the
 * globals. What NetAdapterCx does with it is in Microsoft's published source (Network-Adapter-Class-Extension,
 * netcx/adapter/version.cpp: it fills the table and stores the globals).
 */
#include <ntddk.h>
#include <wdf.h>
#include <netadaptercx.h>
#include <net/virtualaddress.h>
#include "op8bind.h"
#include "op8netcx.h"

PNET_DRIVER_GLOBALS NetDriverGlobals;
NETFUNC NetFunctions[NetFunctionTableNumEntries];
C_ASSERT(NetFunctionTableNumEntries == 122);
__declspec(allocate(".kmdfclassbind$b")) OP8_CLASS_BIND Op8NetClassBind = {
    sizeof(OP8_CLASS_BIND),     L"NetAdapterCx",   2,    1,    0,    NetFunctions,
    NetFunctionTableNumEntries, &NetDriverGlobals, NULL, NULL, NULL,
};

#define FRAME 1500u /* the longest packet: the adapter's MTU */
#define TXQ   128u  /* packets from Windows waiting for the modem's thread */
#define RXQ   256u  /* packets waiting for Windows */

struct op8net {
    NETADAPTER adapter; /* NULL: Windows has no adapter of ours now */
    PKEVENT wake;
    KSPIN_LOCK lock;
    UCHAR (*tx)[FRAME], (*rx)[FRAME];
    USHORT tx_len[TXQ], rx_len[RXQ];
    ULONG tx_head, tx_tail, rx_head, rx_tail;
    NETPACKETQUEUE rxq; /* NULL: Windows has no receive queue now */
    BOOLEAN rx_armed;   /* Windows asked to be told when a packet arrives */
    BOOLEAN up;         /* the session is up */
    struct op8net_counts n;
};

/* (the adapter's context: the queues outlive the adapter, so it only points at them) */
typedef struct {
    struct op8net *net;
} NET;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(NET, Net)

typedef struct {
    struct op8net *net;
    const NET_RING_COLLECTION *rings;
    NET_EXTENSION va;
} QUEUE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(QUEUE, Queue)

/* ---- transmit: Windows -> the modem's thread (IP packets, no link-layer header) ---- */

static void TxAdvance(NETPACKETQUEUE q)
{
    QUEUE *c = Queue(q);
    struct op8net *n = c->net;
    NET_RING *pr = NetRingCollectionGetPacketRing(c->rings), *fr = NetRingCollectionGetFragmentRing(c->rings);
    BOOLEAN any = FALSE;
    KIRQL irql;

    for (UINT32 i = pr->BeginIndex; i != pr->EndIndex; i = NetRingIncrementIndex(pr, i)) {
        NET_PACKET *p = NetRingGetPacketAtIndex(pr, i);
        if (p->Ignore)
            continue;
        KeAcquireSpinLock(&n->lock, &irql);
        if (!n->up) {
            /* (no session: nowhere to send it) */
        } else if (n->tx_head - n->tx_tail >= TXQ) {
            n->n.tx_lost++;
        } else {
            UCHAR *slot = n->tx[n->tx_head % TXQ];
            ULONG at = 0;
            UINT32 fi = p->FragmentIndex;
            for (UINT16 k = 0; k < p->FragmentCount; k++, fi = NetRingIncrementIndex(fr, fi)) {
                NET_FRAGMENT *f = NetRingGetFragmentAtIndex(fr, fi);
                ULONG len = (ULONG)f->ValidLength;
                if (at + len > FRAME) {
                    at = FRAME + 1;
                    break;
                }
                RtlCopyMemory(slot + at, NetExtensionGetFragmentVirtualAddressOffset(f, &c->va, fi), len);
                at += len;
            }
            if (at == 0 || at > FRAME) {
                n->n.tx_lost++;
            } else {
                n->tx_len[n->tx_head % TXQ] = (USHORT)at;
                n->tx_head++;
                any = TRUE;
            }
        }
        KeReleaseSpinLock(&n->lock, irql);
    }
    /* every packet is copied or counted as lost: all of them and their fragments go back to Windows */
    pr->BeginIndex = pr->EndIndex;
    fr->BeginIndex = fr->EndIndex;
    if (any)
        KeSetEvent(n->wake, IO_NO_INCREMENT, FALSE);
}

static void TxNotify(NETPACKETQUEUE q, BOOLEAN enabled)
{
    /* (TxAdvance returns every packet at once: there is never a later completion to tell Windows about) */
    UNREFERENCED_PARAMETER(q);
    UNREFERENCED_PARAMETER(enabled);
}

static void TxCancel(NETPACKETQUEUE q)
{
    QUEUE *c = Queue(q);
    NET_RING *pr = NetRingCollectionGetPacketRing(c->rings), *fr = NetRingCollectionGetFragmentRing(c->rings);
    pr->BeginIndex = pr->EndIndex;
    fr->BeginIndex = fr->EndIndex;
}

static NTSTATUS CreateTx(NETADAPTER adapter, NETTXQUEUE_INIT *init)
{
    struct op8net *n = Net(adapter)->net;
    NET_PACKET_QUEUE_CONFIG cfg;
    NET_EXTENSION_QUERY query;
    WDF_OBJECT_ATTRIBUTES attrs;
    NETPACKETQUEUE q;
    NTSTATUS s;

    NET_PACKET_QUEUE_CONFIG_INIT(&cfg, TxAdvance, TxNotify, TxCancel);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, QUEUE);
    s = NetTxQueueCreate(init, &attrs, &cfg, &q);
    if (!NT_SUCCESS(s))
        return s;
    Queue(q)->net = n;
    Queue(q)->rings = NetTxQueueGetRingCollection(q);
    NET_EXTENSION_QUERY_INIT(&query, NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
                             NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1, NetExtensionTypeFragment);
    NetTxQueueGetExtension(q, &query, &Queue(q)->va);
    if (!Queue(q)->va.Enabled)
        return STATUS_NOT_SUPPORTED; /* (no virtual addresses: nothing to copy from) */
    n->n.tx_queues++;
    return STATUS_SUCCESS;
}

/* ---- receive: the modem's thread -> Windows ---- */

static void RxAdvance(NETPACKETQUEUE q)
{
    QUEUE *c = Queue(q);
    struct op8net *n = c->net;
    NET_RING *pr = NetRingCollectionGetPacketRing(c->rings), *fr = NetRingCollectionGetFragmentRing(c->rings);
    KIRQL irql;

    while (pr->BeginIndex != pr->EndIndex && fr->BeginIndex != fr->EndIndex) {
        NET_FRAGMENT *f = NetRingGetFragmentAtIndex(fr, fr->BeginIndex);
        NET_PACKET *p = NetRingGetPacketAtIndex(pr, pr->BeginIndex);
        ULONG len = 0;
        BOOLEAN fits = FALSE;
        KeAcquireSpinLock(&n->lock, &irql);
        if (n->rx_tail != n->rx_head) {
            len = n->rx_len[n->rx_tail % RXQ];
            fits = f->Offset + len <= f->Capacity;
            /* (Windows set the fragment's offset, the room it keeps in front of the data) */
            if (fits)
                RtlCopyMemory(NetExtensionGetFragmentVirtualAddressOffset(f, &c->va, fr->BeginIndex),
                              n->rx[n->rx_tail % RXQ], len);
            else
                n->n.rx_lost++;
            n->rx_tail++;
        }
        KeReleaseSpinLock(&n->lock, irql);
        if (len == 0)
            break; /* nothing waits */
        if (!fits)
            continue; /* (counted above; the fragment stays for the next frame) */
        f->ValidLength = len;
        RtlZeroMemory(p, sizeof(*p));
        p->FragmentIndex = fr->BeginIndex;
        p->FragmentCount = 1;
        fr->BeginIndex = NetRingIncrementIndex(fr, fr->BeginIndex);
        pr->BeginIndex = NetRingIncrementIndex(pr, pr->BeginIndex);
    }
}

static void RxNotify(NETPACKETQUEUE q, BOOLEAN enabled)
{
    struct op8net *n = Queue(q)->net;
    BOOLEAN waiting;
    KIRQL irql;
    KeAcquireSpinLock(&n->lock, &irql);
    waiting = enabled && n->rx_tail != n->rx_head;
    n->rx_armed = enabled && !waiting;
    KeReleaseSpinLock(&n->lock, irql);
    if (waiting)
        NetRxQueueNotifyMoreReceivedPacketsAvailable(q); /* (a frame came in between: Windows looks again at once) */
}

static void RxCancel(NETPACKETQUEUE q)
{
    QUEUE *c = Queue(q);
    NET_RING *pr = NetRingCollectionGetPacketRing(c->rings), *fr = NetRingCollectionGetFragmentRing(c->rings);
    for (; pr->BeginIndex != pr->EndIndex; pr->BeginIndex = NetRingIncrementIndex(pr, pr->BeginIndex))
        NetRingGetPacketAtIndex(pr, pr->BeginIndex)->Ignore = 1;
    fr->BeginIndex = fr->EndIndex;
}

static void RxGone(WDFOBJECT q)
{
    struct op8net *n = Queue(q)->net;
    KIRQL irql;
    KeAcquireSpinLock(&n->lock, &irql);
    if (n->rxq == (NETPACKETQUEUE)q)
        n->rxq = NULL;
    n->rx_armed = FALSE;
    KeReleaseSpinLock(&n->lock, irql);
}

static NTSTATUS CreateRx(NETADAPTER adapter, NETRXQUEUE_INIT *init)
{
    struct op8net *n = Net(adapter)->net;
    NET_PACKET_QUEUE_CONFIG cfg;
    NET_EXTENSION_QUERY query;
    WDF_OBJECT_ATTRIBUTES attrs;
    NETPACKETQUEUE q;
    NTSTATUS s;
    KIRQL irql;

    NET_PACKET_QUEUE_CONFIG_INIT(&cfg, RxAdvance, RxNotify, RxCancel);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, QUEUE);
    attrs.EvtCleanupCallback = RxGone;
    s = NetRxQueueCreate(init, &attrs, &cfg, &q);
    if (!NT_SUCCESS(s))
        return s;
    Queue(q)->net = n;
    Queue(q)->rings = NetRxQueueGetRingCollection(q);
    NET_EXTENSION_QUERY_INIT(&query, NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
                             NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1, NetExtensionTypeFragment);
    NetRxQueueGetExtension(q, &query, &Queue(q)->va);
    if (!Queue(q)->va.Enabled)
        return STATUS_NOT_SUPPORTED;
    KeAcquireSpinLock(&n->lock, &irql);
    n->rxq = q;
    n->rx_armed = FALSE;
    n->n.rx_queues++;
    KeReleaseSpinLock(&n->lock, irql);
    return STATUS_SUCCESS;
}

/* ---- the modem's thread ---- */

ULONG Op8NetTake(struct op8net *n, UCHAR *frame, ULONG size)
{
    ULONG len = 0;
    KIRQL irql;
    KeAcquireSpinLock(&n->lock, &irql);
    if (n->tx_tail != n->tx_head) {
        len = n->tx_len[n->tx_tail % TXQ];
        if (len <= size)
            RtlCopyMemory(frame, n->tx[n->tx_tail % TXQ], len);
        else
            len = 0;
        n->tx_tail++;
    }
    KeReleaseSpinLock(&n->lock, irql);
    return len;
}

void Op8NetGive(struct op8net *n, const UCHAR *frame, ULONG length)
{
    KIRQL irql;
    KeAcquireSpinLock(&n->lock, &irql);
    if (!n->rxq || length == 0 || length > FRAME || n->rx_head - n->rx_tail >= RXQ) {
        n->n.rx_lost++;
    } else {
        RtlCopyMemory(n->rx[n->rx_head % RXQ], frame, length);
        n->rx_len[n->rx_head % RXQ] = (USHORT)length;
        n->rx_head++;
        if (n->rx_armed) {
            /* (under the lock: RxGone cannot take the queue away meanwhile) */
            n->rx_armed = FALSE;
            NetRxQueueNotifyMoreReceivedPacketsAvailable(n->rxq);
        }
    }
    KeReleaseSpinLock(&n->lock, irql);
}

/* (the adapter's link state is the class extension's to tell Windows, from our MBIM answers) */
void Op8NetLink(struct op8net *n, BOOLEAN up)
{
    KIRQL irql;
    KeAcquireSpinLock(&n->lock, &irql);
    n->up = up;
    if (!up) {
        n->tx_tail = n->tx_head;
        n->rx_tail = n->rx_head;
    }
    KeReleaseSpinLock(&n->lock, irql);
}

void Op8NetCounts(struct op8net *n, struct op8net_counts *out) { *out = n->n; }

/* ---- the adapter ---- */

NTSTATUS Op8NetCreate(PKEVENT wake, struct op8net **out)
{
    struct op8net *n = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*n), 'ndm8');
    *out = NULL;
    if (!n)
        return STATUS_INSUFFICIENT_RESOURCES;
    n->tx = ExAllocatePool2(POOL_FLAG_NON_PAGED, (SIZE_T)TXQ * FRAME, 'ndm8');
    n->rx = ExAllocatePool2(POOL_FLAG_NON_PAGED, (SIZE_T)RXQ * FRAME, 'ndm8');
    if (!n->tx || !n->rx) {
        Op8NetFree(n);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    KeInitializeSpinLock(&n->lock);
    n->wake = wake;
    *out = n;
    return STATUS_SUCCESS;
}

void Op8NetFree(struct op8net *n)
{
    if (n->tx)
        ExFreePoolWithTag(n->tx, 'ndm8');
    if (n->rx)
        ExFreePoolWithTag(n->rx, 'ndm8');
    ExFreePoolWithTag(n, 'ndm8');
}

/* The adapter object goes (after its queues): the device's queues stay, without an adapter. */
static void AdapterGone(WDFOBJECT adapter)
{
    struct op8net *n = Net(adapter)->net;
    KIRQL irql;
    if (!n)
        return;
    KeAcquireSpinLock(&n->lock, &irql);
    if (n->adapter == (NETADAPTER)adapter) {
        n->adapter = NULL;
        n->rxq = NULL;
        n->rx_armed = FALSE;
    }
    KeReleaseSpinLock(&n->lock, irql);
}

NTSTATUS Op8NetAdapterCreate(struct op8net *n, NETADAPTER_INIT *init, NETADAPTER *out)
{
    NET_ADAPTER_DATAPATH_CALLBACKS callbacks;
    WDF_OBJECT_ATTRIBUTES attrs;
    NETADAPTER adapter;
    NTSTATUS s;
    KIRQL irql;

    if (n->adapter)
        return STATUS_DEVICE_BUSY; /* (one session, one adapter) */
    NET_ADAPTER_DATAPATH_CALLBACKS_INIT(&callbacks, CreateTx, CreateRx);
    NetAdapterInitSetDatapathCallbacks(init, &callbacks);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, NET);
    attrs.EvtCleanupCallback = AdapterGone;
    s = NetAdapterCreate(init, &attrs, &adapter);
    if (!NT_SUCCESS(s))
        return s;
    Net(adapter)->net = n;
    KeAcquireSpinLock(&n->lock, &irql);
    n->adapter = adapter;
    n->n.adapters++;
    KeReleaseSpinLock(&n->lock, irql);
    *out = adapter;
    return STATUS_SUCCESS;
}

NTSTATUS Op8NetAdapterStart(struct op8net *n, NETADAPTER adapter)
{
    NET_ADAPTER_LINK_LAYER_CAPABILITIES link;
    NET_ADAPTER_TX_CAPABILITIES tx;
    NET_ADAPTER_RX_CAPABILITIES rx;

    UNREFERENCED_PARAMETER(n);
    /* (the most the link can carry, as the sample says it: 1 Gbit/s each way) */
    NET_ADAPTER_LINK_LAYER_CAPABILITIES_INIT(&link, 1000000000ull, 1000000000ull);
    NetAdapterSetLinkLayerCapabilities(adapter, &link);
    NetAdapterSetLinkLayerMtuSize(adapter, FRAME);
    NET_ADAPTER_TX_CAPABILITIES_INIT(&tx, 1);
    NET_ADAPTER_RX_CAPABILITIES_INIT_SYSTEM_MANAGED(&rx, FRAME, 1);
    NetAdapterSetDataPathCapabilities(adapter, &tx, &rx);
    return NetAdapterStart(adapter);
}
