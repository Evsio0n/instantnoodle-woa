/* SPDX-License-Identifier: MIT */
/* op8net_internal.h -- constants and types of op8net.c */
#pragma once
#include <ntddk.h>
#include <wdf.h>
#include <netadaptercx.h>
#include <net/virtualaddress.h>

C_ASSERT(NetFunctionTableNumEntries == 122);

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
