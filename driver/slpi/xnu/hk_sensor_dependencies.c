/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/hk_sensor_dependencies.h.
 * Modified 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSE-APSL-2.0.txt. */
/* Look up interrupt, resampler and wise_light after the registry reads.
 * Record availability separately from receipt of a lookup response. */
#include "hk_sensor_dependencies.h"

static const char *const sd_names[SD_COUNT] = {"interrupt", "resampler", "wise_light"};

size_t sd_request(unsigned group, uint8_t *out, size_t cap)
{
    const struct sl_uid lookup = {UINT64_C(0xabababababababab), UINT64_C(0xabababababababab)};
    if (group >= SD_COUNT)
        return 0;
    return sr_named_request(lookup, sd_names[group], (uint16_t)(SD_TXN_BASE + group), true, out, cap);
}

bool sd_ack(struct sd_state *d, const struct sr_client *reg, const uint8_t *p, size_t n)
{
    if (!d->started_us || reg->invalidated || !sl_nonzero(reg->registry) || n < 7)
        return false;
    unsigned group = (unsigned)sl_u16(p + 1) - SD_TXN_BASE;
    if (group >= SD_COUNT)
        return false;
    unsigned bit = 1u << group;
    if (!(d->sent & bit) || ((d->ack_ok | d->ack_fail) & bit))
        return false;
    int result = sr_ack_result(p, n, reg->client_id);
    if (!result)
        return false;
    if (result > 0)
        d->ack_ok |= bit;
    else
        d->ack_fail |= bit;
    return true;
}

/* Caller binds the QRTR peer. Indication sequence is independent of QMI txn.
 * Empty and missing reports remain distinct; keep the latest dated report. */
void sd_report(struct sd_state *d, const struct sr_client *reg, const uint8_t *p, size_t n)
{
    struct sl_events events;
    if (!d->started_us || reg->invalidated || !sl_nonzero(reg->registry) || !sl_indication(p, n, &events) ||
        events.client != reg->client_id)
        return;
    for (unsigned i = 0; i < events.count; i++) {
        const struct sl_event *e = &events.event[i];
        for (unsigned j = 0; j < SD_COUNT; j++) {
            unsigned bit = 1u << j;
            struct sl_lookup r;
            if (!(d->sent & bit) || !sl_lookup_named_event(events.source, e, sd_names[j], &r) ||
                ((d->observed & bit) && e->ticks <= d->ticks[j]))
                continue;
            d->observed |= bit;
            d->ticks[j] = e->ticks;
            d->count[j] = r.count;
            d->reports[j]++;
            if (r.count)
                d->available |= bit;
            else
                d->available &= ~bit;
        }
    }
}
