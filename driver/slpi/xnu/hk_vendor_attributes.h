/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/hk_vendor_attributes.h.
 * Modified 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSE-APSL-2.0.txt. */
/* Track wise_light and proximity attributes on the registry client. */
#pragma once
#include "hk_registry_read.h"

enum { VA_COUNT = 2, VA_TXN = 0x4400 };

extern const char *const va_names[VA_COUNT];

struct va_state {
    struct sl_uid uid[VA_COUNT];
    unsigned seen, count[VA_COUNT], sent, ack, failed, received, invalid;
    uint64_t lookup_ticks[VA_COUNT], attr_ticks[VA_COUNT];
    struct sl_attrs attrs[VA_COUNT];
};

void va_report(struct va_state *v, const struct sr_client *reg, const uint8_t *packet, size_t n);
size_t va_next(const struct va_state *v, const struct sr_client *reg, uint16_t *txn, uint8_t *out, size_t cap);
bool va_ack(struct va_state *v, const struct sr_client *reg, const uint8_t *p, size_t n);
