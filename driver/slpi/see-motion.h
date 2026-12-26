/* SPDX-License-Identifier: MIT */
/* SEE subscriptions for acceleration, proximity, angular velocity and magnetic field. */
#pragma once
#include "xnu/hk_registry_read.h"

enum { OX_TXN = 0x4600, OX_N = 4, OX_MAX = 12288, OX_VALS = 6 };

extern const char *const ox_names[OX_N];

struct ox_event {
    uint64_t ticks;
    uint32_t which, id, nv, floats;
    uint32_t v[OX_VALS];
    uint8_t fn[OX_VALS];
};

struct ox_state {
    struct sl_uid uid[OX_N];
    unsigned have, sent, ack, failed, count, dropped, uids[OX_N];
    struct ox_event ev[OX_MAX];
};

void ox_report(struct ox_state *s, const struct sr_client *reg, const uint8_t *p, size_t n);
size_t ox_next(struct ox_state *s, const struct sr_client *reg, uint16_t *txn, uint8_t *out, size_t cap);
bool ox_ack(struct ox_state *s, const struct sr_client *reg, const uint8_t *p, size_t n);
