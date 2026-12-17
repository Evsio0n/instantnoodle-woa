/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
/* op8vd4 HFI queues. Layout:
   table header = iris_hfi_queue.h:125-166 (version, size, qhdr0_offset, qhdr_size, num_q, num_active_q,
   u64 device_addr, name[256]) = 288 bytes; queue header = struct hfi_queue_header, venus hfi_venus.c:57-72
   (14 words); ring = IFACEQ_QUEUE_SIZE 1024*50*16 bytes (hfi_venus.c:36-44, 79-95); rings follow the table at 456.

   vd4 changes (the D3 QUEUE_BAD fix, see hfi_queue.c): the receive path follows venus_read_queue
   (hfi_venus.c:239-342) and reports "not ready yet" separately from "corrupt"; the send path takes the Linux
   `sync` flag (venus_iface_cmdq_write_nolock, hfi_venus.c:391-428). */
#include <stdint.h>
#include <stddef.h>

enum {
    VenusRingCount = 3, VenusHeaderWords = 14,
    VenusRingBytes = 1024 * 50 * 16, VenusRingWords = VenusRingBytes / 4,
    VenusSfrBytes = 4096, VenusTraceBytes = 4096,
    VenusPacketMax = 1024 * 12            /* IFACEQ_VAR_HUGE_PKT_SIZE, hfi_venus.c:47 */
};
typedef struct {
    uint32_t Active, DeviceStart, Type, Words, PacketSize, Drops;   /* status, start_addr, type, q_size, ... */
    uint32_t RxWatermark, TxWatermark, RxRequested, TxRequested;
    uint32_t RxIrqStatus, TxIrqStatus, Read, Write;
} VENUS_QUEUE_HEADER;
typedef struct {
    uint32_t Version, Bytes, HeaderOffset, HeaderBytes, Queues, ActiveQueues;
    uint64_t HostCookie;
    char Name[256];
    VENUS_QUEUE_HEADER Header[VenusRingCount];
} VENUS_QUEUE_TABLE;
enum {
    VenusRingOffset = sizeof(VENUS_QUEUE_TABLE),
    VenusArenaUsed = VenusRingOffset + VenusRingBytes * VenusRingCount,
    VenusQueuesRounded = (VenusArenaUsed + 4095) & ~4095,
    VenusArenaBytes = (VenusQueuesRounded + VenusSfrBytes + VenusTraceBytes + 0xfffff) & ~0xfffff,
    VenusSfrOffset = VenusArenaBytes - VenusSfrBytes - VenusTraceBytes
};
_Static_assert(sizeof(VENUS_QUEUE_HEADER) == 56, "queue header");
_Static_assert(sizeof(VENUS_QUEUE_TABLE) == 456, "queue table");
_Static_assert(VenusArenaBytes == 0x300000 && VenusSfrOffset == 0x2FE000, "arena");

/* Linux queue ids in qhdr->type (hfi_venus.c:27-29, 38, 765, 823-827). */
enum { VenusQueueTypeDefault = 0x01010000u, VenusCtrlToHostMsg = 1u };

typedef struct {
    volatile VENUS_QUEUE_TABLE *Table;
    volatile uint32_t *Ring[VenusRingCount];
} VENUS_HFI_QUEUES;

enum venus_queue_result {
    VenusQueueOk,            /* one packet copied and consumed */
    VenusQueueEmpty,         /* read == write: -ENODATA (hfi_venus.c:278-284), rx_req re-armed */
    VenusQueueFull,          /* send: -ENOSPC (hfi_venus.c:197-202) */
    VenusQueueShortBuffer,   /* caller's buffer smaller than VenusPacketMax */
    VenusQueueInvalid,       /* header unusable: -EINVAL before touching the ring (q_size / rd_ptr checks) */
    VenusQueueNotReady,      /* size word 0, or the copied header disagrees with it, or it runs past write:
                                -EINVAL in Linux (hfi_venus.c:292-294, 308-310) -- nothing is consumed and the
                                same packet is retried on the next poll */
    VenusQueueDropped        /* size > 12 KiB or read index past q_size: read = write, -EBADMSG (:311-315) */
};

/* Filled by venus_queue_receive for every result other than Ok/Empty (for the D4 bad-receive record). */
typedef struct {
    uint32_t Header[VenusHeaderWords];   /* the queue header as read */
    uint32_t Ring[8];                    /* ring words at the read index */
    uint32_t SizeWord, Copied0;          /* ring[rd] before the copy, packet[0] after it */
} VENUS_RECV_DIAG;

int venus_queue_initialize(VENUS_HFI_QUEUES *queues, volatile void *memory, size_t bytes);
/* Stage the three firmware descriptors in a newly initialized, exclusively
   mapped table before giving the controller its address. */
int venus_queue_stage_rings(VENUS_HFI_QUEUES *queues, uint64_t logical);
/* sync != 0: also set rx_req on the message queue after the write (hfi_venus.c:414-422). */
enum venus_queue_result venus_queue_send(VENUS_HFI_QUEUES *queues, const uint32_t *packet,
                                         size_t bytes, int sync, int *notify);
enum venus_queue_result venus_queue_receive(VENUS_HFI_QUEUES *queues, unsigned queue,
                                            uint32_t *packet, size_t capacity,
                                            size_t *bytes, int *notify, VENUS_RECV_DIAG *diag);
