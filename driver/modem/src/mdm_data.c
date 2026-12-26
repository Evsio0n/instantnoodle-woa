/* SPDX-License-Identifier: APSL-2.0 */
/*
 * The packets of the data session: raw IP packets inside QMAP frames on the modem's hardware IP channel. The session is
 * Windows' own; the driver sends nothing of its own on it.
 * Nothing here logs: the addresses and what the packets carry stay out of every record.
 */
#include "mdm.h"
#include "mdm_qrtr.h"
#include "mdm_data.h"

uint32_t mdm_qmap_frame(uint8_t *out, uint32_t size, uint8_t mux, const uint8_t *packet, uint32_t length)
{
    if (length == 0 || length > 0xffff || size < 4 + length)
        return 0;
    out[0] = 0; /* a data frame, no padding */
    out[1] = mux;
    out[2] = (uint8_t)(length >> 8);
    out[3] = (uint8_t)length;
    memcpy(out + 4, packet, length);
    return 4 + length;
}

/* a packet of our mux: counted and handed on */
static void forward_packet(struct mdm_data *d, const uint8_t *p, uint32_t n)
{
    d->from_modem++;
    d->bytes_from_modem += n;
    if (d->deliver)
        d->deliver(d->deliver_ctx, p, n);
}

/* a packet the modem sent on a reverse link (mdm_run.c, Wi-Fi calling): counted by what it is for, read
   from the protocol and the destination port alone. then handed to the program that carries them. */
static void forward_reverse_packet(struct mdm_data *d, uint8_t mux, const uint8_t *p, uint32_t n)
{
    uint32_t at = 0, kind = 3;
    d->rev_packets++;
    d->rev_bytes += n;
    if (n >= 20 && p[0] >> 4 == 4 && p[9] == 17)
        at = (p[0] & 15u) * 4u;
    else if (n >= 40 && p[0] >> 4 == 6 && p[6] == 17)
        at = 40;
    if (at >= 20 && n >= at + 4) {
        uint32_t port = (uint32_t)p[at + 2] << 8 | p[at + 3];
        kind = port == 53 ? 0 : port == 500 ? 1 : port == 4500 ? 2 : 3;
    }
    d->rev_kind[kind]++;
    if (d->rev_deliver && d->rev_deliver(d->rev_ctx, mux, p, n))
        d->rev_carried++;
    else
        d->rev_dropped++;
}

void mdm_data_packet(struct mdm_data *d, const uint8_t *data, uint32_t length)
{
    for (uint32_t o = 0; o + 4 <= length;) {
        uint32_t size = (uint32_t)data[o + 2] << 8 | data[o + 3], pad = data[o] & 0x3fu;
        if (o + 4 + size > length) {
            d->dropped_in++;
            return;
        }
        if (data[o] & 0x80)
            d->commands++;
        else if (size > pad && data[o + 1] >= MDM_REV_MUX && data[o + 1] < MDM_REV_MUX + MDM_REV_LINKS)
            forward_reverse_packet(d, data[o + 1], data + o + 4, size - pad);
        else if (size > pad && data[o + 1] != MDM_DATA_MUX)
            d->other_mux++;
        else if (size > pad)
            forward_packet(d, data + o + 4, size - pad);
        o += 4 + size;
    }
}

int mdm_data_send(struct mdm_data *d, const uint8_t *p, uint32_t length)
{
    uint8_t f[4 + 1500];
    uint32_t n = d->up ? mdm_qmap_frame(f, sizeof(f), MDM_DATA_MUX, p, length) : 0;
    int e = n ? hk_mhi_send(d->mhi, MDM_DATA_UL, f, n) : EINVAL;
    if (e) {
        d->dropped_out++;
    } else {
        d->to_modem++;
        d->bytes_to_modem += length;
    }
    return e;
}

int mdm_rev_send(struct mdm_data *d, uint8_t mux, const uint8_t *p, uint32_t length)
{
    uint8_t f[4 + 1500];
    uint32_t n =
        mux >= MDM_REV_MUX && mux < MDM_REV_MUX + MDM_REV_LINKS ? mdm_qmap_frame(f, sizeof(f), mux, p, length) : 0;
    int e = n ? hk_mhi_send(d->mhi, MDM_DATA_UL, f, n) : EINVAL;
    memset(f, 0, sizeof(f)); /* (what the tunnel carries is not left on the stack) */
    if (e) {
        d->rev_back_dropped++;
    } else {
        d->rev_back++;
        d->rev_back_bytes += length;
    }
    return e;
}

uint32_t mdm_address_kind(uint32_t a)
{
    if (a == 0)
        return 0;
    if (a >> 24 == 10 || a >> 20 == (172u << 4 | 1) || a >> 16 == (192u << 8 | 168))
        return 1;
    if (a >> 22 == (100u << 2 | 1))
        return 2;
    if (a >> 8 == (192u << 16))
        return 3;
    return 4;
}
