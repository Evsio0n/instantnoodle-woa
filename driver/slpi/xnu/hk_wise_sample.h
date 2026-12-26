/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/hk_wise_sample.h.
 * Modified 2026-12-02 to 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSE-APSL-2.0.txt. */
/* Select a wise_light configuration and decode light events. */
#pragma once
#include "hk_vendor_attributes.h"

enum { VW_TXN = 0x4500, VW_MAX = 600 };

struct vw_sample {
    uint64_t ticks;
    uint32_t status, lux_bits, c_bits, period_bits;
    unsigned fields;
};

struct vw_state {
    struct sl_config config;
    unsigned sent, accepted, rejected, invalid, count, bad_events;
    struct vw_sample samples[VW_MAX];
};

size_t vw_request(struct vw_state *s, const struct va_state *v, const struct sr_client *reg, uint8_t *out, size_t cap);
bool vw_ack(struct vw_state *s, const struct sr_client *reg, const uint8_t *p, size_t n);
void vw_report(struct vw_state *s, const struct va_state *v, const struct sr_client *reg, const uint8_t *p, size_t n);
