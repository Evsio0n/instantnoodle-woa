/* SPDX-License-Identifier: MIT */
/* mdm_loc.c -- see mdm_loc.h. */
#include "mdm_libc.h"
#include "mdm_loc.h"

#define SATELLITE \
    28u /* one in the list: valid 4, system 4, id 2, health 1, status 4, data 1, elevation, azimuth, signal */

static uint64_t get_le(const uint8_t *b, unsigned n)
{
    uint64_t v = 0;
    for (unsigned i = 0; i < n; i++)
        v |= (uint64_t)b[i] << (8 * i);
    return v;
}

bool mdm_loc_double(uint32_t bits, uint64_t *out)
{
    uint32_t exponent = bits >> 23 & 0xff;
    if (exponent == 0xff)
        return false;
    /* (a float too small for a normal exponent is nothing to a receiver) */
    *out = (uint64_t)(bits >> 31) << 63;
    if (exponent)
        *out |= (uint64_t)(exponent + 1023 - 127) << 52 | (uint64_t)(bits & 0x7fffff) << 29;
    return true;
}

uint32_t mdm_loc_tenths(uint32_t bits)
{
    uint32_t exponent = bits >> 23 & 0xff;
    uint64_t v = (uint64_t)(1u << 23 | (bits & 0x7fffff)) * 10;
    int shift = (int)exponent - 127 - 23;
    if (bits >> 31 || exponent == 0xff || shift >= 5)
        return 0xffffffffu;
    if (!exponent || shift <= -32)
        return 0;
    return (uint32_t)(shift >= 0 ? v << shift : v >> -shift);
}

bool mdm_loc_report(struct mdm_fix *f, const uint8_t *b, uint32_t n)
{
    static const struct {
        uint8_t type, number;
    } floats[] = {{0x12, MDM_FIX_ERROR},       {0x13, MDM_FIX_ERROR_MINOR},   {0x14, MDM_FIX_ERROR_MAJOR},
                  {0x15, MDM_FIX_ERROR_ANGLE}, {0x18, MDM_FIX_SPEED},         {0x19, MDM_FIX_SPEED_ERROR},
                  {0x1a, MDM_FIX_ELLIPSOID},   {0x1b, MDM_FIX_ALTITUDE},      {0x1c, MDM_FIX_ALTITUDE_ERROR},
                  {0x20, MDM_FIX_HEADING},     {0x21, MDM_FIX_HEADING_ERROR}, {0x24, MDM_FIX_PDOP}};

    f->status = 0xffffffffu;
    f->has = f->confidence = f->altitude_confidence = f->used = 0;
    f->utc_ms = 0;
    memset(f->number, 0, sizeof(f->number));
    for (uint32_t i = 0; i < f->sky.n; i++)
        f->sky.sat[i].used = false;
    for (uint32_t at = 0; at + 3 <= n;) {
        uint32_t type = b[at], l = (uint32_t)get_le(b + at + 1, 2);
        const uint8_t *v = b + at + 3;
        if (l > n - at - 3)
            return false;
        at += 3 + l;
        if (type == 0x01 && l == 4) {
            f->status = (uint32_t)get_le(v, 4);
        } else if ((type == 0x10 || type == 0x11) && l == 8) {
            uint32_t k = type == 0x10 ? MDM_FIX_LATITUDE : MDM_FIX_LONGITUDE;
            f->number[k] = get_le(v, 8);
            if ((f->number[k] & 0x7fffffffffffffffull) <=
                (k == MDM_FIX_LATITUDE ? 0x4056800000000000ull : 0x4066800000000000ull)) /* 90, 180 */
                f->has |= 1u << k;
        } else if (type == 0x16 && l == 1) {
            f->confidence = v[0];
        } else if (type == 0x1d && l == 1) {
            f->altitude_confidence = v[0];
        } else if (type == 0x25 && l == 8) {
            f->utc_ms = get_le(v, 8);
        } else if (type == 0x2c && l >= 1 && l == 1u + 2u * v[0]) {
            f->used = v[0];
            for (uint32_t u = 0; u < f->used; u++)
                for (uint32_t i = 0; i < f->sky.n; i++)
                    if (f->sky.sat[i].id == get_le(v + 1 + 2 * u, 2))
                        f->sky.sat[i].used = true;
        }
        for (unsigned k = 0; k < sizeof(floats) / sizeof(floats[0]); k++)
            if (type == floats[k].type && l == (type == 0x24 ? 12u : 4u))
                for (uint32_t i = 0; i < l / 4; i++)
                    if (mdm_loc_double((uint32_t)get_le(v + 4 * i, 4), &f->number[floats[k].number + i]))
                        f->has |= 1u << (floats[k].number + i);
    }
    /* a place: both coordinates, and how good they are */
    return f->status <= 1 && (~f->has & (1u << MDM_FIX_LATITUDE | 1u << MDM_FIX_LONGITUDE | 1u << MDM_FIX_ERROR)) == 0;
}

bool mdm_loc_sky(struct mdm_sky *s, const uint8_t *b, uint32_t n)
{
    memset(s, 0, sizeof(*s));
    for (uint32_t at = 0; at + 3 <= n;) {
        uint32_t type = b[at], l = (uint32_t)get_le(b + at + 1, 2);
        const uint8_t *v = b + at + 3;
        if (l > n - at - 3)
            return false;
        at += 3 + l;
        if (type != 0x10)
            continue;
        if (!l || l != 1 + v[0] * SATELLITE)
            return false;
        for (uint32_t i = 0; i < v[0] && s->n < MDM_SKY; i++) {
            const uint8_t *e = v + 1 + i * SATELLITE;
            uint32_t valid = (uint32_t)get_le(e, 4), strength = (uint32_t)get_le(e + 24, 4),
                     tenths = mdm_loc_tenths(strength);
            s->sat[s->n].id = (uint16_t)get_le(e + 8, 2);
            if (valid & 0x20)
                mdm_loc_double((uint32_t)get_le(e + 16, 4), &s->sat[s->n].elevation);
            if (valid & 0x40)
                mdm_loc_double((uint32_t)get_le(e + 20, 4), &s->sat[s->n].azimuth);
            if ((valid & 0x80) && tenths && tenths != 0xffffffffu) {
                mdm_loc_double(strength, &s->sat[s->n].signal);
                s->signals++;
                s->best = tenths > s->best ? tenths : s->best;
            }
            s->n++;
        }
    }
    return true;
}

static uint32_t put_tlv(uint8_t *t, uint32_t at, uint8_t type, uint64_t v, uint32_t bytes)
{
    t[at] = type;
    t[at + 1] = (uint8_t)bytes;
    t[at + 2] = 0;
    for (uint32_t i = 0; i < bytes; i++)
        t[at + 3 + i] = (uint8_t)(v >> (8 * i));
    return at + 3 + bytes;
}

/* its uncertainty: 5 s, as on XNU (Windows' clock comes from a time server) */
uint32_t mdm_loc_time(uint8_t t[24], uint64_t utc_ms)
{
    return put_tlv(t, put_tlv(t, 0, 0x01, utc_ms, 8), 0x02, 5000, 4);
}

/* reports (bit 0), satellites (1), the receiver on or off (7); the client type: 1, the application framework */
uint32_t mdm_loc_events(uint8_t t[24], bool on)
{
    return put_tlv(t, put_tlv(t, 0, 0x01, on ? 0x83 : 0, 8), 0x11, 1, 4);
}

uint32_t mdm_loc_start(uint8_t t[32], uint32_t interval_ms)
{
    /* session 1, periodic, reports on the way to a fix too, the interval */
    return put_tlv(t, put_tlv(t, put_tlv(t, put_tlv(t, 0, 0x01, 1, 1), 0x10, 1, 4), 0x12, 1, 4), 0x13, interval_ms, 4);
}

uint32_t mdm_loc_stop(uint8_t t[8]) { return put_tlv(t, 0, 0x01, 1, 1); }

bool mdm_loc_allowed(uint16_t message, const uint8_t *t, uint32_t n)
{
    uint8_t own[32];
    uint32_t k = 0;
    if (message == 0x0038 && n == 18)
        k = mdm_loc_time(own, get_le(t + 3, 8));
    else if (message == 0x0021 && n == 18)
        k = mdm_loc_events(own, t[3] != 0);
    else if (message == 0x0022 && n == 25)
        k = get_le(t + 21, 4) >= 1000 && get_le(t + 21, 4) <= 3600000 ? mdm_loc_start(own, (uint32_t)get_le(t + 21, 4))
                                                                      : 0;
    else if (message == 0x0023 && n == 4)
        k = mdm_loc_stop(own);
    return k && k == n && memcmp(own, t, n) == 0;
}
