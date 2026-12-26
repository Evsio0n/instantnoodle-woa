/* SPDX-License-Identifier: MIT */
/* Each DSP sees its own edge through common/qrtr_client.h. Only op8qrtr stores the server tables. */
#ifndef OP8_QRTR_DIRECTORY_H
#define OP8_QRTR_DIRECTORY_H

#ifdef OP8_QRTR_EDGE
#include "common/qrtr_client.h"
#else
#include "common/qrtr_api.h"

struct op8_qrtr_directory {
    struct op8_qrtr_server servers[OP8_QRTR_SERVERS];
    unsigned count, changes, dropped;
};

const struct op8_qrtr_server *op8_qrtr_at(const struct op8_qrtr_directory *d, uint32_t node, uint32_t port);
const struct op8_qrtr_server *op8_qrtr_find(const struct op8_qrtr_directory *d, uint32_t service, uint32_t instance);
bool op8_qrtr_server_event(struct op8_qrtr_directory *d, bool add, uint32_t service, uint32_t instance, uint32_t node,
                           uint32_t port);
void op8_qrtr_forget(struct op8_qrtr_directory *d, uint32_t node, bool entire_edge);
#endif

#endif /* OP8_QRTR_DIRECTORY_H */
