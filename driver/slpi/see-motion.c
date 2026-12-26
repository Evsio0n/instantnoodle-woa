/* SPDX-License-Identifier: MIT */
/* SEE subscriptions for acceleration, proximity, angular velocity and magnetic field.
 * Use the first discovered SUID for each name. Preserve raw event fields for
 * the service to scale without using floating point in the kernel. */
#include "see-motion.h"

#include <string.h>

const char *const ox_names[OX_N] = {"accel", "proximity", "gyro", "mag"};

void ox_report(struct ox_state *s, const struct sr_client *reg, const uint8_t *p, size_t n)
{
    struct sl_events m;
    if (reg->invalidated || !sl_indication(p, n, &m) || m.client != reg->client_id)
        return;
    for (unsigned j = 0; j < m.count; j++) {
        const struct sl_event *e = &m.event[j];
        for (unsigned i = 0; i < OX_N; i++) {
            struct sl_lookup found;
            unsigned bit = 1u << i;
            if (!(s->have & bit) && sl_lookup_named_event(m.source, e, ox_names[i], &found) && found.count) {
                s->uid[i] = found.uids[0];
                s->uids[i] = found.count;
                s->have |= bit;
            }
            if ((s->sent & bit) && sl_equal(s->uid[i], m.source) && e->id != 128 && e->id != 768) {
                if (s->count >= OX_MAX) {
                    s->dropped++;
                    continue;
                }
                struct ox_event *o = &s->ev[s->count];
                memset(o, 0, sizeof(*o));
                o->ticks = e->ticks;
                o->which = i;
                o->id = e->id;
                struct sl_span pb = e->payload;
                while (pb.n && o->nv < OX_VALS) {
                    struct sl_field f;
                    if (!sl_field(&pb, &f))
                        break;
                    if ((f.wire == 2 || f.wire == 5) && f.bytes.n && !(f.bytes.n % 4))
                        for (size_t k = 0; k + 4 <= f.bytes.n && o->nv < OX_VALS; k += 4) {
                            o->floats |= 1u << o->nv;
                            o->fn[o->nv] = (uint8_t)f.number;
                            o->v[o->nv++] = sl_u32(f.bytes.p + k);
                        }
                    else if (f.wire == 0) {
                        o->fn[o->nv] = (uint8_t)f.number;
                        o->v[o->nv++] = (uint32_t)f.word;
                    }
                }
                s->count++;
            }
        }
    }
}

size_t ox_next(struct ox_state *s, const struct sr_client *reg, uint16_t *txn, uint8_t *out, size_t cap)
{
    if (reg->invalidated || !sl_nonzero(reg->registry))
        return 0;
    for (unsigned i = 0; i < OX_N; i++)
        if ((s->have & (1u << i)) && !(s->sent & (1u << i))) {
            *txn = (uint16_t)(OX_TXN + i);
            return i == 1 ? sl_request(out, cap, *txn, s->uid[i], 514, 0)                     /* proximity on change */
                          : sl_request(out, cap, *txn, s->uid[i], 513, UINT32_C(0x41200000)); /* accel/gyro/mag 10 Hz */
        }
    return 0;
}

bool ox_ack(struct ox_state *s, const struct sr_client *reg, const uint8_t *p, size_t n)
{
    if (reg->invalidated || n < 7)
        return false;
    unsigned i = (unsigned)sl_u16(p + 1) - OX_TXN;
    if (i >= OX_N)
        return false;
    unsigned bit = 1u << i;
    if (!(s->sent & bit) || ((s->ack | s->failed) & bit))
        return false;
    int r = sr_ack_result(p, n, reg->client_id);
    if (!r)
        return false;
    if (r > 0)
        s->ack |= bit;
    else
        s->failed |= bit;
    return true;
}
