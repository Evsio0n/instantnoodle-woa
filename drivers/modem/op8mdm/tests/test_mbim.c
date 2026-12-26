/* SPDX-License-Identifier: MIT */
/* core/mbim.c and core/cell.c against made-up values (no real device's,
 * card's or network's): every Basic Connect command Windows sends, a command in fragments, the notifications, the
 * refusals, and the card-file and network-code parsers. */
#include "core/mdm.h"
#include "core/cell.h"
#include "core/mbim.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c)                                                \
    do {                                                        \
        if (!(c)) {                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            exit(1);                                            \
        }                                                       \
    } while (0)

static const uint8_t basic[16] = {0xa2, 0x89, 0xcc, 0x33, 0xbc, 0xbb, 0x8b, 0x4f,
                                  0xb6, 0xb0, 0x13, 0x3e, 0xc2, 0xaa, 0xe6, 0xdf};
static const uint8_t sms[16] = {0x53, 0x3f, 0xbe, 0xeb, 0x14, 0xfe, 0x44, 0x67,
                                0x9f, 0x90, 0x33, 0xa2, 0x23, 0xe5, 0x6c, 0x3f};
static const uint8_t internet[16] = {0x7e, 0x5e, 0x2a, 0x7e, 0x4e, 0x6f, 0x72, 0x72,
                                     0x73, 0x6b, 0x65, 0x6e, 0x7e, 0x5e, 0x2a, 0x7e};

static struct mdm_cell cell;
static struct mdm_mbim m;
static uint8_t msg[8192], out[MDM_MBIM_MESSAGE];
static uint32_t tid = 100;

/* the ops: what was asked, and what the "modem" then says */
static int radio_calls, connect_calls, disconnect_calls, refreshes[7], connect_result;
static struct mdm_connect asked;

static int op_radio(void *c, bool on)
{
    radio_calls++;
    cell.radio = on;
    return 0;
}

static int op_connect(void *c, const struct mdm_connect *w)
{
    connect_calls++;
    asked = *w;
    if (connect_result) {
        cell.nw_error = 33;
        return connect_result;
    }
    cell.activation = MDM_ACT_ACTIVATED;
    cell.address = 10u << 24 | 20u << 16 | 30u << 8 | 41;
    cell.gateway = 10u << 24 | 20u << 16 | 30u << 8 | 42;
    cell.mask = 0xfffffffcu;
    cell.dns[0] = 198u << 24 | 51u << 16 | 100u << 8 | 1;
    cell.dns[1] = 198u << 24 | 51u << 16 | 100u << 8 | 2;
    cell.mtu = 1400;
    return 0;
}

static int op_disconnect(void *c)
{
    disconnect_calls++;
    cell.activation = MDM_ACT_DEACTIVATED;
    cell.address = cell.gateway = cell.mask = cell.dns[0] = cell.dns[1] = cell.mtu = 0;
    return 0;
}

static void op_refresh(void *c, unsigned what) { refreshes[what]++; }

/* a message Windows sends: what reached the "modem", and what it then says */
static uint8_t sent[MDM_SMS_PDU];
static uint32_t sent_n, send_calls;
static int send_result;

static int op_sms_send(void *c, const uint8_t *pdu, uint32_t n, uint32_t *reference)
{
    send_calls++;
    sent_n = n;
    memcpy(sent, pdu, n);
    *reference = 77;
    return send_result;
}
static const struct mdm_mbim_ops ops = {NULL, op_radio, op_connect, op_disconnect, op_refresh, op_sms_send};

static uint32_t g32(const uint8_t *c)
{
    return (uint32_t)c[0] | (uint32_t)c[1] << 8 | (uint32_t)c[2] << 16 | (uint32_t)c[3] << 24;
}

static void p32(uint8_t *c, uint32_t v)
{
    c[0] = (uint8_t)v;
    c[1] = (uint8_t)(v >> 8);
    c[2] = (uint8_t)(v >> 16);
    c[3] = (uint8_t)(v >> 24);
}

static uint32_t command_bytes(const uint8_t *uuid, uint32_t cid, uint32_t set, const void *info, uint32_t n)
{
    p32(msg, 3);
    p32(msg + 4, 48 + n);
    p32(msg + 8, ++tid);
    p32(msg + 12, 1);
    p32(msg + 16, 0);
    memcpy(msg + 20, uuid, 16);
    p32(msg + 36, cid);
    p32(msg + 40, set);
    p32(msg + 44, n);
    if (n)
        memcpy(msg + 48, info, n);
    return 48 + n;
}

/* a command, whole; the answer's status, its information buffer in *info, the buffer's length in *n */
static uint32_t command(const uint8_t *uuid, uint32_t cid, uint32_t set, const void *in, uint32_t in_n,
                        const uint8_t **info, uint32_t *n)
{
    uint32_t k = mdm_mbim_in(&m, msg, command_bytes(uuid, cid, set, in, in_n), out, sizeof(out));
    CHECK(k >= 48 && g32(out) == 0x80000003u && g32(out + 4) == k && g32(out + 8) == tid && g32(out + 12) == 1 &&
          g32(out + 16) == 0);
    CHECK(memcmp(out + 20, uuid, 16) == 0 && g32(out + 36) == cid && g32(out + 44) == k - 48);
    *info = out + 48;
    *n = k - 48;
    return g32(out + 40);
}

static uint32_t query(uint32_t cid, const uint8_t **info, uint32_t *n)
{
    return command(basic, cid, 0, NULL, 0, info, n);
}

/* the text an (offset, size) pair at `at` points to; "" for the pair 0, 0 */
static const char *text(const uint8_t *info, uint32_t n, uint32_t at)
{
    static char t[4][128];
    static unsigned turn;
    uint32_t off = g32(info + at), size = g32(info + at + 4);
    char *o = t[turn++ & 3];
    CHECK(off <= n && size <= n - off && size / 2 < 128 && !(off & 3) && !(size & 1) && (size != 0 || off == 0));
    for (uint32_t i = 0; i < size / 2; i++) {
        CHECK(info[off + 2 * i + 1] == 0);
        o[i] = (char)info[off + 2 * i];
    }
    o[size / 2] = 0;
    return o;
}

static bool same(const char *a, const char *b) { return strlen(a) == strlen(b) && memcmp(a, b, strlen(a)) == 0; }

/* the next notification: its command, 0 when there is none */
static uint32_t notified(const uint8_t **info, uint32_t *n)
{
    uint32_t k = mdm_mbim_notify(&m, out, sizeof(out));
    if (!k)
        return 0;
    CHECK(k >= 44 && g32(out) == 0x80000007u && g32(out + 4) == k && g32(out + 8) == 0 && g32(out + 12) == 1 &&
          g32(out + 16) == 0 && memcmp(out + 20, basic, 16) == 0 && g32(out + 40) == k - 44);
    *info = out + 44;
    *n = k - 44;
    return g32(out + 36);
}

static uint32_t put_text(uint8_t *info, uint32_t pair, uint32_t at, const char *s)
{
    uint32_t n = (uint32_t)strlen(s);
    p32(info + pair, n ? at : 0);
    p32(info + pair + 4, 2 * n);
    for (uint32_t i = 0; i < n; i++) {
        info[at + 2 * i] = (uint8_t)s[i];
        info[at + 2 * i + 1] = 0;
    }
    return at + ((2 * n + 3) & ~3u);
}

static uint32_t connect_info(uint8_t *info, uint32_t session, uint32_t activate, const char *apn, const char *user,
                             const char *password, uint32_t auth, uint32_t ip)
{
    uint32_t at = 60;
    memset(info, 0, 400);
    p32(info, session);
    p32(info + 4, activate);
    at = put_text(info, 8, at, apn);
    at = put_text(info, 16, at, user);
    at = put_text(info, 24, at, password);
    p32(info + 36, auth);
    p32(info + 40, ip);
    memcpy(info + 44, internet, 16);
    return at;
}

static void parsers(void)
{
    char t[32];
    /* a card number of 19 digits and of 20; swapped halves, an F filling the last one */
    static const uint8_t c19[10] = {0x98, 0x10, 0x32, 0x54, 0x76, 0x98, 0x10, 0x32, 0x54, 0xf6};
    static const uint8_t c20[10] = {0x98, 0x10, 0x32, 0x54, 0x76, 0x98, 0x10, 0x32, 0x54, 0x76};
    /* a subscriber number of 15 digits: length 8, parity half 9, then the digits */
    static const uint8_t i15[9] = {0x08, 0x09, 0x10, 0x10, 0x32, 0x54, 0x76, 0x98, 0x10};
    static const uint8_t i14[9] = {0x08, 0x01, 0x10, 0x10, 0x32, 0x54, 0x76, 0x98, 0xf0};
    CHECK(mdm_bcd_text(c19, 10, t, sizeof(t)) == 19 && same(t, "8901234567890123456"));
    CHECK(mdm_bcd_text(c20, 10, t, sizeof(t)) == 20 && same(t, "89012345678901234567"));
    CHECK(mdm_bcd_text(c20, 10, t, 20) == 0 && mdm_bcd_text(c20, 0, t, sizeof(t)) == 0);
    CHECK(mdm_imsi_text(i15, 9, t, 16) == 15 && same(t, "001012345678901"));
    CHECK(mdm_imsi_text(i14, 9, t, 16) == 14 && same(t, "00101234567890"));
    CHECK(mdm_imsi_text(i15, 8, t, 16) == 0 && mdm_imsi_text(i15, 9, t, 15) == 0 && mdm_imsi_text(i15, 1, t, 16) == 0);
    {
        static const uint8_t bad[9] = {0x09, 0x09, 0x10, 0x10, 0x32, 0x54, 0x76, 0x98, 0x10};
        CHECK(mdm_imsi_text(bad, 9, t, 16) == 0);
    }
    {
        static const uint8_t bad[9] = {0x08, 0x09, 0x1a, 0x10, 0x32, 0x54, 0x76, 0x98, 0x10};
        CHECK(mdm_imsi_text(bad, 9, t, 16) == 0);
    }
    {
        static const uint8_t empty[9] = {0x08, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
        CHECK(mdm_imsi_text(empty, 9, t, 16) == 0);
    }
    CHECK(mdm_digits_text((const uint8_t *)"004400112233445", 15, t, 16) == 15 && same(t, "004400112233445"));
    CHECK(mdm_digits_text((const uint8_t *)"00440011223344x", 15, t, 16) == 0 &&
          mdm_digits_text((const uint8_t *)"1234", 4, t, 4) == 0 &&
          mdm_digits_text((const uint8_t *)"", 0, t, 16) == 0);
    CHECK(mdm_plmn_text(1, 1, false, t, 7) == 5 && same(t, "00101"));
    CHECK(mdm_plmn_text(1, 1, true, t, 7) == 6 && same(t, "001001"));
    CHECK(mdm_plmn_text(999, 990, true, t, 7) == 6 && same(t, "999990"));
    CHECK(mdm_plmn_text(1000, 1, false, t, 7) == 0 && mdm_plmn_text(1, 100, false, t, 7) == 0 &&
          mdm_plmn_text(1, 1, false, t, 6) == 0);
    CHECK(mdm_name_text((const uint8_t *)"Test\x01 Net\xff", 10, t, sizeof(t)) == 8 && same(t, "Test Net"));
    CHECK(mdm_name_text((const uint8_t *)"abcdef", 6, t, 4) == 3 && same(t, "abc"));
    CHECK(mdm_rssi_code(-113) == 0 && mdm_rssi_code(-120) == 0 && mdm_rssi_code(-111) == 1 &&
          mdm_rssi_code(-83) == 15 && mdm_rssi_code(-51) == 31 && mdm_rssi_code(-40) == 31 && mdm_rssi_code(0) == 99 &&
          mdm_rssi_code(-141) == 99);
    CHECK(mdm_data_class(4) == MDM_CLASS_GPRS && mdm_data_class(5) == MDM_CLASS_UMTS &&
          mdm_data_class(8) == MDM_CLASS_LTE && mdm_data_class(12) == MDM_CLASS_SA && mdm_data_class(0) == 0);
    printf("ok parsers\n");
}

static uint32_t slot_asked;
static int slot_answer;

static int op_slot(void *ctx, uint32_t slot)
{
    slot_asked = slot;
    if (slot_answer == 0)
        cell.slot = slot;
    return slot_answer;
}
static const struct mdm_mbim_ops ops2 = {NULL, op_radio, op_connect, op_disconnect, op_refresh, op_sms_send, op_slot};

/* Microsoft's extensions of Basic Connect */
static void extensions(void)
{
    static const uint8_t ex[16] = {0x3d, 0x01, 0xdc, 0xc5, 0xfe, 0xf5, 0x4d, 0x05,
                                   0x0d, 0x3a, 0xbe, 0xf7, 0x05, 0x8e, 0x9a, 0xaf};
    const uint8_t *i;
    uint8_t q[64];
    uint32_t n, k, at;
    /* without the slot operation the service is not there */
    CHECK(command(ex, 5, 0, NULL, 0, &i, &n) == 9);
    memset(&m, 0, sizeof(m));
    mdm_mbim_init(&m, &cell, &ops2);
    p32(msg, 1);
    p32(msg + 4, 16);
    p32(msg + 8, 9);
    p32(msg + 12, 4096);
    cell.reg = MDM_REG_HOME;
    cell.packet = MDM_PACKET_ATTACHED;
    cell.data_class = MDM_CLASS_NSA;
    cell.classes = MDM_CLASS_LTE | MDM_CLASS_NSA;
    cell.nr_rsrp = 62;
    cell.nr_snr = 72;
    cell.rssi = 20;
    cell.slot = 1;
    cell.slot_state[0] = 5;
    cell.slot_state[1] = 3;
    CHECK(mdm_mbim_in(&m, msg, 16, out, sizeof(out)) == 16 && m.open && !m.ex2 &&
          mdm_mbim_notify(&m, out, sizeof(out)) == 0);
    /* the services: Basic Connect and this one (no messages here), each whole */
    CHECK(query(16, &i, &n) == 0 && g32(i) == 2);
    at = g32(i + 16);
    CHECK(at + g32(i + 20) == n && memcmp(i + at, ex, 16) == 0 && g32(i + at + 24) == 5 && g32(i + 20) == 28 + 20 &&
          g32(i + 8) + g32(i + 12) == at);
    /* before the version is spoken: no 5G in any answer, 5G beside LTE told as LTE, the old lengths */
    CHECK(query(9, &i, &n) == 0 && g32(i + 12) == MDM_CLASS_LTE);
    CHECK(query(10, &i, &n) == 0 && n == 28 && g32(i + 8) == MDM_CLASS_LTE);
    CHECK(query(11, &i, &n) == 0 && n == 20 && g32(i) == 20);
    CHECK(query(1, &i, &n) == 0 && g32(i + 16) == 0x3f);
    /* the version: MBIM 1.0, extensions 2.0 or the host's lower one */
    q[0] = 0;
    q[1] = 1;
    q[2] = 0;
    q[3] = 1;
    CHECK(command(ex, 15, 0, q, 4, &i, &n) == 0 && n == 4 && g32(i) == 0x01000100u && !m.ex2);
    q[3] = 3;
    CHECK(command(ex, 15, 0, q, 4, &i, &n) == 0 && n == 4 && g32(i) == 0x02000100u && m.ex2);
    CHECK(command(ex, 15, 0, q, 3, &i, &n) == 21 && command(ex, 15, 1, q, 4, &i, &n) == 9);
    /* 5G now: classes, the longer answers, the cell's strength in place of the RSSI */
    CHECK(query(1, &i, &n) == 0 && g32(i + 16) == 0xff);
    CHECK(query(9, &i, &n) == 0 && g32(i + 12) == 0x60 && g32(i + 48) == 0xff && (!g32(i + 20) || g32(i + 20) >= 52));
    CHECK(query(10, &i, &n) == 0 && n == 32 && g32(i + 8) == MDM_CLASS_NSA && g32(i + 28) == 0);
    CHECK(query(11, &i, &n) == 0 && n == 52 && g32(i) == 99 && g32(i + 20) == 28 && g32(i + 24) == 24 &&
          g32(i + 28) == 1 && g32(i + 32) == 62 && g32(i + 36) == 72 && g32(i + 40) == 0 && g32(i + 44) == 0 &&
          g32(i + 48) == MDM_CLASS_NSA);
    cell.nr_rsrp = 64;
    CHECK(mdm_mbim_notify(&m, out, sizeof(out)) == 0); /* (2 dB: not told) */
    cell.nr_rsrp = 66;
    CHECK(notified(&i, &n) == 11 && n == 52 && g32(i + 32) == 66 && notified(&i, &n) == 0);
    cell.data_class = MDM_CLASS_LTE;
    cell.classes = MDM_CLASS_LTE;
    cell.nr_rsrp = MDM_RSRP_UNKNOWN;
    cell.nr_snr = MDM_SNR_UNKNOWN;
    for (k = 0; k < 4 && notified(&i, &n); k++)
        ;
    CHECK(k >= 2 && k < 4 && query(11, &i, &n) == 0 && n == 28 && g32(i) == 20 && g32(i + 20) == 0 && g32(i + 24) == 0);
    /* two slots, one in use */
    CHECK(command(ex, 5, 0, NULL, 0, &i, &n) == 0 && n == 20 && g32(i) == 1 && g32(i + 4) == 2 && g32(i + 8) == 1);
    CHECK(command(ex, 6, 0, NULL, 0, &i, &n) == 0 && g32(i + 64) == 0 && g32(i + 40) == 68 &&
          same(text(i, n, 40), "004400112233445"));
    p32(q, 0);
    CHECK(command(ex, 8, 0, q, 4, &i, &n) == 0 && n == 8 && g32(i) == 0 && g32(i + 4) == 5);
    p32(q, 1);
    CHECK(command(ex, 8, 0, q, 4, &i, &n) == 0 && g32(i) == 1 && g32(i + 4) == 3);
    p32(q, 2);
    CHECK(command(ex, 8, 0, q, 4, &i, &n) == 21 && command(ex, 8, 1, q, 4, &i, &n) == 9);
    /* the second card appears: told as this service's own notification */
    cell.slot_state[1] = 5;
    k = mdm_mbim_notify(&m, out, sizeof(out));
    CHECK(k == 44 + 8 && memcmp(out + 20, ex, 16) == 0 && g32(out + 36) == 8 && g32(out + 44) == 1 &&
          g32(out + 48) == 5 && mdm_mbim_notify(&m, out, sizeof(out)) == 0);
    /* which one is in use: read, chosen, refused in a call, nonsense refused; the answer always says the one there
     * is */
    CHECK(command(ex, 7, 0, NULL, 0, &i, &n) == 0 && n == 16 && g32(i) == 1 && g32(i + 4) == 12 && g32(i + 8) == 4 &&
          g32(i + 12) == 0);
    { /* before the card is read: the slot chosen before */
        uint32_t was = cell.slot;
        cell.slot = 0;
        cell.slot_kept = 2;
        CHECK(command(ex, 7, 0, NULL, 0, &i, &n) == 0 && g32(i + 12) == 1);
        cell.slot = 1;
        CHECK(command(ex, 7, 0, NULL, 0, &i, &n) == 0 && g32(i + 12) == 0);
        cell.slot = was;
        cell.slot_kept = 0;
    }
    p32(q, 1);
    p32(q + 4, 12);
    p32(q + 8, 4);
    p32(q + 12, 1);
    CHECK(command(ex, 7, 1, q, 16, &i, &n) == 0 && slot_asked == 2 && n == 16 && g32(i + 12) == 1);
    slot_answer = EBUSY;
    p32(q + 12, 0);
    CHECK(command(ex, 7, 1, q, 16, &i, &n) == 15 && slot_asked == 1 && n == 16 && g32(i + 12) == 1);
    slot_answer = 0;
    slot_asked = 0;
    p32(q + 12, 2);
    CHECK(command(ex, 7, 1, q, 16, &i, &n) == 21 && n == 16);
    p32(q + 12, 0);
    p32(q + 4, 16);
    CHECK(command(ex, 7, 1, q, 16, &i, &n) == 21);
    p32(q + 4, 0xfffffffcu);
    CHECK(command(ex, 7, 1, q, 16, &i, &n) == 21 && command(ex, 7, 1, q, 12, &i, &n) == 21 && slot_asked == 0);
    CHECK(command(ex, 3, 0, NULL, 0, &i, &n) == 9);
    /* closed and opened again: the version is spoken anew */
    CHECK(mdm_mbim_in(&m, msg, (p32(msg, 1), p32(msg + 4, 16), p32(msg + 8, 9), p32(msg + 12, 4096), 16), out,
                      sizeof(out)) == 16 &&
          !m.ex2);
    CHECK(mdm_rsrp_code(-157) == 0 && mdm_rsrp_code(-156) == 1 && mdm_rsrp_code(-95) == 62 &&
          mdm_rsrp_code(-31) == 126 && mdm_rsrp_code(-32768) == 127 && mdm_snr_code(-231) == 0 &&
          mdm_snr_code(-230) == 1 && mdm_snr_code(0) == 47 && mdm_snr_code(400) == 127 && mdm_snr_code(-32768) == 128);
    printf("ok extensions\n");
}

int main(void)
{
    const uint8_t *info;
    uint8_t in[512];
    uint32_t n, k;

    parsers();
    mdm_mbim_init(&m, &cell, &ops);

    /* no modem: OPEN is refused, a command says "not opened", CLOSE is still answered */
    p32(msg, 1);
    p32(msg + 4, 16);
    p32(msg + 8, 7);
    p32(msg + 12, 4096);
    CHECK(mdm_mbim_in(&m, msg, 16, out, sizeof(out)) == 16 && g32(out) == 0x80000001u && g32(out + 4) == 16 &&
          g32(out + 8) == 7 && g32(out + 12) == 2);
    CHECK(!m.open && m.opens == 1);
    k = mdm_mbim_in(&m, msg, command_bytes(basic, 1, 0, NULL, 0), out, sizeof(out));
    CHECK(k == 16 && g32(out) == 0x80000004u && g32(out + 8) == tid && g32(out + 12) == 5 && m.errors == 1);
    p32(msg, 2);
    p32(msg + 4, 12);
    p32(msg + 8, 8);
    CHECK(mdm_mbim_in(&m, msg, 12, out, sizeof(out)) == 16 && g32(out) == 0x80000002u && g32(out + 8) == 8 &&
          g32(out + 12) == 0 && m.closes == 1);
    CHECK(mdm_mbim_notify(&m, out, sizeof(out)) == 0);
    /* a modem that did not say what device it is: refused as well */
    cell.modem = true;
    p32(msg, 1);
    p32(msg + 4, 16);
    p32(msg + 8, 9);
    p32(msg + 12, 4096);
    CHECK(mdm_mbim_in(&m, msg, 16, out, sizeof(out)) == 16 && g32(out + 12) == 2 && !m.open);

    /* a modem: its card not read yet */
    memcpy(cell.device_id, "004400112233445", 16);
    memcpy(cell.firmware, "FW-1.2.3", 9);
    memcpy(cell.hardware, "HW-A", 5);
    cell.rssi = 99;
    CHECK(mdm_mbim_in(&m, msg, 16, out, sizeof(out)) == 16 && g32(out) == 0x80000001u && g32(out + 12) == 0 && m.open &&
          m.opens == 3);
    CHECK(mdm_mbim_notify(&m, out, sizeof(out)) == 0); /* (nothing changed since OPEN) */

    /* DEVICE_CAPS */
    CHECK(query(1, &info, &n) == 0 && n == 64 + 32 + 16 + 8);
    CHECK(g32(info) == 1 && g32(info + 4) == 1 && g32(info + 8) == 1 && g32(info + 12) == 2 && g32(info + 16) == 0x3f &&
          g32(info + 20) == 0 && g32(info + 24) == 0 && g32(info + 28) == 1 && g32(info + 32) == 0 &&
          g32(info + 36) == 0);
    CHECK(same(text(info, n, 40), "004400112233445") && same(text(info, n, 48), "FW-1.2.3") &&
          same(text(info, n, 56), "HW-A"));
    CHECK(command(basic, 1, 1, NULL, 0, &info, &n) == 9 && n == 0); /* (it cannot be set) */

    /* SUBSCRIBER_READY_STATUS: no card */
    cell.ready = MDM_READY_NO_SIM;
    CHECK(query(2, &info, &n) == 0 && n == 28 && g32(info) == 2 && g32(info + 4) == 0 && g32(info + 8) == 0 &&
          g32(info + 12) == 0 && g32(info + 24) == 0);
    CHECK(refreshes[MDM_REFRESH_CARD] == 1 && mdm_mbim_notify(&m, out, sizeof(out)) == 0);
    /* a card: its number is told while it initialises; the subscriber's only once it is ready */
    cell.ready = MDM_READY_OFF;
    memcpy(cell.iccid, "8901234567890123456", 20);
    memcpy(cell.subscriber_id, "001012345678901", 16);
    CHECK(notified(&info, &n) == 2 && g32(info) == 0 && same(text(info, n, 12), "8901234567890123456") &&
          g32(info + 4) == 0 && g32(info + 8) == 0);
    CHECK(notified(&info, &n) == 0);
    cell.ready = MDM_READY_INITIALIZED;
    CHECK(notified(&info, &n) == 2 && g32(info) == 1 && same(text(info, n, 4), "001012345678901") &&
          same(text(info, n, 12), "8901234567890123456"));
    CHECK(n == 28 + 32 + 40 && notified(&info, &n) == 0);
    /* waiting for its PIN: Windows is told so; a PIN it sends goes nowhere */
    cell.ready = MDM_READY_LOCKED;
    cell.pin = 1;
    CHECK(query(2, &info, &n) == 0 && g32(info) == 6 && g32(info + 4) == 0);
    CHECK(query(4, &info, &n) == 0 && n == 12 && g32(info) == 2 && g32(info + 4) == 1 && g32(info + 8) == 0xffffffffu);
    cell.pin = 2;
    CHECK(query(4, &info, &n) == 0 && g32(info) == 11 && g32(info + 4) == 1);
    {
        uint32_t before = m.unsupported;
        memset(in, 0, 64);
        p32(in, 2);
        p32(in + 4, 0); /* PIN1, "enter" */
        k = put_text(in, 8, 24, "0000");
        CHECK(command(basic, 4, 1, in, k, &info, &n) == 9 && n == 0 && m.unsupported == before + 1);
        CHECK(radio_calls == 0 && connect_calls == 0 && disconnect_calls == 0);
    }
    cell.ready = MDM_READY_INITIALIZED;
    cell.pin = 0;
    CHECK(query(4, &info, &n) == 0 && g32(info) == 0 && g32(info + 4) == 0);
    cell.ready = MDM_READY_NO_SIM;
    CHECK(query(4, &info, &n) == 3 && n == 0);
    cell.ready = MDM_READY_INITIALIZED;
    CHECK(query(5, &info, &n) == 0 && n == 160);
    for (unsigned i = 0; i < 160; i++)
        CHECK(info[i] == 0);
    while (notified(&info, &n))
        ;

    /* RADIO_STATE: query, then Windows turns it on and off */
    CHECK(query(3, &info, &n) == 0 && n == 8 && g32(info) == 1 && g32(info + 4) == 0 &&
          refreshes[MDM_REFRESH_RADIO] == 1);
    p32(in, 1);
    CHECK(command(basic, 3, 1, in, 4, &info, &n) == 0 && n == 8 && g32(info + 4) == 1 && radio_calls == 1 &&
          cell.radio && m.radio_sets == 1);
    CHECK(notified(&info, &n) == 0); /* (the answer told it) */
    p32(in, 2);
    CHECK(command(basic, 3, 1, in, 4, &info, &n) == 21 && n == 0 && radio_calls == 1);
    CHECK(command(basic, 3, 1, in, 3, &info, &n) == 21 && radio_calls == 1);
    cell.radio = false; /* (the modem's own doing) */
    CHECK(notified(&info, &n) == 3 && g32(info + 4) == 0 && notified(&info, &n) == 0);
    cell.radio = true;
    CHECK(notified(&info, &n) == 3 && g32(info + 4) == 1);

    /* HOME_PROVIDER */
    CHECK(query(6, &info, &n) == 14 && n == 0); /* (not read yet) */
    memcpy(cell.home_id, "00101", 6);
    memcpy(cell.home_name, "Test Net", 9);
    CHECK(query(6, &info, &n) == 0 && n == 32 + 12 + 16 && same(text(info, n, 0), "00101") && g32(info + 8) == 1 &&
          same(text(info, n, 12), "Test Net") && g32(info + 20) == 1 && g32(info + 24) == 99 && g32(info + 28) == 99);

    /* REGISTER_STATE: searching, then registered at home (a notification), roaming */
    cell.reg = MDM_REG_SEARCHING;
    cell.packet = MDM_PACKET_DETACHED;
    CHECK(query(9, &info, &n) == 0 && n == 48 && g32(info) == 0 && g32(info + 4) == 2 && g32(info + 8) == 1 &&
          g32(info + 12) == 0 && g32(info + 16) == 1 && g32(info + 20) == 0 && g32(info + 24) == 0 &&
          g32(info + 44) == 3);
    CHECK(query(10, &info, &n) == 0 && n == 28 && g32(info + 4) == 4 && g32(info + 8) == 0);
    cell.reg = MDM_REG_HOME;
    cell.packet = MDM_PACKET_ATTACHED;
    cell.data_class = MDM_CLASS_LTE;
    cell.rssi = 20;
    cell.up_bps = 50000000;
    cell.down_bps = 5000000000ull;
    memcpy(cell.serving_id, "00101", 6);
    memcpy(cell.serving_name, "Test Net", 9);
    CHECK(notified(&info, &n) == 9 && g32(info + 4) == 3 && g32(info + 12) == 0x20 &&
          same(text(info, n, 20), "00101") && same(text(info, n, 28), "Test Net") && g32(info + 36) == 0 &&
          g32(info + 40) == 0);
    CHECK(notified(&info, &n) == 10 && g32(info + 4) == 2 && g32(info + 8) == 0x20 && g32(info + 12) == 50000000 &&
          g32(info + 16) == 0 && g32(info + 20) == (uint32_t)5000000000ull && g32(info + 24) == 1);
    CHECK(notified(&info, &n) == 11 && n == 20 && g32(info) == 20 && g32(info + 4) == 99);
    CHECK(notified(&info, &n) == 0);
    CHECK(query(6, &info, &n) == 0 && g32(info + 8) == 0x11); /* (home and registered) */
    memset(in, 0, 16);                                        /* set: automatic */
    CHECK(command(basic, 9, 1, in, 16, &info, &n) == 0 && g32(info + 4) == 3);
    p32(in + 8, 1); /* set: manual, a named network */
    CHECK(command(basic, 9, 1, in, 16, &info, &n) == 9 && n == 0);
    p32(in, 0); /* packet service set: attach */
    CHECK(command(basic, 10, 1, in, 4, &info, &n) == 0 && g32(info + 4) == 2);
    p32(in, 1); /* detach */
    CHECK(command(basic, 10, 1, in, 4, &info, &n) == 9);
    cell.reg = MDM_REG_ROAMING;
    memcpy(cell.serving_id, "00102", 6);
    CHECK(notified(&info, &n) == 9 && g32(info + 4) == 4 && same(text(info, n, 20), "00102") &&
          notified(&info, &n) == 0);
    CHECK(query(6, &info, &n) == 0 && g32(info + 8) == 1);
    cell.reg = MDM_REG_HOME;
    memcpy(cell.serving_id, "00101", 6);
    CHECK(notified(&info, &n) == 9);

    /* SIGNAL_STATE: told when it moved by two units, or by what Windows set; never when Windows said so */
    CHECK(query(11, &info, &n) == 0 && g32(info) == 20 && g32(info + 8) == 0 && g32(info + 12) == 0);
    cell.rssi = 21;
    CHECK(notified(&info, &n) == 0);
    cell.rssi = 22;
    CHECK(notified(&info, &n) == 11 && g32(info) == 22);
    p32(in, 30);
    p32(in + 4, 5);
    p32(in + 8, 0);
    CHECK(command(basic, 11, 1, in, 12, &info, &n) == 0 && g32(info) == 22 && g32(info + 8) == 30 &&
          g32(info + 12) == 5);
    cell.rssi = 26;
    CHECK(notified(&info, &n) == 0);
    cell.rssi = 27;
    CHECK(notified(&info, &n) == 11 && g32(info) == 27 && g32(info + 12) == 5);
    cell.rssi = 99;
    CHECK(notified(&info, &n) == 11 && g32(info) == 99);
    p32(in + 4, 0xffffffffu);
    CHECK(command(basic, 11, 1, in, 12, &info, &n) == 0);
    cell.rssi = 10;
    CHECK(notified(&info, &n) == 0);
    CHECK(command(basic, 11, 1, in, 8, &info, &n) == 21);

    /* CONNECT: refused by the state it is in, each with its status and no request to the modem */
    k = connect_info(in, 0, 1, "internet.test", "", "", 0, 1);
    cell.radio = false;
    CHECK(command(basic, 12, 1, in, k, &info, &n) == 20 && n == 36 && g32(info + 4) == 3 && connect_calls == 0);
    cell.radio = true;
    cell.reg = MDM_REG_SEARCHING;
    CHECK(command(basic, 12, 1, in, k, &info, &n) == 7 && connect_calls == 0);
    cell.reg = MDM_REG_HOME;
    cell.packet = MDM_PACKET_DETACHED;
    CHECK(command(basic, 12, 1, in, k, &info, &n) == 12 && connect_calls == 0);
    cell.packet = MDM_PACKET_ATTACHED;
    cell.ready = MDM_READY_NO_SIM;
    CHECK(command(basic, 12, 1, in, k, &info, &n) == 3 && connect_calls == 0);
    cell.ready = MDM_READY_OFF;
    CHECK(command(basic, 12, 1, in, k, &info, &n) == 14 && connect_calls == 0);
    cell.ready = MDM_READY_INITIALIZED;
    while (notified(&info, &n))
        ;
    /* a session other than 0, MS-CHAPv2, IPv6 only, a text that is not ASCII, one too long, one outside the buffer */
    k = connect_info(in, 1, 1, "internet.test", "", "", 0, 1);
    CHECK(command(basic, 12, 1, in, k, &info, &n) == 21 && n == 0);
    k = connect_info(in, 0, 1, "internet.test", "u", "p", 3, 1);
    CHECK(command(basic, 12, 1, in, k, &info, &n) == 9 && n == 0);
    k = connect_info(in, 0, 1, "internet.test", "", "", 0, 2);
    CHECK(command(basic, 12, 1, in, k, &info, &n) == 9);
    k = connect_info(in, 0, 1, "internet.test", "", "", 0, 1);
    in[60 + 3] = 0x4e;
    CHECK(command(basic, 12, 1, in, k, &info, &n) == 18 && n == 36);
    {
        char longer[102];
        memset(longer, 'a', 101);
        longer[101] = 0;
        k = connect_info(in, 0, 1, longer, "", "", 0, 1);
        CHECK(command(basic, 12, 1, in, k, &info, &n) == 26 && n == 0);
        longer[100] = 0;
        k = connect_info(in, 0, 1, longer, "", "", 0, 1);
        CHECK(command(basic, 12, 1, in, k, &info, &n) == 0 && connect_calls == 1 && strlen(asked.apn) == 100 &&
              m.apn_chars == 100);
        CHECK(command(basic, 12, 1, in, k, &info, &n) == 13 && connect_calls == 1); /* (one session) */
        k = connect_info(in, 0, 0, "", "", "", 0, 0);
        CHECK(command(basic, 12, 1, in, k, &info, &n) == 0 && disconnect_calls == 1 && g32(info + 4) == 3);
    }
    k = connect_info(in, 0, 1, "internet.test", "", "", 0, 1);
    p32(in + 12, 4000);
    CHECK(command(basic, 12, 1, in, k, &info, &n) == 21 && connect_calls == 1);
    CHECK(command(basic, 12, 1, in, 59, &info, &n) == 21);
    while (notified(&info, &n))
        ;
    /* refused by the network: the cause goes to Windows */
    connect_result = EIO;
    k = connect_info(in, 0, 1, "wrong.test", "", "", 0, 1);
    CHECK(command(basic, 12, 1, in, k, &info, &n) == 2 && n == 36 && connect_calls == 2 && g32(info + 4) == 3 &&
          g32(info + 32) == 33);
    connect_result = 0;
    cell.nw_error = 0;
    /* accepted: with the access point's name, the user name, the password and CHAP as Windows gave them */
    k = connect_info(in, 0, 1, "internet.test", "someone", "something", 2, 0);
    CHECK(command(basic, 12, 1, in, k, &info, &n) == 0 && n == 36 && connect_calls == 3);
    CHECK(same(asked.apn, "internet.test") && same(asked.user, "someone") && same(asked.password, "something") &&
          asked.auth == 2 && asked.ip_type == 0);
    CHECK(g32(info) == 0 && g32(info + 4) == 1 && g32(info + 8) == 0 && g32(info + 12) == 1 &&
          memcmp(info + 16, internet, 16) == 0 && g32(info + 32) == 0);
    CHECK(m.connects == 14 && m.apn_given == 1 && m.apn_chars == 13 && m.user_given == 1);
    /* the addresses: as a notification, and when asked */
    CHECK(notified(&info, &n) == 15 && n == 60 + 8 + 4 + 8);
    CHECK(g32(info) == 0 && g32(info + 4) == 15 && g32(info + 8) == 0 && g32(info + 12) == 1 && g32(info + 16) == 60 &&
          g32(info + 20) == 0 && g32(info + 28) == 68 && g32(info + 36) == 2 && g32(info + 40) == 72 &&
          g32(info + 52) == 1400 && g32(info + 56) == 0);
    CHECK(g32(info + 60) == 30 && info[64] == 10 && info[65] == 20 && info[66] == 30 && info[67] == 41 &&
          info[71] == 42 && info[72] == 198 && info[75] == 1 && info[79] == 2);
    CHECK(notified(&info, &n) == 0);
    memset(in, 0, 60);
    CHECK(command(basic, 15, 0, in, 60, &info, &n) == 0 && n == 80 && g32(info + 60) == 30);
    p32(in, 3);
    CHECK(command(basic, 15, 0, in, 60, &info, &n) == 21);
    /* CONNECT query; a session with no access point named uses the modem's own */
    memset(in, 0, 36);
    CHECK(command(basic, 12, 0, in, 36, &info, &n) == 0 && g32(info + 4) == 1 && refreshes[MDM_REFRESH_SESSION] == 1);
    /* the network ends the session: Windows is told, with no addresses left */
    op_disconnect(NULL);
    disconnect_calls = 0;
    CHECK(notified(&info, &n) == 12 && n == 36 && g32(info + 4) == 3 && g32(info + 12) == 0);
    CHECK(notified(&info, &n) == 15 && n == 60 && g32(info + 4) == 0 && g32(info + 12) == 0);
    CHECK(notified(&info, &n) == 0);
    k = connect_info(in, 0, 0, "", "", "", 0, 0);
    CHECK(command(basic, 12, 1, in, k, &info, &n) == 16 && disconnect_calls == 0); /* (nothing to end) */
    k = connect_info(in, 0, 1, "", "", "", 0, 0);
    CHECK(command(basic, 12, 1, in, k, &info, &n) == 0 && asked.apn[0] == 0 && asked.user[0] == 0 && m.apn_given == 0 &&
          m.user_given == 0);
    while (notified(&info, &n))
        ;

    /* PROVISIONED_CONTEXTS: the modem's default profile, once read; it cannot be changed */
    CHECK(query(13, &info, &n) == 22 && n == 0 && refreshes[MDM_REFRESH_PROFILE] == 1);
    cell.profile = true;
    memcpy(cell.apn, "default.test", 13);
    cell.profile_auth = 1;
    CHECK(query(13, &info, &n) == 0 && n == 12 + 52 + 24 && g32(info) == 1 && g32(info + 4) == 12 &&
          g32(info + 8) == 76);
    CHECK(g32(info + 12) == 1 && memcmp(info + 16, internet, 16) == 0 &&
          same(text(info + 12, 76, 20), "default.test") && g32(info + 12 + 28) == 0 && g32(info + 12 + 36) == 0 &&
          g32(info + 12 + 48) == 1);
    cell.apn[0] = 0;
    CHECK(query(13, &info, &n) == 0 && n == 12 + 52 && g32(info + 12 + 20) == 0);
    CHECK(command(basic, 13, 1, in, 52, &info, &n) == 9);

    /* DEVICE_SERVICES: Basic Connect and the commands answered */
    CHECK(query(16, &info, &n) == 0 && g32(info) == 1 && g32(info + 4) == 0 && g32(info + 8) == 16 &&
          g32(info + 12) == n - 16 && memcmp(info + 16, basic, 16) == 0 && g32(info + 32) == 0 && g32(info + 36) == 0 &&
          g32(info + 40) == 15 && n == 16 + 28 + 60 && g32(info + 44) == 1 && g32(info + 44 + 56) == 20);

    /* PACKET_STATISTICS */
    cell.in_octets = 0x100000002ull;
    cell.in_packets = 7;
    cell.out_octets = 900;
    cell.out_packets = 5;
    cell.in_discards = 1;
    cell.out_discards = 2;
    CHECK(query(20, &info, &n) == 0 && n == 48 && g32(info) == 1 && g32(info + 4) == 0 && g32(info + 8) == 2 &&
          g32(info + 12) == 1 && g32(info + 16) == 7 && g32(info + 24) == 900 && g32(info + 32) == 5 &&
          g32(info + 40) == 0 && g32(info + 44) == 2 && refreshes[MDM_REFRESH_COUNTS] == 1);

    /* what is not offered: other commands of Basic Connect, another service */
    {
        static const uint32_t no[] = {7, 8, 14, 21, 22, 23, 24, 17, 99};
        for (unsigned i = 0; i < sizeof(no) / sizeof(no[0]); i++)
            CHECK(query(no[i], &info, &n) == 9 && n == 0);
        CHECK(command(sms, 1, 0, NULL, 0, &info, &n) == 9 && n == 0);
        CHECK(command(basic, 2, 1, NULL, 0, &info, &n) == 9 && command(basic, 6, 1, in, 32, &info, &n) == 9 &&
              command(basic, 16, 1, NULL, 0, &info, &n) == 9);
    }

    /* DEVICE_SERVICE_SUBSCRIBE_LIST: only the signal and the radio are wanted, then everything again */
    memset(in, 0, 64);
    p32(in, 1);
    p32(in + 4, 12);
    p32(in + 8, 28);
    memcpy(in + 12, basic, 16);
    p32(in + 28, 2);
    p32(in + 32, 11);
    p32(in + 36, 3);
    CHECK(command(basic, 19, 1, in, 40, &info, &n) == 0 && n == 40 && memcmp(info, in, 40) == 0 &&
          m.events == (1u << 11 | 1u << 3));
    cell.reg = MDM_REG_SEARCHING;
    cell.rssi = 3;
    CHECK(notified(&info, &n) == 0); /* (the threshold is still "never") */
    p32(in + 100, 0);
    p32(in + 104, 0);
    p32(in + 108, 0);
    CHECK(command(basic, 11, 1, in + 100, 12, &info, &n) == 0);
    cell.rssi = 9;
    CHECK(notified(&info, &n) == 11 && notified(&info, &n) == 0);
    p32(in + 28, 0);
    p32(in + 8, 20); /* no commands listed: all of the service */
    CHECK(command(basic, 19, 1, in, 32, &info, &n) == 0 &&
          m.events == (1u << 2 | 1u << 3 | 1u << 9 | 1u << 10 | 1u << 11 | 1u << 12 | 1u << 15));
    cell.reg = MDM_REG_HOME;
    CHECK(notified(&info, &n) == 9);
    p32(in, 2);
    CHECK(command(basic, 19, 1, in, 32, &info, &n) == 21);
    p32(in, 1);
    p32(in + 8, 4000);
    CHECK(command(basic, 19, 1, in, 32, &info, &n) == 21);
    CHECK(command(basic, 19, 0, NULL, 0, &info, &n) == 9);

    /* a command in two fragments, then three; an answer is given only for the last */
    {
        uint8_t whole[400], f[400];
        uint32_t total = connect_info(in, 0, 0, "", "", "", 0, 0), before = m.disconnects, w;
        w = command_bytes(basic, 12, 1, in, total);
        memcpy(whole, msg, w);
        memcpy(f, whole, 70);
        p32(f + 4, 70);
        p32(f + 12, 2);
        CHECK(mdm_mbim_in(&m, f, 70, out, sizeof(out)) == 0);
        memcpy(f, whole, 20);
        memcpy(f + 20, whole + 70, w - 70);
        p32(f + 4, 20 + w - 70);
        p32(f + 12, 2);
        p32(f + 16, 1);
        k = mdm_mbim_in(&m, f, 20 + w - 70, out, sizeof(out));
        CHECK(k == 48 + 36 && g32(out) == 0x80000003u && g32(out + 8) == tid && g32(out + 40) == 0 &&
              m.disconnects == before + 1);
        /* the second fragment again, alone: out of sequence */
        k = mdm_mbim_in(&m, f, 20 + w - 70, out, sizeof(out));
        CHECK(k == 16 && g32(out) == 0x80000004u && g32(out + 12) == 2);
        w = command_bytes(basic, 3, 0, NULL, 0);
        memcpy(whole, msg, w);
        memcpy(f, whole, 30);
        p32(f + 4, 30);
        p32(f + 12, 3);
        CHECK(mdm_mbim_in(&m, f, 30, out, sizeof(out)) == 0);
        memcpy(f, whole, 20);
        memcpy(f + 20, whole + 30, 10);
        p32(f + 4, 30);
        p32(f + 12, 3);
        p32(f + 16, 1);
        CHECK(mdm_mbim_in(&m, f, 30, out, sizeof(out)) == 0);
        memcpy(f + 20, whole + 40, 8);
        p32(f + 4, 28);
        p32(f + 16, 2);
        k = mdm_mbim_in(&m, f, 28, out, sizeof(out));
        CHECK(k == 56 && g32(out + 36) == 3 && g32(out + 40) == 0);
        /* a fragment of another command in between: refused, and the first is forgotten */
        memcpy(f, whole, 30);
        p32(f + 4, 30);
        p32(f + 12, 2);
        p32(f + 16, 0);
        CHECK(mdm_mbim_in(&m, f, 30, out, sizeof(out)) == 0);
        p32(f + 8, tid + 50);
        p32(f + 16, 1);
        k = mdm_mbim_in(&m, f, 30, out, sizeof(out));
        CHECK(k == 16 && g32(out) == 0x80000004u && g32(out + 8) == tid + 50 && g32(out + 12) == 2);
        /* more than fits */
        memset(msg, 0, sizeof(msg));
        p32(msg, 3);
        p32(msg + 4, 4096);
        p32(msg + 8, ++tid);
        p32(msg + 12, 2);
        p32(msg + 16, 0);
        CHECK(mdm_mbim_in(&m, msg, 4096, out, sizeof(out)) == 0);
        p32(msg + 16, 1);
        k = mdm_mbim_in(&m, msg, 4096, out, sizeof(out));
        CHECK(k == 16 && g32(out) == 0x80000004u && g32(out + 12) == 8);
    }
    /* cut messages: a header that says more than came, a command shorter than its fields, a buffer longer than the
     * message */
    p32(msg, 3);
    p32(msg + 4, 100);
    p32(msg + 8, 1);
    CHECK(mdm_mbim_in(&m, msg, 50, out, sizeof(out)) == 16 && g32(out) == 0x80000004u && g32(out + 12) == 3);
    CHECK(mdm_mbim_in(&m, msg, 8, out, sizeof(out)) == 0);
    p32(msg + 4, 40);
    p32(msg + 12, 1);
    p32(msg + 16, 0);
    CHECK(mdm_mbim_in(&m, msg, 40, out, sizeof(out)) == 16 && g32(out + 12) == 3);
    k = command_bytes(basic, 3, 1, in, 4);
    p32(msg + 44, 400);
    CHECK(mdm_mbim_in(&m, msg, k, out, sizeof(out)) == 16 && g32(out + 12) == 3);
    p32(msg, 9);
    p32(msg + 4, 12);
    CHECK(mdm_mbim_in(&m, msg, 12, out, sizeof(out)) == 16 &&
          g32(out + 12) == 6); /* (a kind of message there is not) */
    p32(msg, 4);
    p32(msg + 4, 16);
    CHECK(mdm_mbim_in(&m, msg, 16, out, sizeof(out)) ==
          0); /* (Windows reports an error of its own: nothing to answer) */
    /* an answer that does not fit: none */
    CHECK(mdm_mbim_in(&m, msg, command_bytes(basic, 1, 0, NULL, 0), out, 40) == 0);
    k = mdm_mbim_in(&m, msg, command_bytes(basic, 1, 0, NULL, 0), out, 60);
    CHECK(k == 48 && g32(out + 40) == 2 && g32(out + 44) == 0);

    /* CLOSE with a session up: it ends; after it nothing is notified, and OPEN starts anew */
    k = connect_info(in, 0, 1, "", "", "", 0, 0);
    CHECK(command(basic, 12, 1, in, k, &info, &n) == 0 && cell.activation == MDM_ACT_ACTIVATED);
    disconnect_calls = 0;
    p32(msg, 2);
    p32(msg + 4, 12);
    p32(msg + 8, 77);
    CHECK(mdm_mbim_in(&m, msg, 12, out, sizeof(out)) == 16 && g32(out) == 0x80000002u && g32(out + 12) == 0 &&
          disconnect_calls == 1 && !m.open);
    cell.reg = MDM_REG_SEARCHING;
    CHECK(mdm_mbim_notify(&m, out, sizeof(out)) == 0);
    p32(msg, 1);
    p32(msg + 4, 16);
    p32(msg + 8, 78);
    p32(msg + 12, 4096);
    CHECK(mdm_mbim_in(&m, msg, 16, out, sizeof(out)) == 16 && g32(out + 12) == 0 && m.open && m.events != 0 &&
          m.rssi_threshold == 0);
    CHECK(mdm_mbim_notify(&m, out, sizeof(out)) == 0);
    /* ---- the message service (made-up octets, no real message) ---- */
    {
        static struct mdm_sms store;
        static const uint8_t arrival[] = {0x00, 0x04, 0x05, 0x81, 0x21, 0x43, 0xf5, 0x00, 0x00, 0x62,
                                          0x21, 0x32, 0x10, 0x00, 0x00, 0x00, 0x02, 0xc8, 0x34};
        static const uint8_t submit[] = {0x00, 0x01, 0x00, 0x05, 0x81, 0x21, 0x43, 0xf5, 0x00, 0x00, 0x02, 0xc8, 0x34};
        uint8_t rq[64];
        const uint8_t *i2;
        uint32_t n2, at;
        m.sms = &store;
        cell.reg = MDM_REG_HOME;
        while (mdm_mbim_notify(&m, out, sizeof(out)) != 0) {
        } /* (the network's change, from the lines above) */
        /* the device says PDUs both ways, and the list of services has the message service with its five commands */
        CHECK(query(1, &i2, &n2) == 0 && g32(i2 + 20) == 3);
        CHECK(query(16, &i2, &n2) == 0 && g32(i2) == 2 && g32(i2 + 8) == 24 && g32(i2 + 16) == 24 + g32(i2 + 12));
        at = g32(i2 + 16);
        CHECK(memcmp(i2 + at, sms, 16) == 0 && g32(i2 + at + 24) == 5 && g32(i2 + at + 28) == 1 &&
              g32(i2 + at + 44) == 5 && n2 == at + g32(i2 + 20));
        /* the store: not there, then there, and Windows is told once */
        CHECK(command(sms, 1, 0, NULL, 0, &i2, &n2) == 0 && n2 == 24 && g32(i2) == 0 && g32(i2 + 4) == 0 &&
              g32(i2 + 8) == MDM_SMS_SLOTS && g32(i2 + 20) == 0);
        store.ready = true;
        k = mdm_mbim_notify(&m, out, sizeof(out));
        CHECK(k == 44 + 24 && g32(out) == 0x80000007u && memcmp(out + 20, sms, 16) == 0 && g32(out + 36) == 1 &&
              g32(out + 40) == 24 && g32(out + 44) == 1);
        CHECK(mdm_mbim_notify(&m, out, sizeof(out)) == 0);
        p32(rq, 0);
        CHECK(command(sms, 1, 1, rq, 4, &i2, &n2) == 0 && n2 == 24 && g32(i2) == 1);
        p32(rq, 1);
        CHECK(command(sms, 1, 1, rq, 4, &i2, &n2) == 104 && n2 == 0); /* (CDMA's format) */
        CHECK(command(sms, 5, 0, NULL, 0, &i2, &n2) == 0 && n2 == 8 && g32(i2) == 0 && g32(i2 + 4) == 0);
        /* an arrival: Windows is told its place once, reads it as new, then finds it read, deletes it */
        CHECK(mdm_sms_keep(&store, arrival, sizeof(arrival)) == 1 && store.in == 1);
        k = mdm_mbim_notify(&m, out, sizeof(out));
        CHECK(k == 44 + 8 && memcmp(out + 20, sms, 16) == 0 && g32(out + 36) == 5 && g32(out + 44) == 2 &&
              g32(out + 48) == 1);
        CHECK(mdm_mbim_notify(&m, out, sizeof(out)) == 0);
        p32(rq, 0);
        p32(rq + 4, 1);
        p32(rq + 8, 1);
        CHECK(command(sms, 2, 0, rq, 12, &i2, &n2) == 0 && g32(i2) == 0 && g32(i2 + 4) == 1);
        at = g32(i2 + 8);
        CHECK(at == 16 && g32(i2 + 12) == 16 + ((sizeof(arrival) + 3) & ~3u) && n2 == at + g32(i2 + 12));
        CHECK(g32(i2 + at) == 1 && g32(i2 + at + 4) == 0 && g32(i2 + at + 8) == 16 &&
              g32(i2 + at + 12) == sizeof(arrival));
        CHECK(memcmp(i2 + at + 16, arrival, sizeof(arrival)) == 0);
        p32(rq + 4, 2);
        CHECK(command(sms, 2, 0, rq, 12, &i2, &n2) == 0 && g32(i2 + 4) == 0 && n2 == 8);
        p32(rq + 4, 0);
        CHECK(command(sms, 2, 0, rq, 12, &i2, &n2) == 0 && g32(i2 + 4) == 1 && g32(i2 + g32(i2 + 8) + 4) == 1);
        p32(rq + 4, 1);
        p32(rq + 8, 5);
        CHECK(command(sms, 2, 0, rq, 12, &i2, &n2) == 30); /* (nothing at that place) */
        p32(rq + 8, 0);
        CHECK(command(sms, 2, 0, rq, 12, &i2, &n2) == 30);
        p32(rq, 1);
        p32(rq + 8, 1);
        CHECK(command(sms, 2, 0, rq, 12, &i2, &n2) == 104);
        CHECK(command(sms, 2, 0, rq, 8, &i2, &n2) == 21);
        p32(rq, 1);
        p32(rq + 4, 1);
        CHECK(command(sms, 4, 1, rq, 8, &i2, &n2) == 0 && n2 == 0 && store.slot[0].status == MDM_SMS_FREE &&
              store.slot[0].length == 0 && store.slot[0].pdu[1] == 0);
        CHECK(command(sms, 4, 1, rq, 8, &i2, &n2) == 30);
        /* the store full: the next one is not kept, the status says full and new; all are read in one answer, all
         * deleted */
        for (uint32_t i = 0; i < MDM_SMS_SLOTS; i++)
            CHECK(mdm_sms_keep(&store, arrival, sizeof(arrival)) == i + 1);
        CHECK(mdm_sms_keep(&store, arrival, sizeof(arrival)) == 0 && store.no_room == 1);
        CHECK(mdm_sms_keep(&store, arrival, MDM_SMS_PDU + 1) == 0 && mdm_sms_keep(&store, arrival, 0) == 0);
        CHECK(command(sms, 5, 0, NULL, 0, &i2, &n2) == 0 && g32(i2) == 3 && g32(i2 + 4) == MDM_SMS_SLOTS);
        p32(rq, 0);
        p32(rq + 4, 0);
        p32(rq + 8, 0);
        CHECK(command(sms, 2, 0, rq, 12, &i2, &n2) == 0 && g32(i2 + 4) == MDM_SMS_SLOTS &&
              n2 == 8 + MDM_SMS_SLOTS * (8 + 16 + 20));
        CHECK(g32(i2 + g32(i2 + 8 + 8 * 15)) == 16 && store.arrived == 0);
        CHECK(mdm_mbim_notify(&m, out, sizeof(out)) == 0); /* (read before it was told: nothing left to tell) */
        /* all places taken by messages Windows has read: a new one takes the place of the one that came first, then
         * the next */
        CHECK(store.slot[0].status == MDM_SMS_READ && mdm_sms_keep(&store, arrival, sizeof(arrival)) == 1 &&
              store.slot[0].status == MDM_SMS_NEW);
        CHECK(mdm_sms_keep(&store, arrival, sizeof(arrival)) == 2 && store.arrived == 2 && store.no_room == 1 &&
              store.in == 1 + MDM_SMS_SLOTS + 2);
        p32(rq, 0);
        p32(rq + 4, 0);
        CHECK(command(sms, 4, 1, rq, 8, &i2, &n2) == 0);
        for (uint32_t i = 0; i < MDM_SMS_SLOTS; i++)
            CHECK(store.slot[i].status == MDM_SMS_FREE && store.slot[i].pdu[3] == 0);
        /* a message from Windows reaches the modem's side as given, and its reference comes back */
        p32(rq, 0);
        p32(rq + 4, 8);
        p32(rq + 8, sizeof(submit));
        memcpy(rq + 12, submit, sizeof(submit));
        CHECK(command(sms, 3, 1, rq, 12 + sizeof(submit), &i2, &n2) == 0 && n2 == 4 && g32(i2) == 77 &&
              send_calls == 1);
        CHECK(sent_n == sizeof(submit) && memcmp(sent, submit, sizeof(submit)) == 0);
        send_result = ETIMEDOUT;
        CHECK(command(sms, 3, 1, rq, 12 + sizeof(submit), &i2, &n2) == 101 && n2 == 0);
        send_result = EIO;
        CHECK(command(sms, 3, 1, rq, 12 + sizeof(submit), &i2, &n2) == 2);
        send_result = 0;
        /* not sent: a length past the buffer, none, CDMA's format, no network, no store, a query */
        p32(rq + 8, sizeof(submit) + 1);
        CHECK(command(sms, 3, 1, rq, 12 + sizeof(submit), &i2, &n2) == 21);
        p32(rq + 8, 0);
        CHECK(command(sms, 3, 1, rq, 12 + sizeof(submit), &i2, &n2) == 21);
        p32(rq + 8, sizeof(submit));
        p32(rq + 4, 60);
        CHECK(command(sms, 3, 1, rq, 12 + sizeof(submit), &i2, &n2) == 21);
        p32(rq + 4, 8);
        p32(rq, 1);
        CHECK(command(sms, 3, 1, rq, 12 + sizeof(submit), &i2, &n2) == 104);
        p32(rq, 0);
        cell.reg = MDM_REG_SEARCHING;
        CHECK(command(sms, 3, 1, rq, 12 + sizeof(submit), &i2, &n2) == 7);
        /* with IMS on Wi-Fi a message needs no cellular network */
        cell.sms_ims = true;
        {
            uint32_t before = send_calls;
            CHECK(command(sms, 3, 1, rq, 12 + sizeof(submit), &i2, &n2) == 0 && send_calls == before + 1);
            send_calls = before;
        }
        cell.sms_ims = false;
        /* which of Windows' messages need nothing of the modem */
        CHECK(mdm_mbim_plain(&m, msg, command_bytes(basic, 11, 0, NULL, 0)) &&
              mdm_mbim_plain(&m, msg, command_bytes(sms, 1, 0, NULL, 0)));
        CHECK(!mdm_mbim_plain(&m, msg, command_bytes(basic, 3, 1, rq, 4)) && !mdm_mbim_plain(&m, msg, 40));
        {
            uint32_t len = command_bytes(basic, 11, 0, NULL, 0);
            p32(msg + 12, 2);
            CHECK(!mdm_mbim_plain(&m, msg, len));
            p32(msg + 12, 1);
            m.open = false;
            CHECK(!mdm_mbim_plain(&m, msg, len));
            m.open = true;
            m.have = 48;
            CHECK(!mdm_mbim_plain(&m, msg, len));
            m.have = 0;
        }
        cell.reg = MDM_REG_HOME;
        store.ready = false;
        CHECK(command(sms, 3, 1, rq, 12 + sizeof(submit), &i2, &n2) == 14);
        store.ready = true;
        CHECK(command(sms, 3, 0, rq, 12 + sizeof(submit), &i2, &n2) == 9 && send_calls == 3);
        CHECK(command(sms, 6, 0, NULL, 0, &i2, &n2) == 9);
        /* Windows' list of wanted notifications: without the message service an arrival is not told (it stays to be
           read); with it, it is */
        CHECK(mdm_mbim_notify(&m, out, sizeof(out)) == 0); /* (what changed above is back as Windows was told) */
        p32(rq, 1);
        p32(rq + 4, 12);
        p32(rq + 8, 20);
        memcpy(rq + 12, basic, 16);
        p32(rq + 28, 0);
        CHECK(command(basic, 19, 1, rq, 32, &i2, &n2) == 0 && m.sms_events == 0);
        CHECK(mdm_sms_keep(&store, arrival, sizeof(arrival)) == 1);
        CHECK(mdm_mbim_notify(&m, out, sizeof(out)) == 0 && store.slot[0].status == MDM_SMS_NEW);
        p32(rq, 2);
        p32(rq + 4, 20);
        p32(rq + 8, 20);
        p32(rq + 12, 40);
        p32(rq + 16, 24);
        memcpy(rq + 20, basic, 16);
        p32(rq + 36, 0);
        memcpy(rq + 40, sms, 16);
        p32(rq + 56, 1);
        p32(rq + 60, 5);
        CHECK(command(basic, 19, 1, rq, 64, &i2, &n2) == 0 && m.sms_events == 1u << 5);
        CHECK(mdm_sms_keep(&store, arrival, sizeof(arrival)) == 2);
        k = mdm_mbim_notify(&m, out, sizeof(out));
        CHECK(k == 44 + 8 && g32(out + 36) == 5 && g32(out + 44) == 2 && g32(out + 48) == 2);
    }
    extensions();
    printf("PASS test_mbim (%u commands, %u notifications, %u refused as not offered, %u errors)\n", m.commands,
           m.indications, m.unsupported, m.errors);
    return 0;
}
