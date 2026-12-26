/* SPDX-License-Identifier: MIT */
/* core/data.c against made-up packets (documentation addresses only): the QMAP frame, sending only while the session is
 * up, what the modem's transfers hold (commands, another mux, padding, cut frames), every packet of ours handed on. */
#include "core/mdm.h"
#include "core/qrtr.h"
#include "core/data.h"
#include "core/sat.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c)                                                \
    do {                                                        \
        if (!(c)) {                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            exit(1);                                            \
        }                                                       \
    } while (0)

static struct {
    unsigned ch;
    uint32_t n;
    uint8_t d[2048];
} sent;

static unsigned nsent;
static int send_error;

int hk_mhi_send(struct hk_mhi *h, unsigned ch, const void *d, size_t n)
{
    CHECK(n <= sizeof(sent.d));
    if (send_error)
        return send_error;
    sent.ch = ch;
    sent.n = (uint32_t)n;
    memcpy(sent.d, d, n);
    nsent++;
    return 0;
}

static uint32_t given, given_bytes, given_last;
static uint8_t given_first;

static void deliver(void *ctx, const uint8_t *p, uint32_t n)
{
    CHECK(ctx == &given);
    given++;
    given_bytes += n;
    given_last = n;
    given_first = p[0];
}

static uint32_t rev_seen, rev_n;
static uint8_t rev_mux;
static bool rev_refuse;

static bool rev_take(void *ctx, uint8_t mux, const uint8_t *p, uint32_t n)
{
    CHECK(ctx == &rev_seen && p[0] == 0x45);
    if (rev_refuse)
        return false;
    rev_seen++;
    rev_mux = mux;
    rev_n = n;
    return true;
}

int main(void)
{
    static struct mdm_data d;
    static uint8_t q[1500], f[1600], in[4096];
    uint32_t n = 57, k;

    for (unsigned i = 0; i < sizeof(q); i++)
        q[i] = (uint8_t)(i * 7 + 1);
    q[0] = 0x45;

    /* the frame: no padding, our mux, the length big-endian */
    k = mdm_qmap_frame(f, sizeof(f), 1, q, n);
    CHECK(k == 61 && f[0] == 0 && f[1] == 1 && f[2] == 0 && f[3] == 57 && memcmp(f + 4, q, 57) == 0);
    CHECK(mdm_qmap_frame(f, 60, 1, q, n) == 0 && mdm_qmap_frame(f, sizeof(f), 1, q, 0) == 0);
    k = mdm_qmap_frame(f, sizeof(f), 1, q, 1500);
    CHECK(k == 1504 && f[2] == 0x05 && f[3] == 0xdc);

    /* sending: only while the session is up; on channel 100; counted with its bytes; a send error is counted as
     * dropped */
    d.mhi = (struct hk_mhi *)&d;
    CHECK(mdm_data_send(&d, q, n) == EINVAL && nsent == 0 && d.dropped_out == 1);
    d.up = true;
    CHECK(mdm_data_send(&d, q, n) == 0 && nsent == 1 && sent.ch == 100 && sent.n == 61 && sent.d[1] == MDM_DATA_MUX &&
          d.to_modem == 1 && d.bytes_to_modem == 57);
    send_error = EBUSY;
    CHECK(mdm_data_send(&d, q, n) == EBUSY && d.dropped_out == 2 && d.to_modem == 1 && d.bytes_to_modem == 57);
    send_error = 0;
    CHECK(mdm_data_send(&d, q, 1500) == 0 && sent.n == 1504 && d.to_modem == 2 && d.bytes_to_modem == 1557);
    {
        static uint8_t big[1501];
        CHECK(mdm_data_send(&d, big, sizeof(big)) == EINVAL && d.dropped_out == 3);
    }

    /* receiving, nobody taking the packets yet: one transfer with a command frame, a packet of another mux, a padded
       packet of ours (3 bytes of padding are not the packet's) */
    k = 0;
    {
        static const uint8_t cmd[12] = {0x80, 1, 0, 8, 1, 0, 0, 0, 0, 0, 0, 0};
        memcpy(in + k, cmd, 12);
        k += 12;
    }
    in[k] = 0;
    in[k + 1] = 2;
    in[k + 2] = 0;
    in[k + 3] = 40;
    memcpy(in + k + 4, q, 40);
    k += 44;
    in[k] = 3;
    in[k + 1] = 1;
    in[k + 2] = 0;
    in[k + 3] = 43;
    memcpy(in + k + 4, q, 40);
    memset(in + k + 44, 0, 3);
    k += 47;
    mdm_data_packet(&d, in, k);
    CHECK(d.commands == 1 && d.other_mux == 1 && d.from_modem == 1 && d.bytes_from_modem == 40 && d.dropped_in == 0 &&
          given == 0);
    /* handed on: IPv4 and IPv6 alike, as they are; two in one transfer */
    d.deliver = deliver;
    d.deliver_ctx = &given;
    k = 0;
    in[k] = 0;
    in[k + 1] = 1;
    in[k + 2] = 0;
    in[k + 3] = 60;
    memcpy(in + k + 4, q, 60);
    k += 64;
    in[k] = 0;
    in[k + 1] = 1;
    in[k + 2] = 0x05;
    in[k + 3] = 0xdc;
    memcpy(in + k + 4, q, 1500);
    in[k + 4] = 0x60;
    k += 1504;
    mdm_data_packet(&d, in, k);
    CHECK(d.from_modem == 3 && given == 2 && given_bytes == 1560 && given_last == 1500 && given_first == 0x60 &&
          d.bytes_from_modem == 1600);
    /* a frame that is only padding: no packet */
    in[0] = 4;
    in[1] = 1;
    in[2] = 0;
    in[3] = 4;
    mdm_data_packet(&d, in, 8);
    CHECK(d.from_modem == 3 && given == 2);
    /* a frame that says more bytes than the transfer has: counted, nothing read past the end */
    in[0] = 0;
    in[3] = 200;
    mdm_data_packet(&d, in, 40);
    CHECK(d.dropped_in == 1 && d.from_modem == 3 && given == 2);
    mdm_data_packet(&d, in, 3);
    CHECK(d.dropped_in == 1);

    CHECK(mdm_address_kind(0) == 0 && mdm_address_kind(10u << 24 | 1) == 1 &&
          mdm_address_kind(172u << 24 | 16u << 16 | 5) == 1 && mdm_address_kind(172u << 24 | 31u << 16 | 5) == 1 &&
          mdm_address_kind(172u << 24 | 32u << 16 | 5) == 4 && mdm_address_kind(192u << 24 | 168u << 16 | 1) == 1 &&
          mdm_address_kind(100u << 24 | 64u << 16 | 1) == 2 && mdm_address_kind(100u << 24 | 127u << 16 | 1) == 2 &&
          mdm_address_kind(100u << 24 | 128u << 16 | 1) == 4 && mdm_address_kind(192u << 24 | 4) == 3 &&
          mdm_address_kind(198u << 24 | 51u << 16 | 100u << 8 | 7) == 4);
    {
        /* a reverse link's packets go to the one that carries them, with the mux; one it does not take is
           counted as dropped; packets back to the modem only on a reverse mux, whether a session is up or not */
        static uint8_t rf[4 + 40];
        uint32_t before = nsent;
        rf[1] = MDM_REV_MUX + 2;
        rf[3] = 40;
        rf[4] = 0x45;
        rf[13] = 17;
        rf[26] = 0;
        rf[27] = 53;
        mdm_data_packet(&d, rf, sizeof(rf));
        CHECK(d.rev_packets == 1 && d.rev_kind[0] == 1 && d.rev_dropped == 1 && d.rev_carried == 0);
        d.rev_deliver = rev_take;
        d.rev_ctx = &rev_seen;
        mdm_data_packet(&d, rf, sizeof(rf));
        CHECK(d.rev_packets == 2 && d.rev_carried == 1 && rev_seen == 1 && rev_mux == MDM_REV_MUX + 2 && rev_n == 40);
        rev_refuse = true;
        mdm_data_packet(&d, rf, sizeof(rf));
        CHECK(d.rev_carried == 1 && d.rev_dropped == 2);
        d.up = false;
        CHECK(mdm_rev_send(&d, MDM_REV_MUX + 3, rf + 4, 40) == 0 && nsent == before + 1 && sent.ch == 100 &&
              sent.n == 44 && sent.d[1] == MDM_REV_MUX + 3 && d.rev_back == 1 && d.rev_back_bytes == 40);
        CHECK(mdm_rev_send(&d, MDM_DATA_MUX, rf + 4, 40) == EINVAL &&
              mdm_rev_send(&d, MDM_REV_MUX + MDM_REV_LINKS, rf + 4, 40) == EINVAL &&
              mdm_rev_send(&d, MDM_REV_MUX, rf + 4, 0) == EINVAL && nsent == before + 1 && d.rev_back_dropped == 3);
    }
    printf("PASS test_data\n");
    return 0;
}
