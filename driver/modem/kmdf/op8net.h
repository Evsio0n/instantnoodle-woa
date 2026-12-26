/* SPDX-License-Identifier: MIT */
/*
 * op8net.h -- the modem's data session as the network adapter of Windows' cellular interface: raw IP packets, no link-layer
 * address; the class extension says when the link is up. op8net.c is the NetAdapterCx side; op8mdm.c owns the device and
 * the modem's thread.
 */
#pragma once

struct op8net;

struct op8net_counts {
    ULONG tx_queues, rx_queues; /* queues Windows made */
    ULONG tx_lost, rx_lost;     /* packets that did not fit the two queues between Windows and the modem's thread */
    ULONG adapters;             /* adapters made */
};

/* The two packet queues, which live as long as the device (`wake` is set when Windows sent a packet); freed with
   Op8NetFree once the device object goes. */
NTSTATUS Op8NetCreate(PKEVENT wake, struct op8net **net);
void Op8NetFree(struct op8net *net);
/* The modem's thread: the next packet Windows sent (0: none), a packet for Windows, the session up or gone (packets
   still queued are dropped). */
ULONG Op8NetTake(struct op8net *net, UCHAR *packet, ULONG size);
void Op8NetGive(struct op8net *net, const UCHAR *packet, ULONG length);
void Op8NetLink(struct op8net *net, BOOLEAN up);
void Op8NetCounts(struct op8net *net, struct op8net_counts *out);
