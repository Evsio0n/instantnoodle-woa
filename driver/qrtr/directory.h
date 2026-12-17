/* SPDX-License-Identifier: MIT */
/* A directory belongs to one QRTR edge. Its GLINK/MHI receiver serializes access.
 * Service instances are wire values: version in the low byte, instance in the rest. */
#ifndef OP8_QRTR_DIRECTORY_H
#define OP8_QRTR_DIRECTORY_H
#include <stdint.h>
#include <stdbool.h>
#ifdef OP8_QRTR_EDGE
#include "client.h"
#else
#ifndef OP8_QRTR_PROVIDER
#define OP8_QRTR_SERVERS 64u
struct op8_qrtr_server {
    uint32_t service, instance, node, port;
    bool present;
};
#endif
struct op8_qrtr_directory {
    struct op8_qrtr_server servers[OP8_QRTR_SERVERS];
    unsigned count, changes, dropped;
};
static inline const struct op8_qrtr_server *
op8_qrtr_at(const struct op8_qrtr_directory *d, uint32_t node, uint32_t port)
{
    for (unsigned i=0; i<OP8_QRTR_SERVERS; ++i) {
        const struct op8_qrtr_server *s=&d->servers[i];
        if (s->present && s->node==node && s->port==port) return s;
    }
    return 0;
}
static inline const struct op8_qrtr_server *
op8_qrtr_find(const struct op8_qrtr_directory *d, uint32_t service, uint32_t instance)
{
    for (unsigned i=0; i<OP8_QRTR_SERVERS; ++i) {
        const struct op8_qrtr_server *s=&d->servers[i];
        if (s->present && s->service==service && s->instance==instance) return s;
    }
    return 0;
}
/* A duplicate announcement, a stale withdrawal and the end-of-list sentinel
 * do not change the directory. Ports are scoped by their originating node. */
static inline bool
op8_qrtr_server_event(struct op8_qrtr_directory *d, bool add, uint32_t service,
                      uint32_t instance, uint32_t node, uint32_t port)
{
    if (!service || !node || !port || node==UINT32_MAX || port>=0xfffffffeu)
        return false;
    struct op8_qrtr_server *free_slot=0;
    for (unsigned i=0; i<OP8_QRTR_SERVERS; ++i) {
        struct op8_qrtr_server *s=&d->servers[i];
        if (!s->present) {
            if (!free_slot) free_slot=s;
            continue;
        }
        if (s->node!=node || s->port!=port) continue;
        bool same=s->service==service && s->instance==instance;
        if (add==same) return false;
        if (add) {s->service=service; s->instance=instance;}
        else {s->present=false; --d->count;}
        ++d->changes;
        return true;
    }
    if (!add) return false;
    if (!free_slot) {++d->dropped; return false;}
    *free_slot=(struct op8_qrtr_server){service,instance,node,port,true};
    ++d->count; ++d->changes;
    return true;
}
/* Endpoints for a BYE sender, or all endpoints when this transport closes. */
static inline void op8_qrtr_forget(struct op8_qrtr_directory *d, uint32_t node, bool entire_edge)
{
    for (unsigned i=0; i<OP8_QRTR_SERVERS; ++i) {
        struct op8_qrtr_server *s=&d->servers[i];
        if (s->present && (entire_edge || s->node==node)) {
            s->present=false; --d->count; ++d->changes;
        }
    }
}
#endif /* local/provider implementation */
#endif
