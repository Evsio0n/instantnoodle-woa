/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/hk_registry_read.h.
 * Modified 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSE-APSL-2.0.txt. */
/* Bind one SEE registry client and track four read requests. */
#pragma once
#include "hk_see_light.h"

enum { SR_ALSPS_PLATFORM, SR_ALSPS_CONFIG, SR_CCT_PLATFORM, SR_CCT_CONFIG, SR_COUNT };
struct sr_result {
    uint32_t seen, mismatch, has_version, version_mismatch;
    unsigned items, extra, nested, events;
    uint64_t ticks;
};
struct sr_client {
    uint32_t node, port;
    uint64_t client_id;
    struct sl_uid registry;
    unsigned sent, ack_ok, ack_fail, received;
    uint16_t txn[SR_COUNT];
    bool invalidated;
    struct sr_result result[SR_COUNT];
};

bool sr_bind(struct sr_client *c,unsigned service,unsigned version,
                           unsigned instance,uint32_t node,uint32_t port);
bool sr_observe_lookup(struct sr_client *c,uint32_t node,uint32_t port,
                                     const uint8_t *packet,size_t size);
size_t sr_named_request(struct sl_uid target,const char *name,uint16_t txn,
                                      bool lookup,uint8_t *out,size_t cap);
size_t sr_request(const struct sr_client *c,unsigned group,uint16_t txn,
                                uint8_t *out,size_t cap);
bool sr_sent(struct sr_client *c,unsigned group,uint16_t txn);
int sr_ack_result(const uint8_t *p,size_t n,uint64_t client_id);
bool sr_ack(struct sr_client *c,uint32_t node,uint32_t port,const uint8_t *p,size_t n);
bool sr_report(struct sr_client *c,uint32_t node,uint32_t port,
                             const uint8_t *p,size_t n);
