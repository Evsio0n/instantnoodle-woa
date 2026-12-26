/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/slpi_glink_core.h.
 * Modified 2026-12-02 to 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSE-APSL-2.0.txt. */
/* GLINK negotiation, FastRPC listener and QRTR service 400 subscriptions. */
#pragma once
#include "slpi_smem_ro.h"
#include "slpi_rpc_call.h"
#include "hk_sensor_dependencies.h"
#include "hk_wise_sample.h"
#include "../see-motion.h"
#include "../../qrtr/client.h"

#define SG_MAX 0x4400u

struct sg_intent {
    uint32_t id, size;
    unsigned used, present;
};

struct sg_rx {
    uint32_t size, fill, left;
    uint8_t data[SG_MAX];
};

struct sg_control {
    uint32_t type, node, from_port, to_port, words[5];
};

enum sg_lookup_phase { SG_INITIAL = 2, SG_LATE = 3 };

struct sg_core {
    struct sr_client registry;
    struct sd_state deps;
    struct va_state vendor;
    struct vw_state wise;
    struct ox_state ox;
    struct sg_rpc_call rpc, foreground;
    bool foreground_armed, module_start, foreground_reusable;
    bool (*prepare_module_start)(void *, struct hk_fastrpc_invoke *);
    uint32_t rpc_tgid;
    bool listener_started, next_started, rpc_reusable;
    unsigned callbacks;
    bool (*reply_callback)(void *, struct hk_fastrpc_invoke *, unsigned);
    void *rpc_owner;
    bool (*prepare_next)(void *, struct hk_fastrpc_invoke *);
    enum sg_lookup_phase lookup;
    unsigned lookup_sent, lookup_node, lookup_port, reply_count, query_base;
    uint64_t std_activity_us;
    bool wrote_registry;
    uint32_t query_txn_expected, query_txn_seen;
    unsigned reply_size[48];
    uint8_t replies[48][1100];
    int (*emit)(void *, const uint8_t *, unsigned);
    void (*note)(void *, unsigned, uint32_t, uint32_t, uint32_t, uint32_t);
    void *ctx;
    unsigned broken, features, version_rounds, agreed, asked, ack_sent, acknowledged, open, theirs;
    unsigned received, sent, other_opens, hello_sent, hello_received, intent_requested, qrtr_in, lookups;
    unsigned rpc_remote, rpc_requested, rpc_ack;
    unsigned rpc_intent_requested, rpc_intent_reply;
    struct sg_intent peer[64];
    struct sg_rx rx[10];
    struct sg_control pending[32];
    unsigned qhead, qcount;
    struct op8_qrtr_directory directory;
    uint32_t see_epoch, see_local_port, close_published_port, preferred_node, preferred_port;
    bool rpc_attach_sent;
    unsigned service_events;
    char others[16][33];
};

int sg_ring_bounds(uint32_t size, uint32_t head, uint32_t tail);
uint32_t sg_ring_used(uint32_t size, uint32_t head, uint32_t tail);
uint32_t sg_ring_room(uint32_t size, uint32_t head, uint32_t tail);
int sg_frame_length(const uint8_t *b, unsigned available, unsigned ring);
int sg_init(struct sg_core *g, void *ctx, int (*emit)(void *, const uint8_t *, unsigned),
            void (*note)(void *, unsigned, uint32_t, uint32_t, uint32_t, uint32_t));
int sg_receive(struct sg_core *g, const uint8_t *b, unsigned n);
int sg_tick(struct sg_core *g);
bool sg_close_see_client(struct sg_core *g);
bool sg_registry_reads_done(const struct sg_core *g);
bool sg_begin_late_inventory(struct sg_core *g, uint64_t now);
bool sg_begin_dependencies(struct sg_core *g, uint64_t now);
