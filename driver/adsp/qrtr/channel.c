/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md
 * and LICENSE-APSL-2.0.txt. */
/*
 * Service discovery only. The LPASS reader supplies GLINK frames and
 * transmit credit. Publish announcements to op8qrtr on the ADSP edge.
 * Channel IDs and receive intents belong to one open generation.
 */
#include "channel.h"
#include "../../qrtr/hk_qrtr_wire.h"
#include <string.h>

#define AQ_INITIAL_RX 3u
#define AQ_LOCAL_NODE 1u
#define AQ_CTRL       HK_QRTR_WIRE_PORT_CONTROL

static inline void aq_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

void aq_init(struct aq_channel *q, aq_emit_fn emit, void *owner)
{
    memset(q, 0, sizeof(*q));
    q->emit = emit;
    q->owner = owner;
    q->lcid = 2;
}

static inline bool aq_msg(struct aq_channel *q, uint16_t cmd, uint16_t id, uint32_t arg, const void *body,
                          unsigned bytes)
{
    return q->emit(q->owner, cmd, id, arg, body, bytes);
}

static inline void aq_queue(struct aq_channel *q, uint32_t type, uint32_t from, uint32_t node, uint32_t to, uint32_t a,
                            uint32_t b)
{
    struct aq_packet *p = &q->out[(q->head + q->count) % AQ_OUT_COUNT];
    *p = (struct aq_packet){type, from, node, to, a, b};
    ++q->count;
}

static inline void aq_flush_packet(struct aq_channel *q, uint32_t now)
{
    if (!q->count)
        return;
    for (unsigned i = 0; i < AQ_PEER_COUNT; ++i) {
        struct aq_peer *peer = &q->peer[i];
        if (!peer->present || !peer->available || peer->size < 52)
            continue;
        struct aq_packet *p = &q->out[q->head];
        uint8_t b[60] = {0};
        aq_u32(b, 52);
        aq_u32(b + 8, 1);
        aq_u32(b + 12, p->type);
        aq_u32(b + 16, AQ_LOCAL_NODE);
        aq_u32(b + 20, p->from_port);
        aq_u32(b + 28, 20);
        aq_u32(b + 32, p->to_node);
        aq_u32(b + 36, p->to_port);
        aq_u32(b + 40, p->type);
        aq_u32(b + 44, p->arg0);
        aq_u32(b + 48, p->arg1);
        if (aq_msg(q, 9, q->lcid, peer->id, b, sizeof(b))) {
            peer->available = false;
            q->head = (q->head + 1) % AQ_OUT_COUNT;
            --q->count;
            ++q->sent;
        }
        return;
    }
    if (!q->request_pending && (!q->retry_at || (int32_t)(now - q->retry_at) >= 0) &&
        aq_msg(q, 7, q->lcid, 52, NULL, 0)) {
        q->request_pending = true;
        q->retry_at = 0;
    }
}

/* Publication, confirmed delivery and receive credit are committed once. When a HELLO
 * reply or delivery confirmation finds the transmit queue full, the intent stays unacknowledged for retry. */
static inline bool aq_input(struct aq_channel *q, const uint8_t *b, unsigned n)
{
    struct hk_qrtr_wire_datagram d;
    struct hk_qrtr_wire_control c;
    if (!QrApi.decode(QrToken, b, n, AQ_MAX_FRAME, &d)) {
        ++q->invalid;
        return true;
    }
    if (d.to_node != AQ_LOCAL_NODE && d.to_node != UINT32_MAX)
        return true;
    if (!d.from_node || d.from_node == UINT32_MAX) {
        ++q->invalid;
        return true;
    }
    bool control = d.to_port == AQ_CTRL;
    if (control &&
        (hk_qrtr_wire_control_decode(&d, &c) || (d.type != HK_QRTR_WIRE_DATA && d.type != c.command) ||
         ((c.command == HK_QRTR_WIRE_NEW_SERVER || c.command == HK_QRTR_WIRE_DEL_SERVER) && d.payload_length < 20))) {
        ++q->invalid;
        return true;
    }
    if (d.type == HK_QRTR_WIRE_RESUME_TX &&
        (d.payload_length < 12 || hk_qrtr_wire_le32(d.payload) != HK_QRTR_WIRE_RESUME_TX)) {
        ++q->invalid;
        return true;
    }
    bool hello = control && c.command == HK_QRTR_WIRE_HELLO && !q->hello_sent;
    bool confirm = d.confirm && d.type != HK_QRTR_WIRE_RESUME_TX;
    if (AQ_OUT_COUNT - q->count < (unsigned)hello + (unsigned)confirm)
        return false;
    if (confirm)
        aq_queue(q, HK_QRTR_WIRE_RESUME_TX, d.to_port, d.from_node, d.from_port, d.to_node, d.to_port);
    ++q->packets;
    if (d.type == HK_QRTR_WIRE_RESUME_TX) {
        ++q->resumes;
        return true;
    }
    if (!control)
        return true;
    switch (c.command) {
    case HK_QRTR_WIRE_HELLO:
        q->peer_node = d.from_node;
        if (hello) {
            aq_queue(q, HK_QRTR_WIRE_HELLO, AQ_CTRL, d.from_node, AQ_CTRL, 0, 0);
            q->hello_sent = true;
            ++q->changed;
        }
        break;
    case HK_QRTR_WIRE_NEW_SERVER:
    case HK_QRTR_WIRE_DEL_SERVER:
        if (op8_qrtr_server_event(&q->directory, c.command == HK_QRTR_WIRE_NEW_SERVER, c.words[0], c.words[1],
                                  c.words[2], c.words[3]))
            ++q->changed;
        if (c.command == HK_QRTR_WIRE_NEW_SERVER)
            ++q->announces;
        break;
    case HK_QRTR_WIRE_BYE:
        op8_qrtr_forget(&q->directory, d.from_node, false);
        if (q->peer_node == d.from_node) {
            q->peer_node = 0;
            q->hello_sent = false;
        }
        ++q->changed;
        break;
    }
    return true;
}

void aq_close(struct aq_channel *q)
{
    if (q->closing)
        return;
    q->closing = true;
    q->up = false;
    ++q->closes;
    ++q->changed;
    q->head = q->count = 0;
    q->hello_sent = false;
    q->peer_node = 0;
    op8_qrtr_forget(&q->directory, 0, true);
}

static inline void aq_fault(struct aq_channel *q)
{
    ++q->invalid;
    aq_close(q);
}

static inline void aq_reopen(struct aq_channel *q)
{
    /* Never recycle an old local id during this boot: a delayed OPEN_ACK or
       CLOSE_ACK must not satisfy the next generation. */
    if (q->lcid == UINT16_MAX) {
        q->exhausted = true;
        ++q->changed;
        return;
    }
    ++q->lcid;
    memset(q->peer, 0, sizeof(q->peer));
    for (unsigned i = 0; i < AQ_RX_COUNT; ++i) {
        q->rx[i].phase = AQ_UNUSED;
        q->rx[i].fill = q->rx[i].left = 0;
    }
    q->open_sent = q->open_ack = q->peer_ack = q->closing = q->close_sent = false;
    q->peer_open = q->next_open;
    q->rcid = q->next_peer;
    q->peer_closed = q->close_acked = q->close_reply = q->next_open = false;
    q->intent_ack = q->intent_accept = q->request_pending = false;
    q->retry_at = 0;
}

void aq_tick(struct aq_channel *q, bool negotiated, bool reuse, uint32_t now)
{
    if (!negotiated || q->exhausted)
        return;
    if (q->closing) {
        if (q->close_reply) {
            if (!aq_msg(q, 11, q->rcid, 0, NULL, 0))
                return;
            q->close_reply = false;
        }
        if (q->open_sent && !q->close_sent) {
            if (!aq_msg(q, 3, q->lcid, 0, NULL, 0))
                return;
            q->close_sent = true;
        }
        if ((q->open_sent && !q->close_acked) || (q->peer_open && !q->peer_closed))
            return;
        aq_reopen(q);
        if (q->exhausted)
            return;
    }
    if (!q->open_sent) {
        if (!aq_msg(q, 2, q->lcid, 7, "IPCRTR", 7))
            return;
        q->open_sent = true;
    }
    if (q->peer_open && !q->peer_ack) {
        if (!aq_msg(q, 4, q->rcid, 0, NULL, 0))
            return;
        q->peer_ack = true;
    }
    if (!q->peer_ack || !q->open_ack)
        return;
    if (!q->up) {
        q->up = true;
        ++q->generation;
        ++q->changed;
        for (unsigned i = 0; i < AQ_INITIAL_RX; ++i)
            q->rx[i].phase = AQ_OFFER;
        aq_queue(q, HK_QRTR_WIRE_HELLO, AQ_CTRL, UINT32_MAX, AQ_CTRL, 0, 0);
    }
    aq_flush_packet(q, now);
    for (unsigned i = 0; i < AQ_RX_COUNT; ++i) {
        struct aq_rx *r = &q->rx[i];
        if (r->phase == AQ_COMPLETE) {
            if (!aq_input(q, r->data, r->fill))
                continue;
            r->phase = AQ_DONE;
        }
        if (r->phase == AQ_DONE) {
            if (!aq_msg(q, reuse ? 14 : 6, q->lcid, i + 1, NULL, 0))
                return;
            r->fill = r->left = 0;
            r->phase = reuse ? AQ_FREE : AQ_OFFER;
        }
        if (r->phase == AQ_OFFER) {
            uint32_t offer[2] = {AQ_MAX_FRAME, i + 1}; /* target is little endian ARM64 */
            if (!aq_msg(q, 5, q->lcid, 1, offer, sizeof(offer)))
                return;
            r->phase = AQ_FREE;
        }
    }
    if (q->intent_ack && aq_msg(q, 8, q->lcid, q->intent_accept, NULL, 0))
        q->intent_ack = false;
}

/* Return false when the frame belongs to APR, GLINK negotiation, or an
 * unrelated channel. Never pass a QRTR data frame to the APR parser. */
bool aq_frame(struct aq_channel *q, const uint8_t *b, unsigned n, uint32_t now)
{
    if (n < 8)
        return false;
    unsigned c = hk_qrtr_wire_le16(b), id = hk_qrtr_wire_le16(b + 2);
    uint32_t p = hk_qrtr_wire_le32(b + 4);
    if (c == 2) {
        if ((p & 0xffff) != 7 || n < 15 || memcmp(b + 8, "IPCRTR", 7))
            return false;
        if (q->closing) {
            if (!q->next_open || q->next_peer == id) {
                q->next_open = true;
                q->next_peer = (uint16_t)id;
            } else
                ++q->invalid;
        } else if (!q->peer_open || q->rcid == id) {
            q->peer_open = true;
            q->peer_ack = false;
            q->rcid = (uint16_t)id;
        } else
            ++q->invalid;
        return true;
    }
    if (c == 4 || c == 11) {
        if (id != q->lcid)
            return false;
        if (c == 4 && q->open_sent && !q->closing)
            q->open_ack = true;
        if (c == 11 && q->closing && q->close_sent)
            q->close_acked = true;
        return true;
    }
    if (!q->peer_open || id != q->rcid)
        return false;
    if (c == 3) {
        aq_close(q);
        q->peer_closed = q->close_reply = true;
        return true;
    }
    if (q->closing || q->exhausted)
        return true;
    switch (c) {
    case 5:
        if (p > (n - 8) / 8) {
            aq_fault(q);
            return true;
        }
        for (uint32_t j = 0; j < p; ++j) {
            uint32_t size = hk_qrtr_wire_le32(b + 8 + 8 * j), key = hk_qrtr_wire_le32(b + 12 + 8 * j);
            /* The largest item this discovery-only client sends is one
               52-byte control datagram. Tiny intents cannot carry it. */
            if (size < 52)
                continue;
            struct aq_peer *slot = NULL;
            for (unsigned i = 0; i < AQ_PEER_COUNT; ++i) {
                if (q->peer[i].present && q->peer[i].id == key) {
                    /* A duplicate announcement cannot return TX credit. */
                    slot = NULL;
                    break;
                }
                if (!q->peer[i].present && !slot)
                    slot = &q->peer[i];
            }
            if (slot)
                *slot = (struct aq_peer){key, size, true, true};
        }
        q->request_pending = false;
        break;
    case 6:
    case 14:
        for (unsigned i = 0; i < AQ_PEER_COUNT; ++i) {
            struct aq_peer *s = &q->peer[i];
            if (s->present && s->id == p && !s->available) {
                s->present = s->available = (c == 14);
                break;
            }
        }
        break;
    case 7:
        if (q->intent_ack) {
            aq_fault(q);
            break;
        }
        q->intent_accept = false;
        q->intent_ack = true;
        if (p && p <= AQ_MAX_FRAME) {
            for (unsigned i = AQ_INITIAL_RX; i < AQ_RX_COUNT; ++i)
                if (q->rx[i].phase == AQ_UNUSED) {
                    q->rx[i].phase = AQ_OFFER;
                    q->intent_accept = true;
                    break;
                }
        }
        break;
    case 8:
        if (!p) {
            q->request_pending = false;
            q->retry_at = now + 100;
        }
        break;
    case 9:
    case 12: {
        if (!q->up || !p || p > AQ_RX_COUNT || n < 16) {
            aq_fault(q);
            break;
        }
        struct aq_rx *r = &q->rx[p - 1];
        unsigned chunk = hk_qrtr_wire_le32(b + 8), left = hk_qrtr_wire_le32(b + 12);
        if (!chunk || chunk > n - 16 || n - 16 - chunk > 7 || chunk > AQ_MAX_FRAME - r->fill ||
            left > AQ_MAX_FRAME - r->fill - chunk ||
            (c == 9 ? r->phase != AQ_FREE : (r->phase != AQ_FILLING || r->left != chunk + left))) {
            aq_fault(q);
            break;
        }
        memcpy(r->data + r->fill, b + 16, chunk);
        r->fill += chunk;
        r->left = left;
        r->phase = left ? AQ_FILLING : AQ_COMPLETE;
        break;
    }
    default:
        return false;
    }
    return true;
}
