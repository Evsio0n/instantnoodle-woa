/* SPDX-License-Identifier: MIT */
/* mdm_heat.c -- see mdm_heat.h. */
#include "mdm_libc.h"
#include "mdm_heat.h"

/* a TLV of an answer, or NULL */
static const uint8_t *find_tlv(const uint8_t *b, uint32_t n, uint8_t type, uint32_t *size)
{
    for (uint32_t at = 0; at + 3 <= n; at += 3 + *size) {
        *size = (uint32_t)(b[at + 1] | b[at + 2] << 8);
        if (*size > n - at - 3)
            return NULL;
        if (b[at] == type)
            return b + at + 3;
    }
    return NULL;
}

/* a name as the service writes it: letters, digits and '_', shorter than MDM_HEAT_NAME */
static bool name_good(const uint8_t *c, uint32_t n)
{
    if (!n || n >= MDM_HEAT_NAME)
        return false;
    for (uint32_t i = 0; i < n; i++)
        if (!((c[i] >= 'a' && c[i] <= 'z') || (c[i] >= 'A' && c[i] <= 'Z') || (c[i] >= '0' && c[i] <= '9') ||
              c[i] == '_'))
            return false;
    return true;
}

static void read_sensor_names(struct mdm_heat *h, const uint8_t *v, uint32_t size)
{
    uint32_t count = size ? v[0] : 0, at = 1;
    for (uint32_t i = 0; i < count && at < size; i++) {
        uint32_t n = v[at++];
        if (n > size - at)
            return;
        if (h->sensors < MDM_HEAT_SENSORS && name_good(v + at, n)) {
            struct mdm_heat_sensor *s = &h->sensor[h->sensors++];
            memset(s, 0, sizeof(*s));
            memcpy(s->name, v + at, n);
            s->c = MDM_HEAT_NONE;
        } else {
            h->more++;
        }
        at += n;
    }
}

void mdm_heat_list(struct mdm_heat *h, const uint8_t *b, uint32_t n)
{
    uint32_t size = 0;
    const uint8_t *v;
    memset(h, 0, sizeof(*h));
    if ((v = find_tlv(b, n, 0x10, &size)) != NULL)
        read_sensor_names(h, v, size);
    if ((v = find_tlv(b, n, 0x11, &size)) != NULL)
        read_sensor_names(h, v, size);
}

uint32_t mdm_heat_ask(uint8_t *t, const char *name)
{
    static const uint8_t rest[] = {0x02, 1, 0, 1, 0x12, 4,
                                   0,    0, 0, 0, 0}; /* the current one; sequence number 0, as Linux sends it */
    uint32_t n = 0;
    while (n < MDM_HEAT_NAME && name[n])
        n++;
    if (!name_good((const uint8_t *)name, n))
        return 0;
    t[0] = 0x01;
    t[1] = (uint8_t)(n + 1);
    t[2] = 0;
    t[3] = (uint8_t)n;
    memcpy(t + 4, name, n);
    memcpy(t + 4 + n, rest, sizeof(rest));
    return 4 + n + (uint32_t)sizeof(rest);
}

int mdm_heat_report(struct mdm_heat *h, const uint8_t *b, uint32_t n)
{
    uint32_t size = 0, bits, exponent;
    int32_t c = 0;
    const uint8_t *v = find_tlv(b, n, 0x01, &size), *t;
    if (!v || size < 2 || v[0] != size - 1)
        return -1;
    for (uint32_t i = 0; i < h->sensors; i++) {
        uint32_t k = 0;
        while (h->sensor[i].name[k])
            k++;
        if (k != v[0] || memcmp(h->sensor[i].name, v + 1, k) != 0)
            continue;
        if (!(t = find_tlv(b, n, 0x10, &size)) || size != 4)
            return -1;
        /* a float: the kernel has none, so its whole part is taken by hand */
        bits = (uint32_t)t[0] | (uint32_t)t[1] << 8 | (uint32_t)t[2] << 16 | (uint32_t)t[3] << 24;
        exponent = bits >> 23 & 0xff;
        if (exponent > 127 + 9) /* (1024 and more, or no number) */
            return -1;
        if (exponent >= 127)
            c = (int32_t)((1u << 23 | (bits & 0x7fffff)) >> (23 - (exponent - 127)));
        h->sensor[i].c = bits >> 31 ? -c : c;
        h->reports++;
        return (int)i;
    }
    return -1;
}

bool mdm_heat_allowed(uint16_t message, const uint8_t *t, uint32_t n)
{
    char name[MDM_HEAT_NAME] = {0};
    uint8_t same[MDM_HEAT_ASK];
    if (message == 0x0020)
        return n == 0;
    if (message != 0x0021 || n < 4 || !t[3] || t[3] >= MDM_HEAT_NAME || n < 4u + t[3] || n > MDM_HEAT_ASK)
        return false;
    memcpy(name, t + 4, t[3]);
    return mdm_heat_ask(same, name) == n && memcmp(same, t, n) == 0;
}
