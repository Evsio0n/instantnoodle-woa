/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/hk_sensor_dependencies.h.
 * Modified 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSE-APSL-2.0.txt. */
/* Look up interrupt, resampler and wise_light after the registry reads. */
#pragma once
#include "hk_registry_read.h"

enum { SD_COUNT = 3, SD_TXN_BASE = 0x4200 };

struct sd_state {
    uint64_t started_us, ticks[SD_COUNT];
    unsigned sent, ack_ok, ack_fail, observed, available;
    unsigned reports[SD_COUNT], count[SD_COUNT];
};

size_t sd_request(unsigned group, uint8_t *out, size_t cap);
bool sd_ack(struct sd_state *d, const struct sr_client *reg, const uint8_t *p, size_t n);
void sd_report(struct sd_state *d, const struct sr_client *reg, const uint8_t *p, size_t n);
