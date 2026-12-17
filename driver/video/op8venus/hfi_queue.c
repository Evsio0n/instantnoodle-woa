/* SPDX-License-Identifier: GPL-2.0-only */
/* op8vd4 HFI queues (layout and initialisation as in the earlier op8vd3 probe, name "op8vd4").

   The D3 QUEUE_BAD (#1676): after SYS_INIT_DONE (798 words) the message queue write index was 834, i.e. the
   36-word (144-byte) SYS_PROPERTY_INFO image-version reply (hdr 8 + num_properties 4 + property 4 + 128-byte
   string, hfi_msgs.h:113-118, VER_STR_SZ 128) was published but our receive returned non-Ok on the poll ~1 ms
   after GET_PROPERTY, and Wait() treated that as fatal and stopped polling. The vd3 receive was stricter than
   Linux in four ways that can all fire on a packet whose write index is visible before its payload:
     - it required status == 1 and q_size == ring size (Linux checks neither; it bounds q_size only),
     - size % 4 != 0 or size < 8 -> Invalid (Linux: dwords = size >> 2; dwords == 0 -> -EINVAL, nothing consumed),
     - size / 4 > used words -> Invalid (Linux has no such check),
     - any non-Ok was fatal (Linux simply retries on the next interrupt: venus_isr_thread, hfi_venus.c:1090-1130).
   vd4 mirrors venus_read_queue (hfi_venus.c:239-342):
     q_size > IFACEQ_QUEUE_SIZE/4 -> Invalid (:262-263); rd == wr -> rx_req = recv_request, Empty (:278-284);
     rd_ptr outside the ring -> Invalid (:286-290); dwords = *rd_ptr >> 2, 0 -> NotReady (:292-294);
     dwords*4 <= 12 KiB && rd <= q_size -> copy with wrap, then (pkt->size >> 2) != dwords -> NotReady (:297-310);
     otherwise drop: read = write_idx, Dropped (-EBADMSG, :311-315); then read_idx = new, rx_req = (rd != wr) ? 0 :
     recv_request, tx_req reported (:317-337).
   One conservative extra: a packet that runs past the published write index is NotReady (not consumed) instead of
   being copied from stale ring words. NotReady never consumes, so the caller retries; op8vd4 declares the queue
   bad only if the same read index stays NotReady for 100 ms.

   The fence is "dsb sy" in kernel mode: the arena is a write-combined (Normal non-cacheable) mapping read by a
   non-coherent device (rmb/wmb/mb in Linux). */
#include "hfi_queue.h"
#ifdef _KERNEL_MODE
#include <ntddk.h>
#define queue_fence() __asm__ volatile("dsb sy" ::: "memory")
#else
#include <stdatomic.h>
#define queue_fence() atomic_thread_fence(memory_order_seq_cst)
#endif

int venus_queue_initialize(VENUS_HFI_QUEUES *queues, volatile void *memory, size_t bytes)
{
    if (!queues || !memory || ((uintptr_t)memory & 7) || bytes != VenusArenaBytes) return 0;
    volatile uint32_t *words = memory;
    for (size_t i=0; i<bytes/sizeof(*words); ++i) words[i]=0;
    volatile VENUS_QUEUE_TABLE *table=memory;
    table->Bytes=sizeof(*table);
    table->HeaderOffset=offsetof(VENUS_QUEUE_TABLE,Header);
    static const char ownerName[]="op8vd4";
    for (size_t i=0; i<sizeof(ownerName); ++i) table->Name[i]=ownerName[i];
    /* No host pointer is shared. Keep the optional trace page zero and all
       device addresses unpublished until the device owns its translations. */
    words[VenusSfrOffset/4]=VenusSfrBytes;
    table->HeaderBytes=sizeof(VENUS_QUEUE_HEADER);
    table->Queues=table->ActiveQueues=VenusRingCount;
    for (unsigned i=0;i<VenusRingCount;++i) {
        volatile VENUS_QUEUE_HEADER *q=&table->Header[i];
        q->Active=1;                                   /* venus_set_qhdr_defaults, hfi_venus.c:764-770 */
        q->Type=VenusQueueTypeDefault | i;             /* :765, 823-827 */
        q->Words=VenusRingWords;                       /* :766 */
        q->RxWatermark=q->TxWatermark=1;
        q->RxRequested=i!=2;                           /* :770, dbg queue 0 at :843 */
        queues->Ring[i]=words+VenusRingOffset/sizeof(*words)+i*VenusRingWords;
    }
    queue_fence();
    queues->Table=table;
    return 1;
}

int venus_queue_stage_rings(VENUS_HFI_QUEUES *queues, uint64_t logical)
{
    if (!queues || !queues->Table || logical<0x25800000ULL ||
        logical>0xe0000000ULL-VenusArenaBytes || (logical&4095u)) return 0;
    volatile VENUS_QUEUE_TABLE *table=queues->Table;
    if (table->Bytes!=VenusRingOffset || table->HeaderBytes!=sizeof(VENUS_QUEUE_HEADER) ||
        table->Queues!=VenusRingCount || table->ActiveQueues!=VenusRingCount) return 0;
    for (unsigned i=0;i<VenusRingCount;i++) {
        volatile VENUS_QUEUE_HEADER *q=&table->Header[i];
        size_t offset=VenusRingOffset+i*VenusRingBytes;
        if (queues->Ring[i]!=(volatile uint32_t *)((volatile uint8_t *)table+offset) ||
            q->Active!=1 || q->Words!=VenusRingWords || q->Read || q->Write || q->DeviceStart)
            return 0;
    }
    for (unsigned i=0;i<VenusRingCount;i++)
        table->Header[i].DeviceStart=(uint32_t)(logical+VenusRingOffset+i*VenusRingBytes);
    queue_fence();
    return 1;
}

/* venus_write_queue (hfi_venus.c:162-237) + venus_iface_cmdq_write_nolock (:391-428). */
enum venus_queue_result venus_queue_send(VENUS_HFI_QUEUES *queues,const uint32_t *packet,
                                         size_t bytes,int sync,int *notify)
{
    if (!notify) return VenusQueueInvalid;
    *notify=0;
    if (!queues || !queues->Table || !queues->Ring[0] || !packet || bytes<8 || (bytes & 3) ||
        bytes>VenusPacketMax || packet[0]!=bytes) return VenusQueueInvalid;
    volatile VENUS_QUEUE_HEADER *q=&queues->Table->Header[0];
    uint32_t dwords=(uint32_t)(bytes/4);
    uint32_t rd=q->Read, wr=q->Write, qsize=q->Words;
    queue_fence();                                     /* rmb() :188 */
    if (qsize>VenusRingWords || !qsize || rd>=qsize || wr>=qsize) return VenusQueueInvalid;   /* :190-191 */
    uint32_t empty=wr>=rd ? qsize-(wr-rd) : rd-wr;     /* :193-196 */
    if (empty<=dwords) {                               /* :198-202 */
        q->TxRequested=1;
        queue_fence();
        return VenusQueueFull;
    }
    q->TxRequested=0;                                  /* :205-207 */
    queue_fence();
    for (uint32_t i=0;i<dwords;++i) {                  /* :216-225, with wrap */
        queues->Ring[0][wr]=packet[i];
        if (++wr==qsize) wr=0;
    }
    queue_fence();                                     /* wmb() :228 */
    q->Write=wr;
    *notify=q->RxRequested!=0;                         /* :230-231 */
    queue_fence();                                     /* mb() :234 */
    if (sync) {                                        /* :414-422 */
        queues->Table->Header[1].RxRequested=1;
        queue_fence();
    }
    return VenusQueueOk;
}

static void diag_fill(volatile VENUS_QUEUE_HEADER *q, volatile uint32_t *ring, uint32_t rd, uint32_t qsize,
                      VENUS_RECV_DIAG *diag)
{
    if (!diag) return;
    volatile uint32_t *h=(volatile uint32_t *)q;
    for (unsigned i=0;i<VenusHeaderWords;++i) diag->Header[i]=h[i];
    for (unsigned i=0;i<8;++i) diag->Ring[i]=(rd+i<qsize) ? ring[rd+i] : 0xFFFFFFFFu;
}

/* venus_read_queue (hfi_venus.c:239-342); queue 1 = message, 2 = debug. */
enum venus_queue_result venus_queue_receive(VENUS_HFI_QUEUES *queues,unsigned queue,
                                            uint32_t *packet,size_t capacity,
                                            size_t *bytes,int *notify,VENUS_RECV_DIAG *diag)
{
    if (!bytes || !notify) return VenusQueueInvalid;
    *bytes=0; *notify=0;
    if (!queues || !queues->Table || queue<1 || queue>2 || !queues->Ring[queue] || !packet)
        return VenusQueueInvalid;
    if (capacity<VenusPacketMax) return VenusQueueShortBuffer;
    volatile VENUS_QUEUE_HEADER *q=&queues->Table->Header[queue];
    volatile uint32_t *ring=queues->Ring[queue];
    uint32_t type=q->Type, rd=q->Read, wr=q->Write, qsize=q->Words;
    if (qsize>VenusRingWords) { diag_fill(q,ring,0,0,diag); return VenusQueueInvalid; }   /* :262-263 */
    queue_fence();                                     /* rmb() :266 */
    uint32_t recv_request=(type & VenusCtrlToHostMsg) ? 1u : 0u;   /* :268-276 */
    if (rd==wr) {                                      /* :278-284 */
        q->RxRequested=recv_request;
        queue_fence();
        return VenusQueueEmpty;
    }
    if (rd>=qsize) { diag_fill(q,ring,0,0,diag); return VenusQueueInvalid; }   /* rd_ptr bound, :286-290 */
    uint32_t size=ring[rd], dwords=size>>2;            /* :292 */
    if (diag) diag->SizeWord=size;
    if (!dwords) { diag_fill(q,ring,rd,qsize,diag); return VenusQueueNotReady; }   /* :293-294 */
    uint32_t used=wr>=rd ? wr-rd : qsize-rd+wr;
    uint32_t newrd;
    enum venus_queue_result result=VenusQueueOk;
    if (dwords*4u<=VenusPacketMax && rd<=qsize) {      /* :297 */
        if (wr<qsize && dwords>used) { diag_fill(q,ring,rd,qsize,diag); return VenusQueueNotReady; }
        newrd=rd;
        for (uint32_t i=0;i<dwords;++i) {              /* :298-307, copy with wrap */
            packet[i]=ring[newrd];
            if (++newrd==qsize) newrd=0;
        }
        if (diag) diag->Copied0=packet[0];
        if ((packet[0]>>2)!=dwords) { diag_fill(q,ring,rd,qsize,diag); return VenusQueueNotReady; }   /* :308-310 */
        *bytes=dwords*4u;
    } else {                                           /* bad packet received, dropping (:311-315) */
        diag_fill(q,ring,rd,qsize,diag);
        newrd=q->Write;
        result=VenusQueueDropped;
    }
    queue_fence();                                     /* rmb() :318 */
    q->Read=newrd;                                     /* :320 */
    queue_fence();                                     /* wmb() :322 */
    rd=q->Read; wr=q->Write;                           /* :324-327 */
    queue_fence();
    q->RxRequested=(rd!=wr) ? 0u : recv_request;       /* :329-332 */
    *notify=q->TxRequested!=0;                         /* :334 */
    queue_fence();                                     /* mb() :337 */
    return result;
}
