/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md
 * and LICENSES/APSL-2.0.txt. */
/* Directional GLINK channel and intent state for IPCRTR. */
#pragma once

#include "common/qrtr_client.h"

#define AQ_RX_COUNT   6u
#define AQ_MAX_FRAME  8192u
#define AQ_PEER_COUNT 32u
#define AQ_OUT_COUNT  16u

typedef bool (*aq_emit_fn)(void *, uint16_t, uint16_t, uint32_t, const void *, unsigned);

enum aq_rx_phase { AQ_UNUSED, AQ_OFFER, AQ_FREE, AQ_FILLING, AQ_COMPLETE, AQ_DONE };

struct aq_rx {
    enum aq_rx_phase phase;
    unsigned fill, left;
    uint8_t data[AQ_MAX_FRAME];
};

struct aq_peer {
    uint32_t id, size;
    bool available, present;
};

struct aq_packet {
    uint32_t type, from_port, to_node, to_port, arg0, arg1;
};

struct aq_channel {
    aq_emit_fn emit;
    void *owner;
    uint16_t lcid, rcid, next_peer;
    bool open_sent, open_ack, peer_open, peer_ack, up, closing, close_sent;
    bool peer_closed, close_acked, close_reply, next_open, exhausted;
    bool hello_sent, request_pending, intent_ack, intent_accept;
    uint32_t generation, closes, invalid, announces, packets, sent, resumes, peer_node;
    uint32_t changed, retry_at;
    struct op8_qrtr_directory directory;
    struct aq_rx rx[AQ_RX_COUNT];
    struct aq_peer peer[AQ_PEER_COUNT];
    struct aq_packet out[AQ_OUT_COUNT];
    unsigned head, count;
};

void aq_init(struct aq_channel *q, aq_emit_fn emit, void *owner);
void aq_close(struct aq_channel *q);
void aq_tick(struct aq_channel *q, bool negotiated, bool reuse, uint32_t now);
bool aq_frame(struct aq_channel *q, const uint8_t *b, unsigned n, uint32_t now);
