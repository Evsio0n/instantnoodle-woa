/* SPDX-License-Identifier: MIT */
/* The cellular side of core/run.c against a made-up modem that answers
 * QMI over QRTR as the SDX55 does: Windows' MBIM messages go in, QMI requests come out, and what Windows is told is
 * checked: OPEN, the radio turned on (refused once with "not ready"), the card made the subscription and read, the
 * network found, a session with the access point Windows names, packets both ways, the session ended by the network,
 * the radio off, a card that wants its PIN, the card taken out, a modem that stops answering.
 * Every identifier here is made up. The test also checks that none of them reaches the log or the result. */
#include <arpa/inet.h>
#include "host.h"
#include "core/qrtr.h"
#include "core/diag.h"
#include "core/dcm.h"
#include "core/sim.h"
#include "core/data.h"
#include "core/cell.h"
#include "core/mbim.h"
#include "core/sat.h"
#include "core/run.h"
#include "core/run.c"

#define ID_DEVICE "004400112233445"
#define ID_CARD   "8901234567890123456"
#define ID_SUB    "001012345678901"
#define NAME_NET  "Test Net"
#define APN_WIN   "internet.test"
#define APN_MODEM "default.test"
#define ID_CALLER "5550100123"
#define APN_IMS   "imsapn.test"
#define ADDR_IMS  "10.99.88.77"
#define IMS_PORT  0x60u /* the modem's IMS, the client of our IMS data service */

#define REV_PORT(port) ((port) >= MDM_QRTR_REV && (port) < MDM_QRTR_REV + MDM_REV_PORTS)

/* ---- the modem ---- */
static const uint8_t ims_address6[17] = {0x20, 0x01, 0x0d, 0xb8, 0,    7,    0,    0, 0,
                                         0,    0,    0x0a, 0,    0x80, 0x09, 0x9f, 64}; /* (documentation prefix) */

static struct {
    uint32_t mode;
    int not_ready;      /* online requests still answered 52 */
    int card;           /* 0 none, 1 present */
    uint32_t app_state; /* of its USIM */
    bool bound;
    int searches; /* serving-system answers that still say "searching" */
    bool refused; /* the system information carries a refusal */
    /* what the modem was told of Wi-Fi, and of reverse links */
    uint32_t wifi_ups, wifi_gones, wifi_refuse, wifi_n, rev_binds, rev_told;
    uint32_t rev_families, rev_dones, rev_done_result, rev_done_txn, rev_done_from, rev_done_refuse;
    uint32_t sys_told, wifi_switch, wifi_quality, wifi_able;
    uint32_t questions; /* the quality questions wanted; the first answers, each profile << 1 | status */
    uint8_t quality[4];
    uint32_t assist, wishes, carry; /* as last told (1 on) */
    uint32_t tried;
    uint32_t diag_requests, diag_masks_on, diag_masks_off; /* what came on the diagnostic channel */
    bool wlan_seen; /* its data systems list WLAN first, and for one of two access point names */
    uint8_t wifi_tlvs[96];
    bool roaming_said, session, silent;
    bool home_refused; /* NAS 0x25 answers error 16, as for a card the network refuses */
    bool told_ussd;
    char ussd[184];
    uint32_t ussd_refuse;
    uint32_t loc_interval, loc_refuse;
    char heat_asked[32];
    bool card2; /* a card in the second slot too; which slot's card is the subscription; 5G */
    uint32_t bound_slot, releases, radio, offered, kept;
    /* the second subscription: whether the modem takes one and has it, its registration, its call, what was bound (a
       bit a service), what came by its client */
    bool dual, second;
    bool one_device;
    uint32_t device_of, voice2, voice1; /* IMSA's radio of calls: 0 Wi-Fi, 1 cellular */
    uint32_t binds1, no_first; /* the first client bound to its card (calls 1, messages 2), or the modem refuses it */
    uint32_t dds;              /* which subscription carries data: 0, 1 the first, 2 the second */
    uint32_t reg2, call2, binds2, dials2, sms2, starts2, stops2, ends2, answers2, acks2, ims2, codes2, settings2;
    int32_t nr;
    bool sms_waits; /* a message's answer comes only once the network's packet reached the modem */
    uint8_t sms_answer[64];
    uint32_t sms_answer_n;
    uint32_t second_state;        /* another call (id 6): 6 held, 7 waiting, 3 talking */
    uint32_t managed;             /* the last 0x31's value */
    uint32_t call_state;          /* 0 no call; 1 dialling, 2 incoming, 3 talking, 5 alerting */
    uint32_t call_out, call_kind; /* the call was dialled from here; its kind, 0: voice over IP (2) */
    char dialled[24];             /* what a dial carried */
    uint32_t dial_refuse;         /* the error a dial is answered with, 0 none */
    uint8_t key;                  /* the last key a call was given */
    bool key_on;
    bool told_arrivals, told_calls;
    uint8_t ack[8], sms_sent[200], sms_stored[64];
    bool sms_on_ims; /* the message service is on Wi-Fi */
    uint32_t ack_n, sms_sent_n, sms_stored_n, sms_refuse;
    uint32_t sms_claims;                /* octets a stored message says it has and does not */
    uint32_t from;                      /* the port the request being answered left from */
    bool ims_bound, ims_up, ims_refuse; /* IMSA told the subscription; the "ims" network started; its start refused */
    bool ims_six;                       /* the "ims" network's address is an IPv6 one */
    uint32_t ims_bound1, ims_starts, ims_stops, dcm_announced, dcm_count;
    uint8_t dcm_got[16][128]; /* what our IMS data service sent to the modem's IMS */
    uint32_t dcm_n[16];
    uint32_t handle, starts, stops, provisions, files, unknown;
    uint8_t start_tlvs[320];
    uint32_t start_n;
    uint32_t up_frames, up_bytes;
    uint8_t up_last[1600];
    uint32_t up_last_n;
    uint32_t asked[0x40][0x100]; /* [service & 0x3f][message & 0xff] */
} modem;

static uint8_t tl[1024];
static uint32_t tn;
static bool w2_wanted; /* Windows has the second interface: both cards are read */

static void t_add(uint8_t type, const void *v, uint32_t n)
{
    tl[tn] = type;
    tl[tn + 1] = (uint8_t)n;
    tl[tn + 2] = (uint8_t)(n >> 8);
    memcpy(tl + tn + 3, v, n);
    tn += 3 + n;
}

static void t_u8(uint8_t type, uint8_t v) { t_add(type, &v, 1); }

static void t_u32(uint8_t type, uint32_t v) { t_add(type, &v, 4); }

static const uint8_t *t_get(const uint8_t *tlvs, uint32_t n, uint8_t type, uint32_t *size)
{
    for (uint32_t at = 0; at + 3 <= n; at += 3 + (uint32_t)(tlvs[at + 1] | tlvs[at + 2] << 8))
        if (tlvs[at] == type) {
            *size = (uint32_t)(tlvs[at + 1] | tlvs[at + 2] << 8);
            return tlvs + at + 3;
        }
    return NULL;
}

static void card_status(void)
{
    uint8_t v[128];
    uint32_t n;
    memset(v, 0xff, 8);
    if (modem.second)
        v[4] = 0, v[5] = 1;
    v[0] = modem.bound ? 0 : 0xff;
    v[1] = modem.bound ? (uint8_t)modem.bound_slot : 0xff;
    v[8] = 2;
    n = 9;
    if (modem.card) {
        uint8_t s[6] = {1, 0, 3, 10, 0, 1}, a[7] = {2, (uint8_t)modem.app_state, 2, 0, 0, 0, 16},
                z[7] = {0, 2, 3, 10, 0, 3, 10};
        memcpy(v + n, s, 6);
        n += 6;
        memcpy(v + n, a, 7);
        n += 7;
        memset(v + n, 0xa1, 16);
        n += 16;
        memcpy(v + n, z, 7);
        n += 7;
    } else {
        uint8_t s[6] = {0, 0, 3, 10, 0, 0};
        memcpy(v + n, s, 6);
        n += 6;
    }
    if (modem.card2) {
        uint8_t s[6] = {1, 0, 3, 10, 0, 1},
                a[7] = {2, (uint8_t)(modem.second || (modem.bound && modem.bound_slot == 1) ? 7 : 1), 2, 0, 0, 0, 12},
                z[7] = {0, 2, 3, 10, 0, 3, 10};
        memcpy(v + n, s, 6);
        n += 6;
        memcpy(v + n, a, 7);
        n += 7;
        memset(v + n, 0xb2, 12);
        n += 12;
        memcpy(v + n, z, 7);
        n += 7;
    } else {
        uint8_t s[6] = {0, 0, 3, 10, 0, 0};
        memcpy(v + n, s, 6);
        n += 6;
    }
    t_add(0x10, v, n);
}

/* what comes by the second card's clients: nothing before the client was told whose it is */
static uint16_t answer2(uint32_t service, uint16_t message, const uint8_t *q, uint32_t qn)
{
    uint32_t n = 0;
    const uint8_t *v;
    CHECK(modem.second);
    switch (service << 16 | message) {
    case 3u << 16 | 0x45:
        CHECK(qn == 4 && q[0] == 1 && q[3] == 1);
        modem.binds2 |= 1;
        return 0;
    case 1u << 16 | 0xaf:
        CHECK(qn == 7 && q[0] == 1 && q[3] == 2);
        modem.binds2 |= modem.from == MDM_QRTR_IMS2 ? 32 : 2;
        return 0;
    case 9u << 16 | 0x44:
        CHECK(qn == 4 && q[0] == 1 && q[3] == 1);
        modem.binds2 |= 4;
        return 0;
    case 5u << 16 | 0x4c:
        CHECK(qn == 4 && q[0] == 1 && q[3] == 1);
        modem.binds2 |= 8;
        return 0;
    case 0x21u << 16 | 0x33:
        CHECK(qn == 7 && q[0] == 0x10 && q[3] == 1);
        modem.binds2 |= 16;
        return 0;
    /* the IMS settings of the second card, read only: voice over Wi-Fi is off there */
    case 0x12u << 16 | 0x98:
        CHECK(qn == 7 && q[0] == 1 && q[3] == 1);
        modem.settings2 = 1;
        return 0;
    case 0x12u << 16 | 0x90:
        CHECK(qn == 0 && modem.settings2 == 1);
        modem.settings2 = 2;
        t_u8(0x15, 0);
        return 0;
    }
    /* the device's numbers: bound to a subscription, 1 the first, 2 the second; both numbers unless one_device */
    if (service == 2 && message == 0x54) {
        CHECK(qn == 7 && q[0] == 1 && (q[3] == 1 || q[3] == 2) && modem.from == MDM_QRTR_SECOND);
        modem.device_of = q[3];
        return 0;
    }
    if (service == 2 && message == 0x25) {
        t_add(0x11, modem.device_of == 2 && !modem.one_device ? "490154203237526" : ID_DEVICE, 15);
        return 0;
    }
    CHECK(modem.binds2 & (modem.from == MDM_QRTR_IMS2 ? 32
                          : service == 3              ? 1
                          : service == 1              ? 2
                          : service == 9              ? 4
                          : service == 5              ? 8
                          : service == 0x21           ? 16
                                                      : 0));
    switch (service << 16 | message) {
    case 3u << 16 | 0x24: {
        /* (as the phone: this one speaks of the first subscription whoever asks; never to be asked here) */
        CHECK(false);
        return 0;
    }
    case 3u << 16 | 0x20:
        CHECK(false);
        return 0;
    case 3u << 16 | 0x25: {
        uint8_t h[5 + 4] = {2, 0, 2, 0, 4, 'T', 'w', 'o', '2'};
        t_add(0x01, h, 9);
        return 0;
    }
    case 3u << 16 | 0x4d: {
        uint8_t sys[29] = {1,    3, 1, 3, 1, 0,   1,   0,   1,   0x34, 0x12, 1, 0x78, 0x56, 0x34,
                           0x12, 0, 0, 0, 1, '0', '0', '2', '0', '2',  0xff, 1, 0x21, 0x43},
                st[3] = {(uint8_t)(modem.reg2 == 1 ? 2 : 0), 2, 1};
        t_add(modem.radio == 12 ? 0x4a : 0x14, st, 3);
        t_add(modem.radio == 12 ? 0x4b : 0x19, sys, sizeof(sys));
        t_u8(0x4e, (uint8_t)modem.offered);
        t_u8(0x4f, (uint8_t)modem.kept);
        return 0;
    }
    case 3u << 16 | 0x4f: {
        uint8_t lte[6] = {(uint8_t)-80, 0xf4, 0xa0, 0xff, 0x64, 0},
                nr[4] = {(uint8_t)modem.nr, (uint8_t)(modem.nr >> 8), 0x7d, 0};
        t_add(0x14, lte, 6);
        if (modem.nr)
            t_add(0x17, nr, 4);
        return 0;
    }
    case 1u << 16 | 0x23: {
        uint8_t rates[16] = {0};
        t_add(0x01, rates, 16);
        return 0;
    }
    case 1u << 16 | 0xa2:
        v = t_get(q, qn, 0x11, &n);
        CHECK(v && n == 1 && v[0] == (modem.from == MDM_QRTR_IMS2 ? 4 : 1));
        return 0;
    case 1u << 16 | 0x4d:
        return 0;
    case 1u << 16 | 0x20:
        CHECK(modem.from == MDM_QRTR_IMS2 || modem.dds == 2);
        modem.starts2++;
        if (modem.from == MDM_QRTR_IMS2)
            modem.ims2++;
        t_u32(0x01, 0x88000002u);
        return 0;
    case 1u << 16 | 0x21:
        modem.stops2++;
        return 0;
    case 1u << 16 | 0x22:
        t_u8(0x01, 2);
        return 0;
    case 1u << 16 | 0x2d:
        t_u32(0x1e, 10u << 24 | 7);
        t_u32(0x20, 10u << 24 | 1);
        t_u32(0x21, 0xffffff00u);
        t_u32(0x15, 10u << 24 | 2);
        t_u32(0x29, 1400);
        return 0;
    case 1u << 16 | 0x2c:
        t_add(0x14, "two", 3);
        return 0;
    case 9u << 16 | 0x03:
    case 5u << 16 | 0x01:
        return 0;
    case 9u << 16 | 0x2f: {
        uint8_t c[8] = {1, 9, (uint8_t)modem.call2, 2, 2, 4, 0, 0};
        if (modem.call2)
            t_add(0x10, c, 8);
        return 0;
    }
    case 9u << 16 | 0x22:
        v = t_get(q, qn, 1, &n);
        CHECK(v && v[0] == 9 && modem.call2 == 2);
        modem.call2 = 3;
        modem.answers2++;
        return 0;
    case 9u << 16 | 0x21:
        v = t_get(q, qn, 1, &n);
        CHECK(v && v[0] == 9);
        modem.call2 = 0;
        modem.ends2++;
        return 0;
    case 9u << 16 | 0x20:
        modem.dials2++;
        modem.call2 = 1;
        return 0;
    case 9u << 16 | 0x43:
        modem.codes2++;
        return 0;
    case 5u << 16 | 0x37:
        modem.acks2++;
        return 0;
    case 5u << 16 | 0x20: {
        static const uint8_t id[2] = {0x2b, 0};
        CHECK(!t_get(q, qn, 0x13, &n));
        modem.sms2++;
        t_add(0x01, id, 2);
        return 0;
    }
    case 0x21u << 16 | 0x20:
        t_u32(0x12, 2);
        return 0;
    case 0x21u << 16 | 0x21:
        t_u32(0x11, 2);
        t_u32(0x14, modem.voice2);
        return 0;
    }
    modem.unknown++;
    return 94;
}

/* the answer to one QMI request: its error (0 success); TLVs added to tl */
static uint16_t answer(uint32_t service, uint16_t message, const uint8_t *q, uint32_t qn)
{
    uint32_t n = 0, k2 = 0;
    const uint8_t *v, *mode2;
    if (modem.from == MDM_QRTR_SECOND || modem.from == MDM_QRTR_IMS2)
        return answer2(service, message, q, qn);
    modem.asked[service & 0x3f][message & 0xff]++;
    switch (service << 16 | message) {
    case 2u << 16 | 0x2d:
        t_u8(1, (uint8_t)modem.mode);
        return 0;
    case 2u << 16 | 0x20: {
        static const uint8_t room[2] = {2, 2};
        CHECK(qn == 0);
        t_add(0x14, room, 2);
        return 0;
    }
    case 3u << 16 | 0x49: {
        static const uint8_t mode[2] = {0x5c, 0};
        CHECK(qn == 0);
        t_add(0x10, mode, 2);
        t_add(0x11, mode, 2);
        return 0;
    }
    case 3u << 16 | 0x03:
        CHECK(qn == 8 && q[0] == 0x14 && q[4] == 0x15);
        return 0;
    case 2u << 16 | 0x2e:
        v = t_get(q, qn, 1, &n);
        CHECK(v && n == 1 && (v[0] == 0 || v[0] == 1));
        if (v[0] == 0 && modem.not_ready > 0) {
            modem.not_ready--;
            return 52;
        }
        modem.mode = v[0];
        if (v[0] == 1)
            modem.session = false;
        return 0;
    case 2u << 16 | 0x25:
        t_add(0x10, "0", 1);
        t_add(0x11, ID_DEVICE, 15);
        return 0;
    case 11u << 16 | 0x2f:
        card_status();
        return 0;
    case 11u << 16 | 0x38:
        v = t_get(q, qn, 1, &n);
        CHECK(modem.mode == 0 && v && n == 2 && (v[0] == 0 || v[0] == 2));
        if (v[0] == 2) { /* the second subscription: only the second slot's card, only while the first stands */
            if (!v[1]) {
                CHECK(modem.second && qn == 5);
                modem.second = false;
                return 0;
            }
            CHECK(modem.bound && modem.bound_slot == 0 && modem.card2 && !modem.second);
            v = t_get(q, qn, 0x10, &n);
            CHECK(v && v[0] == 2 && v[1] == 12 && v[2] == 0xb2 && n == 14);
            if (!modem.dual)
                return 3;
            modem.second = true;
            return 0;
        }
        if (!v[1]) { /* (given back: only what is there, and without naming an application) */
            CHECK(modem.bound && qn == 5);
            modem.releases++;
            modem.bound = false;
            modem.app_state = 1;
            return 0;
        }
        CHECK(!modem.bound);
        modem.provisions++;
        v = t_get(q, qn, 0x10, &n);
        CHECK(v &&
              (v[0] == 1 ? modem.card && v[1] == 16 && v[2] == 0xa1
                         : v[0] == 2 && modem.card2 && v[1] == 12 && v[2] == 0xb2) &&
              n == 2u + v[1]);
        modem.bound = true;
        modem.bound_slot = v[0] - 1;
        modem.app_state = v[0] == 1 ? 7 : 1;
        return 0;
    case 11u << 16 | 0x20: {
        static const uint8_t iccid[10] = {0x98, 0x10, 0x32, 0x54, 0x76, 0x98, 0x10, 0x32, 0x54, 0xf6};
        static const uint8_t imsi[9] = {0x08, 0x09, 0x10, 0x10, 0x32, 0x54, 0x76, 0x98, 0x10};
        static const uint8_t ok[2] = {0x90, 0x00};
        uint8_t data[20];
        uint32_t sn = 0, rn = 0;
        const uint8_t *s = t_get(q, qn, 1, &sn), *range = t_get(q, qn, 3, &rn);
        modem.files++;
        v = t_get(q, qn, 2, &n);
        CHECK(v && s && range && sn == 2 && s[1] == 0 && rn == 4 && !range[0] && !range[1] && !range[2] && !range[3]);
        if (!modem.card)
            return 1;
        if (n == 5 && v[0] == 0xe2 && v[1] == 0x2f && v[2] == 2 && v[3] == 0x00 && v[4] == 0x3f &&
            (s[0] == 6 || (s[0] == 7 && modem.card2))) {
            data[0] = 10;
            data[1] = 0;
            memcpy(data + 2, iccid, 10);
            if (s[0] == 7) /* (each card has its own numbers) */
                data[10] = 0x55;
            t_add(0x10, ok, 2);
            t_add(0x11, data, 12);
            return 0;
        }
        if (n == 7 && v[0] == 0x07 && v[1] == 0x6f && v[2] == 4 && v[3] == 0x00 && v[4] == 0x3f && v[5] == 0xff &&
            v[6] == 0x7f && (s[0] == 0 || s[0] == 2)) {
            CHECK(modem.bound && (modem.bound_slot == 1 || modem.app_state == 7) &&
                  (w2_wanted ? s[0] == 0 || modem.second : s[0] == (modem.second && cell.slot == 2 ? 2 : 0)));
            data[0] = 9;
            data[1] = 0;
            memcpy(data + 2, imsi, 9);
            if (s[0] == 2)
                data[9] = 0x55;
            t_add(0x10, ok, 2);
            t_add(0x11, data, 11);
            return 0;
        }
        /* how long the network's code is, the operator's name: only when the modem does not tell the home network */
        if (n == 7 && (v[0] == 0xad || v[0] == 0x46) && v[1] == 0x6f && v[2] == 4 && v[3] == 0x00 && v[4] == 0x3f &&
            v[5] == 0xff && v[6] == 0x7f && s[0] == 0) {
            static const uint8_t ad[4] = {0, 0, 0, 2}, spn[17] = {1,   'C', 'a', 'r', 'd', ' ', 'N', 'e', 't',
                                                                  255, 255, 255, 255, 255, 255, 255, 255};
            CHECK(modem.home_refused);
            n = v[0] == 0xad ? 4 : 17;
            data[0] = (uint8_t)n;
            data[1] = 0;
            memcpy(data + 2, n == 4 ? ad : spn, n);
            t_add(0x10, ok, 2);
            t_add(0x11, data, 2 + n);
            return 0;
        }
        CHECK(!"a card file that must never be read");
        return 1;
    }
    case 3u << 16 | 0x24: {
        bool found = modem.mode == 0 && modem.card && modem.bound && modem.searches-- <= 0;
        uint8_t sys[6] = {
            (uint8_t)(found ? 1 : modem.mode == 0 ? 2 : 0), 0, (uint8_t)(found ? 1 : 2), 1, (uint8_t)(found ? 1 : 0),
            (uint8_t)(modem.radio ? modem.radio : 8)};
        uint8_t plmn[5 + 8] = {1, 0, 1, 0, 8}, mnc[5] = {1, 0, 1, 0, 0};
        t_add(1, sys, found ? 6 : 5);
        if (found) {
            memcpy(plmn + 5, NAME_NET, 8);
            if (modem.roaming_said)
                t_u8(0x10, 1);
            t_add(0x12, plmn, 13);
            t_add(0x27, mnc, 5);
        }
        return 0;
    }
    case 3u << 16 | 0x4f: {
        uint8_t lte[6] = {0xc0, 0xf4, 0xa0, 0xff, 0x64, 0},
                nr[4] = {(uint8_t)modem.nr, (uint8_t)(modem.nr >> 8), 0x7d, 0};
        CHECK(qn == 0);
        t_add(0x14, lte, 6);
        if (modem.nr)
            t_add(0x17, nr, 4);
        return 0;
    }
    case 3u << 16 | 0x20: {
        uint8_t s[2] = {(uint8_t)(int8_t)-73, 8};
        t_add(1, s, 2);
        return 0;
    }
    case 3u << 16 | 0x25: {
        uint8_t plmn[5 + 8] = {1, 0, 1, 0, 8}, kind[2] = {1, 0};
        CHECK(modem.bound);
        if (modem.home_refused)
            return 16;
        memcpy(plmn + 5, NAME_NET, 8);
        t_add(1, plmn, 13);
        t_add(0x12, kind, 2);
        return 0;
    }
    case 0x1au << 16 | 0x20:
        v = t_get(q, qn, 0x17, &n);
        CHECK(v && n == 8 && v[0] == 3);
        return v[4] == 4 ? 0 : 48;
    case 1u << 16 | 0xa2:
        v = t_get(q, qn, 0x11, &n);
        if (REV_PORT(modem.from)) { /* a reverse link: its mux, the reversed flag, the same endpoint */
            CHECK(v && n == 1 && v[0] == MDM_REV_MUX + (modem.from - MDM_QRTR_REV) / 2 &&
                  (v = t_get(q, qn, 0x12, &n)) && n == 1 && v[0] == 1);
            CHECK((v = t_get(q, qn, 0x10, &n)) && n == 8 && v[0] == 3);
            modem.rev_binds++;
            return 0;
        }
        CHECK(v && n == 1 && v[0] == (modem.from == MDM_QRTR_IMS ? 3 : 1) && !t_get(q, qn, 0x12, &n));
        return 0;
    case 1u << 16 | 0x8d:
        v = t_get(q, qn, 0x01, &n);
        CHECK(REV_PORT(modem.from) && v && n == 1 && qn == 4);
        modem.rev_told += v[0];
        return 0;
    case 1u << 16 | 0xaf: /* the first card's IMS network says whose it is */
        CHECK(modem.from == MDM_QRTR_IMS && qn == 7 && q[0] == 1 && q[3] == 1 && !(q[4] | q[5] | q[6]));
        modem.ims_bound1++;
        return 0;
    case 1u << 16 | 0x90: /* the answer to a reverse link's request: only from a reverse client */
        CHECK(REV_PORT(modem.from) && qn == 11 && q[0] == 0x01 && q[4] == 0x02);
        modem.rev_dones++;
        modem.rev_done_result = q[3];
        modem.rev_done_txn = get_le32(q + 7);
        modem.rev_done_from = modem.from;
        return (uint16_t)modem.rev_done_refuse;
    case 1u << 16 | 0x8f: /* the tunnel's keys: made up */
        CHECK(REV_PORT(modem.from) && qn == 0);
        t_u32(0x10, 0x11223344);
        t_add(0x1a, "KEYKEYKEYKEYKEY!", 16);
        return 0;
    case 0x2au << 16 | 0x20:
        CHECK(modem.from == MDM_QRTR_CLIENT && qn <= sizeof(modem.wifi_tlvs));
        memcpy(modem.wifi_tlvs, q, qn);
        modem.wifi_n = qn;
        if (modem.wifi_refuse)
            return (uint16_t)modem.wifi_refuse;
        modem.wifi_ups++;
        return 0;
    case 0x2au << 16 | 0x21:
        CHECK(qn == 0);
        modem.wifi_gones++;
        return 0;
    case 0x2au << 16 | 0x23:
        t_u32(0x10, 1);
        return 0;
    case 0x2au << 16 | 0x24: {
        static const uint8_t one[1 + 16] = {1, 0, 0, 0, 0, 5, 0, 0, 0}; /* one system: 3GPP, technology 5 */
        /* WLAN (2/5, options 0x40) before 3GPP LTE; two names: "apnone" on WLAN then LTE, "two" on LTE only */
        static const uint8_t two[1 + 32] = {2, 2, 0, 0, 0, 5, 0, 0, 0, 0x40, 0, 0, 0,
                                            0, 0, 0, 0, 0, 0, 0, 0, 3, 0,    0, 0};
        static const uint8_t names[] = {2,   6,   'a', 'p', 'n', 'o', 'n', 'e', 2, 2, 0, 0, 0, 5, 0, 0, 0, 0, 0, 0, 0,
                                        0,   0,   0,   0,   0,   0,   0,   0,   3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3,
                                        't', 'w', 'o', 1,   0,   0,   0,   0,   3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        if (modem.wlan_seen) {
            t_add(0x10, two, sizeof(two));
            t_add(0x11, names, sizeof(names));
        } else {
            t_add(0x10, one, sizeof(one));
        }
        return 0;
    }
    case 0x24u << 16 | 0x22: /* PDC: the selection, then one's information; the answers come by indications */
        v = t_get(q, qn, 0x01, &n);
        CHECK(v && n == 4 && v[0] == 1 && qn == 7);
        return 0;
    case 0x24u << 16 | 0x28:
        v = t_get(q, qn, 0x01, &n);
        CHECK(v && n == 5 + 20 && v[0] == 1 && v[4] == 20 && v[5] == 0xa1 && v[24] == 0xb4 && t_get(q, qn, 0x10, &n) &&
              n == 4);
        return 0;
    case 0x2au << 16 | 0x25:
        v = t_get(q, qn, 0x11, &n);
        CHECK(v && n == 1 && v[0] == 1 && qn == 4);
        modem.sys_told++;
        return 0;
    case 0x2au << 16 | 0x65: { /* the answer carries two numbers of the modem's own */
        static const uint8_t back[14] = {0x11, 4, 0, 1, 0, 0, 0, 0x12, 4, 0, 3, 0, 0, 0};
        v = t_get(q, qn, 0x10, &n);
        CHECK(v && n == 4 && v[0] <= 1 && qn == 7);
        modem.assist = v[0];
        t_add(0x11, back + 3, 4);
        t_add(0x12, back + 10, 4);
        return 0;
    }
    case 0x2au << 16 | 0x38:
        if (qn == 4) { /* the quality questions wanted */
            CHECK(q[0] == 0x12 && q[1] == 1 && q[2] == 0 && q[3] <= 1);
            modem.questions = q[3];
            return 0;
        }
        CHECK(qn == 8 && ((q[0] == 0x12 && q[4] == 0x14) || (q[0] == 0x1e && q[4] == 0x1f)) && q[3] == q[7] &&
              q[3] <= 1);
        if (q[0] == 0x1e)
            modem.wishes = q[3];
        else
            modem.tried = q[3]; /* (only a tried request carries these two) */
        return 0;
    case 0x49u << 16 | 0x2b:
        v = t_get(q, qn, 0x10, &n);
        CHECK(v && n == 4 && v[0] <= 1 && qn == 7);
        modem.carry = !v[0];
        return 0;
    case 0x2au << 16 | 0x34:
        v = t_get(q, qn, 0x13, &n);
        CHECK(v && n == 1 && v[0] == 1 && qn == 4);
        modem.wifi_switch++;
        return 0;
    case 0x2au << 16 | 0x43: {
        static const uint8_t token[8] = {7, 0, 0, 0, 1, 0, 0, 0};
        CHECK(qn == 25 && modem.questions == 1 && memcmp(q + 17, token, 8) == 0);
        if (modem.wifi_quality < 4)
            modem.quality[modem.wifi_quality] = (uint8_t)(q[3] << 1 | q[10]);
        modem.wifi_quality++;
        return 0;
    }
    case 0x2au << 16 | 0x4f:
        t_u32(0x10, modem.dds == 2 ? 2 : 1);
        t_u32(0x11, 0);
        return 0;
    case 0x2au << 16 | 0x4e:
        v = t_get(q, qn, 0x01, &n);
        CHECK(v && n == 4 && qn == 7 && (v[0] == 1 || v[0] == 2) && modem.from == MDM_QRTR_CLIENT);
        modem.dds = v[0];
        return 0;
    case 0x2au << 16 | 0x53: {
        static const uint8_t able[11] = {0x01, 8, 0, 1, 0, 0, 0, 0, 0, 0, 0};
        CHECK(qn == sizeof(able) && memcmp(q, able, sizeof(able)) == 0);
        modem.wifi_able++;
        return 0;
    }
    case 1u << 16 | 0x4d:
        if (REV_PORT(modem.from)) { /* even clients IPv4, odd ones IPv6 */
            v = t_get(q, qn, 0x01, &n);
            CHECK(v && n == 1 && v[0] == ((modem.from - MDM_QRTR_REV) & 1 ? 6 : 4));
            modem.rev_families++;
        }
        return 0;
    case 1u << 16 | 0x20: {
        if (modem.from == MDM_QRTR_IMS) { /* the modem's IMS network: the profile it named, no access point name */
            v = t_get(q, qn, 0x31, &n);
            CHECK(v && n == 1 && v[0] == 2 && !t_get(q, qn, 0x14, &n));
            v = t_get(q, qn, 0x19, &n);
            CHECK(v && n == 1 && v[0] == (modem.ims_six ? 6 : 4));
            CHECK(modem.ims_bound1 == 1); /* it says whose network it is, or the other card's data decides */
            modem.ims_bound1 = 0;
            modem.ims_starts++;
            if (modem.ims_refuse)
                return 14;
            modem.ims_up = true;
            t_u32(1, 0x77000001u);
            return 0;
        }
        modem.starts++;
        memcpy(modem.start_tlvs, q, qn);
        modem.start_n = qn;
        v = t_get(q, qn, 0x14, &n);
        if (v && n == 10 && memcmp(v, "wrong.test", 10) == 0) {
            uint8_t reason[2] = {1, 0}, verbose[4] = {6, 0, 33, 0};
            t_add(0x10, reason, 2);
            t_add(0x11, verbose, 4);
            return 14;
        }
        CHECK(modem.mode == 0 && !modem.session);
        modem.session = true;
        modem.handle = 0x51a2b3c4u + modem.starts;
        t_u32(1, modem.handle);
        return 0;
    }
    case 1u << 16 | 0x21:
        v = t_get(q, qn, 1, &n);
        if (modem.from == MDM_QRTR_IMS) { /* the IMS network ended, by the handle its start gave */
            CHECK(v && n == 4 && get_le32(v) == 0x77000001u);
            modem.ims_stops++;
            if (!modem.ims_up)
                return 26;
            modem.ims_up = false;
            return 0;
        }
        modem.stops++;
        CHECK(v && n == 4 && get_le32(v) == modem.handle);
        modem.session = false;
        return 0;
    case 1u << 16 | 0x2d:
        if (modem.from == MDM_QRTR_IMS) {
            v = t_get(q, qn, 0x10, &n);
            CHECK(v && n == 4 && get_le32(v) == 0x100);
            if (!modem.ims_up)
                return 15;
            if (modem.ims_six)
                t_add(0x25, ims_address6, sizeof(ims_address6));
            else
                t_u32(0x1e, 10u << 24 | 99u << 16 | 88u << 8 | 77);
            return 0;
        }
        t_u32(0x1e, 10u << 24 | 20u << 16 | 30u << 8 | 41);
        t_u32(0x20, 10u << 24 | 20u << 16 | 30u << 8 | 42);
        t_u32(0x21, 0xfffffffcu);
        t_u32(0x15, 198u << 24 | 51u << 16 | 100u << 8 | 1);
        t_u32(0x16, 198u << 24 | 51u << 16 | 100u << 8 | 2);
        t_u32(0x29, 1430);
        return 0;
    case 1u << 16 | 0x22:
        t_u8(1, modem.session ? 2 : 1);
        return 0;
    case 1u << 16 | 0x23: {
        uint32_t r[4] = {1000, 2000, 50000000, 150000000};
        t_add(1, r, 16);
        return 0;
    }
    case 1u << 16 | 0x2c:
        t_add(0x14, APN_MODEM, 12);
        t_add(0x1b, "profileuser", 11);
        t_add(0x1c, "profilepass", 11);
        t_u8(0x1d, 1);
        return 0;
    /* one call at most; its number is TLV 0x11 of the list, which the driver must never look at */
    case 9u << 16 | 0x2f:
        if (modem.call_state) {
            uint8_t c[8] = {1,
                            5,
                            (uint8_t)modem.call_state,
                            (uint8_t)(modem.call_kind ? modem.call_kind : 2),
                            (uint8_t)(modem.call_out ? 1 : 2),
                            4,
                            0,
                            0},
                    who[4 + sizeof(ID_CALLER) - 1] = {1, 5, 0, sizeof(ID_CALLER) - 1};
            if (!(modem.binds1 & 1) && modem.second &&
                modem.call2) /* (a client that is about both cards: the other's too) */
                c[1] = 9, c[2] = (uint8_t)modem.call2;
            uint8_t two[15] = {2, 5, (uint8_t)modem.call_state, 2, 2, 4, 0, 0, 6, (uint8_t)modem.second_state, 2, 2, 4,
                               0, 0};
            memcpy(who + 4, ID_CALLER, sizeof(ID_CALLER) - 1);
            t_add(0x10, modem.second_state ? two : c, modem.second_state ? 15 : 8);
            t_add(0x11, who, sizeof(who));
        }
        return 0;
    case 9u << 16 | 0x22:
        v = t_get(q, qn, 1, &n);
        CHECK(v && n == 1 && v[0] == 5 && modem.call_state == 2);
        modem.call_state = 3;
        return 0;
    /* two calls: one value, nothing else */
    case 9u << 16 | 0x31:
        v = t_get(q, qn, 1, &n);
        CHECK(v && n == 1 && qn == 4 && v[0] >= 1 && v[0] <= 3 && modem.call_state == 3);
        modem.managed = v[0];
        if (v[0] == 1) {
            modem.second_state = 0;
        } else if (v[0] == 2) {
            modem.call_state = 3;
            modem.second_state = 0;
        } else {
            modem.second_state = modem.second_state ? 6 : 0;
        }
        return 0;
    case 9u << 16 | 0x21:
        v = t_get(q, qn, 1, &n);
        CHECK(v && n == 1 && v[0] == 5 && modem.call_state != 0 && modem.call_state != 2);
        modem.call_state = 0;
        modem.call_out = modem.call_kind = 0;
        return 0;
    /* a key of the talking call, started and ended */
    case 9u << 16 | 0x29:
        v = t_get(q, qn, 1, &n);
        CHECK(v && n == 2 && v[0] == 5 && modem.call_state == 3 && !modem.key_on && qn == 5);
        modem.key = v[1];
        modem.key_on = true;
        t_u8(0x10, 5);
        return 0;
    case 9u << 16 | 0x2a:
        v = t_get(q, qn, 1, &n);
        CHECK(v && n == 1 && v[0] == 5 && modem.key_on && qn == 4);
        modem.key_on = false;
        return 0;
    /* call events asked for; a dial (the number alone); the message service */
    case 9u << 16 | 0x03:
        v = t_get(q, qn, 0x13, &n);
        if (!v) { /* (the network's words, asked for on their own) */
            v = t_get(q, qn, 0x16, &n);
            CHECK(v && n == 1 && v[0] == 1 && qn == 4);
            modem.told_ussd = true;
            return 0;
        }
        CHECK(v && n == 1 && v[0] == 1 && qn == 4);
        modem.told_calls = true;
        return 0;
    /* the receiver: only these four, each in the one form */
    case 0x10u << 16 | 0x38:
    case 0x10u << 16 | 0x21:
    case 0x10u << 16 | 0x22:
    case 0x10u << 16 | 0x23:
        CHECK(mdm_loc_allowed(message, q, qn));
        if (message == 0x22)
            modem.loc_interval = (uint32_t)(q[21] | q[22] << 8 | q[23] << 16 | (uint32_t)q[24] << 24);
        return (uint16_t)(message == 0x22 ? modem.loc_refuse : 0);
    /* the temperature sensors: three, one with a name that is none */
    case 0x17u << 16 | 0x20: {
        static const uint8_t list[] = {3,   11,  'm', 'o', 'd', 'e', 'm', '_', 't', 's',
                                       'e', 'n', 's', 2,   'p', 'a', 3,   'x', ' ', 'y'};
        CHECK(qn == 0);
        t_add(0x10, list, sizeof(list));
        return 0;
    }
    case 0x17u << 16 | 0x21:
        v = t_get(q, qn, 1, &n);
        CHECK(v && n == v[0] + 1u && v[0] < sizeof(modem.heat_asked) && t_get(q, qn, 0x10, &n) == NULL &&
              t_get(q, qn, 0x11, &n) == NULL);
        memset(modem.heat_asked, 0, sizeof(modem.heat_asked));
        memcpy(modem.heat_asked, v + 1, v[0]);
        v = t_get(q, qn, 2, &n);
        CHECK(v && n == 1 && v[0] == 1);
        return 0;
    case 9u << 16 | 0x43:
    case 9u << 16 | 0x3b:
        v = t_get(q, qn, 1, &n);
        CHECK(v && n >= 3 && v[0] == 1 && v[1] == n - 2 && qn == 3 + n);
        memset(modem.ussd, 0, sizeof(modem.ussd));
        memcpy(modem.ussd, v + 2, n - 2);
        return (uint16_t)modem.ussd_refuse;
    case 9u << 16 | 0x3c:
        CHECK(qn == 0);
        return 0;
    case 9u << 16 | 0x20:
        v = t_get(q, qn, 1, &n);
        CHECK(v && n >= 7 && n < sizeof(modem.dialled) && qn == 3 + n && modem.call_state == 0);
        memset(modem.dialled, 0, sizeof(modem.dialled));
        memcpy(modem.dialled, v, n);
        if (modem.dial_refuse)
            return (uint16_t)modem.dial_refuse;
        modem.call_state = 1;
        modem.call_out = 1;
        t_u8(0x10, 5);
        return 0;
    /* our first client told that its calls and messages are the first card's */
    case 9u << 16 | 0x44:
        CHECK(qn == 4 && q[0] == 1 && q[3] == 0 && modem.second);
        if (modem.no_first)
            return 71;
        modem.binds1 |= 1;
        return 0;
    case 5u << 16 | 0x4c:
        CHECK(qn == 4 && q[0] == 1 && q[3] == 0 && modem.second);
        if (modem.no_first)
            return 71;
        modem.binds1 |= 2;
        return 0;
    case 5u << 16 | 0x01:
        v = t_get(q, qn, 0x10, &n);
        CHECK(v && n == 1 && v[0] == 1 && qn == 4);
        modem.told_arrivals = true;
        return 0;
    case 5u << 16 | 0x37:
        v = t_get(q, qn, 1, &n);
        CHECK(v && n == 6 && qn == (modem.sms_on_ims ? 13 : 9));
        CHECK(!modem.sms_on_ims || ((mode2 = t_get(q, qn, 0x12, &n)) && n == 1 && mode2[0] == 1));
        memcpy(modem.ack, v, 6);
        modem.ack_n++;
        return 0;
    case 5u << 16 | 0x20: {
        static const uint8_t id[2] = {0x2a, 0x00};
        v = t_get(q, qn, 1, &n);
        CHECK(v && n >= 4 && n <= sizeof(modem.sms_sent) && v[0] == 6 && (uint32_t)(v[1] | v[2] << 8) == n - 3 &&
              qn == 3 + n + (modem.sms_on_ims ? 4 : 0));
        CHECK(!modem.sms_on_ims || ((mode2 = t_get(q, qn, 0x13, &k2)) && k2 == 1 && mode2[0] == 1));
        memcpy(modem.sms_sent, v + 3, n - 3);
        modem.sms_sent_n = n - 3;
        if (modem.sms_refuse)
            return (uint16_t)modem.sms_refuse;
        t_add(0x01, id, 2);
        return 0;
    }
    case 5u << 16 | 0x22: {
        uint8_t raw[4 + sizeof(modem.sms_stored)] = {0, 6, (uint8_t)(modem.sms_stored_n + modem.sms_claims), 0};
        uint32_t n2 = 0;
        const uint8_t *mode = t_get(q, qn, 0x10, &n2);
        v = t_get(q, qn, 1, &n);
        CHECK(v && n == 5 && v[0] == 1 && get_le32(v + 1) == 7 && mode && n2 == 1 && mode[0] == 1);
        memcpy(raw + 4, modem.sms_stored, modem.sms_stored_n);
        t_add(0x01, raw, 4 + modem.sms_stored_n);
        return 0;
    }
    /* IMSA answers "invalid operation" until it is told the subscription, as the phone's modem does */
    case 0x21u << 16 | 0x33:
        v = t_get(q, qn, 0x10, &n);
        CHECK(v && n == 4 && get_le32(v) == 0);
        modem.ims_bound = true;
        return 0;
    case 0x21u << 16 | 0x20: {
        uint8_t s[4] = {(uint8_t)(modem.ims_up ? 2 : 0), 0, 0, 0};
        if (!modem.ims_bound)
            return 70;
        t_add(0x12, s, 4);
        t_add(0x15, "sip:" ID_CALLER "@ims.test", 4 + sizeof(ID_CALLER) - 1 + 9);
        return 0;
    }
    case 0x21u << 16 | 0x21: {
        uint8_t s[4] = {(uint8_t)(modem.ims_up ? 2 : 0), 0, 0, 0};
        if (!modem.ims_bound)
            return 70;
        t_add(0x11, s, 4);
        t_u32(0x14, modem.voice1);
        if (modem.sms_on_ims) {
            uint8_t wifi[4] = {0, 0, 0, 0};
            t_add(0x10, s, 4);
            t_add(0x13, wifi, 4);
        }
        return 0;
    }
    /* the serving system: the three voice values, and the network's identifier, which the driver must not keep */
    case 3u << 16 | 0x4d: {
        uint8_t sys[29] = {1,    3, 1, 3, 1, 0,   1,   0,   1,   0x34, 0x12, 1, 0x78, 0x56, 0x34,
                           0x12, 0, 0, 0, 1, '0', '0', '1', '0', '1',  0xff, 1, 0x21, 0x43};
        if (modem.refused) {
            /* the network said no: limited service, PS domain (2), cause 11; a 3G answer too short to hold a refusal */
            uint8_t limited[3] = {1, 1, 0}, none[3] = {0, 0, 0}, small[12] = {1, 3, 1, 3, 1, 0, 1, 1, 1, 0x34, 0x12, 1};
            sys[16] = 1;
            sys[17] = 2;
            sys[18] = 11;
            t_add(0x14, limited, 3);
            t_add(0x13, none, 3);
            t_add(0x18, small, sizeof(small));
            t_u8(0x27, 1);
        }
        if (modem.second) { /* two cards: this is what is looked at for the first one too */
            uint8_t st[3] = {(uint8_t)(modem.mode == 0 && modem.bound && modem.searches-- <= 0 ? 2 : 1), 1, 1};
            t_add(0x14, st, 3);
        }
        t_add(0x19, sys, sizeof(sys));
        t_u8(0x4e, (uint8_t)modem.offered);
        t_u8(0x4f, (uint8_t)modem.kept);
        t_u8(0x21, 1);
        t_u8(0x29, 1);
        t_u32(0x2a, modem.ims_up ? 1 : 3);
        return 0;
    }
    default:
        modem.unknown++;
        return 71;
    }
}

static const struct {
    uint32_t service, port;
} services[] = {{2, 0x21},    {11, 0x2b},   {3, 0x23},    {1, 0x31},    {0x1a, 0x3a},
                {9, 0x36},    {0x21, 0x4f}, {5, 0x35},    {0x2a, 0x3c}, {0x24, 0x3d},
                {0x10, 0x46}, {0x17, 0x57}, {0x49, 0x3e}, {0x12, 0x47} /* (announced by its own test only) */};

/* the DSP's side of core/sat.c: recorders */
static uint32_t sat_contexts, sat_commands;

int hk_mhi_sat_context(struct hk_mhi *h, bool event, uint32_t id, uint64_t base, uint64_t size)
{
    sat_contexts++;
    return 0;
}

int hk_mhi_sat_command(struct hk_mhi *h, uint32_t number, bool start)
{
    sat_commands++;
    return 0;
}

int hk_mhi_send(struct hk_mhi *h, unsigned ch, const void *data, size_t n)
{
    const uint8_t *d = data;
    if (ch == MDM_DATA_UL) {
        CHECK(n <= sizeof(modem.up_last));
        modem.up_frames++;
        modem.up_bytes += (uint32_t)n;
        memcpy(modem.up_last, d, n);
        modem.up_last_n = (uint32_t)n;
        if (modem.sms_answer_n && d[1] == MDM_REV_MUX + 1) {
            mdm_receive(21, modem.sms_answer, modem.sms_answer_n);
            modem.sms_answer_n = 0;
        }
        return 0;
    }
    if (ch == MDM_DIAG_UL) { /* only the version and one subsystem's mask may come, never every subsystem's */
        CHECK(n >= 4 && d[n - 1] == 0x7e &&
              (d[0] == 0x1c || (d[0] == 0x7d && d[1] == 0x5d && d[2] == 0x04 && n >= 16) ||
               (d[0] == 0x4b && d[1] == 0x44 && d[2] == 0x01 && d[3] == 0x90 && n >= 19 &&
                (d[8] == 1 || d[8] == 2 || d[8] == 5))));
        modem.diag_requests++;
        if (d[0] == 0x7d && d[9])
            modem.diag_masks_on++;
        else if (d[0] == 0x7d)
            modem.diag_masks_off++;
        return 0;
    }
    CHECK(ch == 20 && n >= 16 && d[0] == 3);
    if (d[1] == 4 && n >= 16 + 20 && get_le32(d + 16 + 4) == MDM_DCM_SERVICE) { /* NEW_SERVER: our IMS data service */
        CHECK((get_le32(d + 16 + 8) & 0xff) == 1 && get_le32(d + 16 + 12) == 1 &&
              (get_le32(d + 16 + 8) >> 8 ? MDM_DCM_PORT2 : MDM_DCM_PORT) == get_le32(d + 16 + 16));
        modem.dcm_announced++;
        return 0;
    }
    if (d[1] == 1 &&
        ((uint32_t)(d[14] | d[15] << 8) == IMS_PORT ||
         (uint32_t)(d[14] | d[15] << 8) == IMS_PORT + 1)) { /* DATA from our IMS data service to the modem's IMS */
        uint32_t size = get_le32(d + 4);
        CHECK((uint32_t)(d[10] | d[11] << 8) == (d[14] == IMS_PORT ? MDM_DCM_PORT : MDM_DCM_PORT2) && d[12] == 3 &&
              size <= 128 && 16 + size <= n && modem.dcm_count < 16);
        memcpy(modem.dcm_got[modem.dcm_count], d + 16, size);
        modem.dcm_n[modem.dcm_count++] = size;
        return 0;
    }
    if (d[1] == 1 && !modem.silent) { /* DATA: a QMI request */
        uint32_t size = get_le32(d + 4), port = (uint32_t)(d[14] | d[15] << 8), service = 0, qn;
        const uint8_t *m = d + 16;
        static uint8_t pk[16 + 7 + 7 + sizeof(tl)];
        uint8_t result[4] = {0, 0, 0, 0}, *o = pk + 16;
        uint16_t error;
        for (unsigned i = 0; i < sizeof(services) / sizeof(services[0]); i++)
            if (services[i].port == port)
                service = services[i].service;
        CHECK(service && size >= 7 && m[0] == 0 && d[12] == 3);
        qn = (uint32_t)(m[5] | m[6] << 8);
        CHECK(7 + qn == size);
        tn = 0;
        modem.from = (uint32_t)(d[10] | d[11] << 8);
        CHECK(modem.from == MDM_QRTR_CLIENT || modem.from == MDM_QRTR_SECOND ||
              ((modem.from == MDM_QRTR_IMS || modem.from == MDM_QRTR_IMS2 || REV_PORT(modem.from)) && service == 1));
        error = answer(service, (uint16_t)(m[3] | m[4] << 8), m + 7, qn);
        if (error) {
            result[0] = 1;
            result[2] = (uint8_t)error;
            result[3] = (uint8_t)(error >> 8);
        }
        o[0] = 2;
        o[1] = m[1];
        o[2] = m[2];
        o[3] = m[3];
        o[4] = m[4];
        o[5] = (uint8_t)(7 + tn);
        o[6] = (uint8_t)((7 + tn) >> 8);
        o[7] = 2;
        o[8] = 4;
        o[9] = 0;
        memcpy(o + 10, result, 4);
        memcpy(o + 14, tl, tn);
        size = 14 + tn;
        memset(pk, 0, 16);
        pk[0] = 3;
        pk[1] = 1;
        memcpy(pk + 4, &size, 4);
        pk[8] = 3;
        pk[10] = (uint8_t)port;
        pk[11] = (uint8_t)(port >> 8);
        pk[12] = 1;
        pk[14] = d[10];
        pk[15] = d[11]; /* (back to the port it left from) */
        size = 16 + ((size + 3) & ~3u);
        if (modem.sms_waits && service == 5 && m[3] == 0x20) {
            CHECK(size <= sizeof(modem.sms_answer));
            memcpy(modem.sms_answer, pk, size);
            modem.sms_answer_n = size;
        } else {
            mdm_receive(21, pk, size);
        }
    }
    return 0;
}

int hk_mhi_init(struct hk_mhi *h, const struct hk_mhi_ops *o, void *c, const struct hk_mhi_config *g) { return ENODEV; }

int hk_mhi_power_up(struct hk_mhi *h) { return ENODEV; }

int hk_mhi_start_mission(struct hk_mhi *h) { return ENODEV; }

int hk_mhi_sfr_config(struct hk_mhi *h, uint64_t a, uint32_t n) { return ENODEV; }

static int wake_votes, wake_gets, wake_puts, wake_answer, ring_polls, looks;
static bool sending;

int hk_mhi_wake_get(struct hk_mhi *h)
{
    wake_votes++;
    wake_gets++;
    return wake_answer;
}

void hk_mhi_wake_put(struct hk_mhi *h)
{
    wake_votes--;
    wake_puts++;
}

/* the link off and on: what was called, in order (s pause, c the link, r back) */
static char cycle_said[8];
static unsigned cycle_n, cycle_end;
static int pause_answer;
static bool cycle_want;

static void cycle_note(char what)
{
    if (cycle_n < 7)
        cycle_said[cycle_n++] = what;
    cycle_said[cycle_n] = 0;
}

int hk_mhi_suspend(struct hk_mhi *h)
{
    CHECK(wake_votes == 0);
    cycle_note('s');
    return pause_answer;
}

int hk_mhi_resume(struct hk_mhi *h)
{
    cycle_note('r');
    return 0;
}

static bool cycle_asked(void *c, bool start)
{
    bool v = cycle_want && !start;
    if (v)
        cycle_want = false;
    return v;
}

static bool screen_dark;
static unsigned lights;

static bool is_dark(void *c) { return screen_dark; }

static void light(void *c) { lights++; }

static uint32_t cycle_do(void *c)
{
    cycle_note('c');
    return cycle_end;
}

void hk_mhi_poll(struct hk_mhi *h) { ring_polls++; }

bool hk_mhi_sent_all(struct hk_mhi *h) { return !sending; }

static uint32_t state_now = HK_MHI_STATE_M0;

uint32_t hk_mhi_device_state(struct hk_mhi *h) { return state_now; }

void hk_mhi_power_down(struct hk_mhi *h) {}

void hk_mhi_interrupt(struct hk_mhi *h, int v) { looks++; }

/* ---- Windows ---- */
static const uint8_t basic[16] = {0xa2, 0x89, 0xcc, 0x33, 0xbc, 0xbb, 0x8b, 0x4f,
                                  0xb6, 0xb0, 0x13, 0x3e, 0xc2, 0xaa, 0xe6, 0xdf};
static const uint8_t internet[16] = {0x7e, 0x5e, 0x2a, 0x7e, 0x4e, 0x6f, 0x72, 0x72,
                                     0x73, 0x6b, 0x65, 0x6e, 0x7e, 0x5e, 0x2a, 0x7e};
static uint8_t to_driver[8][512], from_driver[64][512], packets_in[8][1500], packet_out[1500];
static uint32_t to_n[8], to_head, to_tail, from_n[64], from_count, pin_n[8], pin_head, pin_tail, pout_n, pout_count,
    tid = 500;
static int link_calls, link_state = -1, ready_calls;
static char said[1 << 16];
static uint32_t said_n;

static uint32_t w_take(void *c, uint8_t *m, uint32_t size)
{
    uint32_t n;
    if (to_tail == to_head)
        return 0;
    n = to_n[to_tail % 8];
    CHECK(n <= size);
    memcpy(m, to_driver[to_tail++ % 8], n);
    return n;
}

static void w_give(void *c, const uint8_t *m, uint32_t n)
{
    CHECK(from_count < 64 && n <= 512 && n >= 12 && get_le32(m + 4) == n);
    memcpy(from_driver[from_count], m, n);
    from_n[from_count++] = n;
}

/* the second interface: one message at a time */
static uint8_t w2_in[512], w2_out[32][512];
static uint32_t w2_n, w2_count;

static uint32_t w2_take(void *c, uint8_t *m, uint32_t size)
{
    uint32_t n = w2_n;
    memcpy(m, w2_in, n);
    w2_n = 0;
    return n;
}

static void w2_give(void *c, const uint8_t *m, uint32_t n)
{
    CHECK(w2_count < 32 && n <= 512 && n >= 12 && get_le32(m + 4) == n);
    memcpy(w2_out[w2_count++], m, n);
}

static uint32_t w_net_take(void *c, uint8_t *pk, uint32_t size)
{
    uint32_t n;
    if (pin_tail == pin_head)
        return 0;
    n = pin_n[pin_tail % 8];
    CHECK(n <= size);
    memcpy(pk, packets_in[pin_tail++ % 8], n);
    return n;
}

static void w_net_give(void *c, const uint8_t *pk, uint32_t n)
{
    CHECK(n <= 1500);
    memcpy(packet_out, pk, n);
    pout_n = n;
    pout_count++;
}

static void w_net_link(void *c, bool up)
{
    link_calls++;
    link_state = up;
}

static void w_ready(void *c) { ready_calls++; }

static void w_say(void *c, const char *line)
{
    uint32_t n = (uint32_t)strlen(line);
    CHECK(said_n + n + 1 < sizeof(said));
    memcpy(said + said_n, line, n);
    said[said_n + n] = '\n';
    said_n += n + 1;
    host_say(c, line);
}

static void w_report(void *c, const struct mdm_result *r) {}

static void p32(uint8_t *c, uint32_t v);

/* a command to the second interface, answered: its status; its information in *info */
static uint32_t w2_ask(const uint8_t *service, uint32_t cid, uint32_t set, const void *in_, uint32_t n,
                       const uint8_t **info, uint32_t *k, struct mdm_result *r)
{
    memset(w2_in, 0, sizeof(w2_in));
    p32(w2_in, 3);
    p32(w2_in + 4, 48 + n);
    p32(w2_in + 8, 900 + cid);
    p32(w2_in + 12, 1);
    memcpy(w2_in + 20, service, 16);
    p32(w2_in + 36, cid);
    p32(w2_in + 40, set);
    p32(w2_in + 44, n);
    if (n)
        memcpy(w2_in + 48, in_, n);
    w2_n = 48 + n;
    w2_count = 0;
    CHECK(mbim_poll(&host_platform, r) && w2_count >= 1 && get_le32(w2_out[0]) == 0x80000003u &&
          get_le32(w2_out[0] + 8) == 900 + cid);
    *info = w2_out[0] + 48;
    *k = get_le32(w2_out[0] + 44);
    return get_le32(w2_out[0] + 40);
}

static uint32_t dev_read(void *c, uint32_t off) { return 0; }
static const struct hk_mhi_ops dev = {.read = dev_read};

static void p32(uint8_t *c, uint32_t v)
{
    c[0] = (uint8_t)v;
    c[1] = (uint8_t)(v >> 8);
    c[2] = (uint8_t)(v >> 16);
    c[3] = (uint8_t)(v >> 24);
}

static void w_send(uint32_t type, uint32_t cid, uint32_t set, const void *info, uint32_t n)
{
    uint8_t *m = to_driver[to_head % 8];
    CHECK(to_head - to_tail < 8 && 48 + n <= 512);
    p32(m, type);
    p32(m + 8, ++tid);
    if (type == 3) {
        p32(m + 4, 48 + n);
        p32(m + 12, 1);
        p32(m + 16, 0);
        memcpy(m + 20, basic, 16);
        p32(m + 36, cid);
        p32(m + 40, set);
        p32(m + 44, n);
        if (n)
            memcpy(m + 48, info, n);
        to_n[to_head++ % 8] = 48 + n;
    } else {
        p32(m + 4, type == 1 ? 16 : 12);
        p32(m + 12, 4096);
        to_n[to_head++ % 8] = type == 1 ? 16 : 12;
    }
}
static struct mdm_result r;
/* the phone device and the DSP's driver, as op8mdm.c is to core/run.c */
#define ID_CALLEE "5550100456"
static uint32_t phone_asked, phone_tells;
static char phone_number[24];
static struct mdm_phone told_phone;

static void phone_ask(uint32_t what, const char *number)
{
    phone_asked = what;
    memset(phone_number, 0, sizeof(phone_number));
    if (number)
        strcpy(phone_number, number);
}

static uint32_t w_phone_take(void *c, char *number, uint32_t size)
{
    uint32_t what = phone_asked;
    CHECK(size >= sizeof(phone_number));
    memcpy(number, phone_number, sizeof(phone_number));
    memset(phone_number, 0, sizeof(phone_number));
    phone_asked = 0;
    return what;
}

static void w_phone_tell(void *c, const struct mdm_phone *ph)
{
    told_phone = *ph;
    phone_tells++;
}
static struct mdm_parties told_parties;
static uint32_t party_tells;

static void w_party_tell(void *c, const struct mdm_parties *who)
{
    told_parties = *who;
    party_tells++;
}
/* USSD: one request waits; what was told last */
static struct mdm_ussd told_ussd;
static uint32_t ussd_asked;
static char ussd_words[MDM_USSD_TEXT + 1];

static void ussd_ask(uint32_t what, const char *text)
{
    ussd_asked = what;
    memset(ussd_words, 0, sizeof(ussd_words));
    strcpy(ussd_words, text);
}

static uint32_t w_ussd_take(void *c, char *text, uint32_t size, uint32_t *length)
{
    uint32_t what = ussd_asked;
    CHECK(size >= sizeof(ussd_words));
    memcpy(text, ussd_words, sizeof(ussd_words));
    *length = (uint32_t)strlen(ussd_words);
    ussd_asked = 0;
    return what;
}

static void w_ussd_tell(void *c, const struct mdm_ussd *u) { told_ussd = *u; }

/* the modem's voice service says something by itself */
/* GPS: what Windows wants, and what it was told */
static uint32_t loc_wanted, loc_told;
static struct mdm_fix loc_last;

static uint32_t w_loc_want(void *c) { return loc_wanted; }

static void w_loc_tell(void *c, const struct mdm_fix *f)
{
    loc_told++;
    loc_last = *f;
}

static uint64_t w_utc_ms(void *c) { return 1797000000000ull; }

static uint32_t slot_kept;
static bool airplane_on;

static bool w_airplane(void *ctx)
{
    (void)ctx;
    return airplane_on;
}

static void w_slot_keep(void *c, uint32_t slot) { slot_kept = slot; }

static uint8_t says_to; /* the low byte of our client's port */
static void service_says(uint32_t service, uint32_t port, uint16_t message, const uint8_t *tlvs, uint32_t n);

static void voice_says(uint16_t message, const uint8_t *tlvs, uint32_t n) { service_says(9, 0x36, message, tlvs, n); }

static void service_says(uint32_t service, uint32_t port, uint16_t message, const uint8_t *tlvs, uint32_t n)
{
    static uint8_t pk[16 + 7 + 3000 + 4];
    uint32_t size = 7 + n;
    CHECK(n <= 3000);
    memset(pk, 0, sizeof(pk));
    pk[0] = 3;
    pk[1] = 1;
    p32(pk + 4, size);
    pk[8] = 3;
    pk[10] = (uint8_t)port;
    pk[12] = 1;
    pk[14] = says_to;
    pk[15] = 0x40;
    pk[16] = 4;
    pk[17] = (uint8_t)service;
    pk[19] = (uint8_t)message;
    pk[21] = (uint8_t)n;
    pk[22] = (uint8_t)(n >> 8);
    memcpy(pk + 23, tlvs, n);
    mdm_qrtr_packet(&qrtr, pk, 16 + ((size + 3) & ~3u));
}

/* the Wi-Fi device: one telling waits */
static struct mdm_wifi wifi_said;
static struct mdm_try try_said;
static bool try_set;
/* the debug reader: one request waits; what it kept */
static uint32_t diag_set, diag_kept;
static struct mdm_diag_record diag_last;

static uint32_t w_diag_take(void *c)
{
    uint32_t w = diag_set;
    diag_set = 0;
    return w;
}

static void w_diag_keep(void *c, const struct mdm_diag_record *r)
{
    diag_kept++;
    diag_last = *r;
}

static bool w_try_take(void *c, struct mdm_try *t)
{
    if (!try_set)
        return false;
    *t = try_said;
    try_set = false;
    return true;
}

/* the pipe: whether a program holds it; what it was given; what it wrote */
static bool pipe_is_held;

static struct {
    uint8_t kind, link;
    uint32_t n;
    uint8_t d[MDM_PIPE_BYTES];
} pipe_got[8], pipe_put[4];

static uint32_t pipe_got_n, pipe_put_head, pipe_put_tail;

static bool w_pipe_held(void *c) { return pipe_is_held; }

static bool w_pipe_give(void *c, uint8_t kind, uint8_t link, const uint8_t *d, uint32_t n)
{
    CHECK(n <= MDM_PIPE_BYTES);
    if (!pipe_is_held || pipe_got_n == 8)
        return false;
    pipe_got[pipe_got_n].kind = kind;
    pipe_got[pipe_got_n].link = link;
    pipe_got[pipe_got_n].n = n;
    memcpy(pipe_got[pipe_got_n++].d, d, n);
    return true;
}

static bool w_pipe_take(void *c, uint8_t *kind, uint8_t *link, uint8_t *d, uint32_t size, uint32_t *n)
{
    if (pipe_put_tail == pipe_put_head)
        return false;
    CHECK(pipe_put[pipe_put_tail % 4].n <= size);
    *kind = pipe_put[pipe_put_tail % 4].kind;
    *link = pipe_put[pipe_put_tail % 4].link;
    *n = pipe_put[pipe_put_tail % 4].n;
    memcpy(d, pipe_put[pipe_put_tail++ % 4].d, *n);
    return true;
}

static void pipe_write(uint8_t kind, uint8_t link, const void *d, uint32_t n)
{
    CHECK(pipe_put_head - pipe_put_tail < 4 && n <= MDM_PIPE_BYTES);
    pipe_put[pipe_put_head % 4].kind = kind;
    pipe_put[pipe_put_head % 4].link = link;
    pipe_put[pipe_put_head % 4].n = n;
    memcpy(pipe_put[pipe_put_head++ % 4].d, d, n);
}

static bool w_wifi_take(void *c, struct mdm_wifi *w)
{
    if (!wifi_said.state)
        return false;
    *w = wifi_said;
    memset(&wifi_said, 0, sizeof(wifi_said));
    return true;
}

static bool sat_is_open, sat_sound;
static const uint8_t *sat_pending;
static uint32_t sat_pending_n, sat_given, sat_last_n, sat_calls, sat_run;
static uint8_t sat_last[MDM_SAT_MESSAGE];

static bool w_sat_open(void *c) { return sat_is_open; }

static uint32_t w_sat_take(void *c, uint8_t *m, uint32_t size)
{
    uint32_t n = sat_pending_n;
    CHECK(n <= size);
    if (n)
        memcpy(m, sat_pending, n);
    sat_pending_n = 0;
    return n;
}

static int w_sat_give(void *c, const uint8_t *m, uint32_t n)
{
    CHECK(n <= sizeof(sat_last));
    memcpy(sat_last, m, n);
    sat_last_n = n;
    sat_given++;
    return 0;
}

static bool sat_spk;
static uint32_t sat_of;

static void w_sat_call(void *c, uint32_t run, uint32_t call, bool spk)
{
    sat_calls++;
    sat_run = run;
    sat_sound = call != 0;
    sat_of = call;
    sat_spk = spk;
}

/* a command and its answer (the first message back, which must be it); notifications stay in from_driver after it */
static const uint8_t *w_command(uint32_t cid, uint32_t set, const void *info, uint32_t n, uint32_t *status, uint32_t *k)
{
    from_count = 0;
    memset(fresh, 0, sizeof(fresh));
    w_send(3, cid, set, info, n);
    CHECK(mbim_poll(&host_platform, &r) && from_count >= 1);
    CHECK(get_le32(from_driver[0]) == 0x80000003u && get_le32(from_driver[0] + 8) == tid &&
          get_le32(from_driver[0] + 36) == cid);
    *status = get_le32(from_driver[0] + 40);
    *k = get_le32(from_driver[0] + 44);
    return from_driver[0] + 48;
}

/* the notification of command `cid` among what came back since; NULL when there is none */
static const uint8_t *w_notified(uint32_t cid, uint32_t *k)
{
    for (uint32_t i = 0; i < from_count; i++)
        if (get_le32(from_driver[i]) == 0x80000007u && get_le32(from_driver[i] + 36) == cid) {
            *k = get_le32(from_driver[i] + 40);
            return from_driver[i] + 44;
        }
    return NULL;
}

static bool w_text(const uint8_t *info, uint32_t n, uint32_t at, const char *want)
{
    uint32_t off = get_le32(info + at), size = get_le32(info + at + 4), len = (uint32_t)strlen(want);
    if (size != 2 * len || off > n || size > n - off)
        return false;
    for (uint32_t i = 0; i < len; i++)
        if (info[off + 2 * i] != (uint8_t)want[i] || info[off + 2 * i + 1] != 0)
            return false;
    return true;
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

static uint32_t connect_info(uint8_t *info, uint32_t activate, const char *apn, const char *user, const char *password,
                             uint32_t auth)
{
    uint32_t at = 60;
    memset(info, 0, 400);
    p32(info + 4, activate);
    at = put_text(info, 8, at, apn);
    at = put_text(info, 16, at, user);
    at = put_text(info, 24, at, password);
    p32(info + 36, auth);
    p32(info + 40, 1);
    memcpy(info + 44, internet, 16);
    return at;
}

static bool has(const void *hay, size_t n, const char *needle)
{
    size_t k = strlen(needle);
    for (size_t i = 0; i + k <= n; i++)
        if (memcmp((const uint8_t *)hay + i, needle, k) == 0)
            return true;
    return false;
}

static void polls(unsigned count)
{
    from_count = 0;
    for (unsigned i = 0; i < count; i++) {
        memset(fresh, 0, sizeof(fresh));
        poll_modem(&host_platform, &r);
        mbim_poll(&host_platform, &r);
    }
}

static int stop_in;

static bool stopping(void *c) { return stop_in-- <= 0; }

/* a clock the test moves */
static uint64_t clock_ns;

static uint64_t w_clock(void *c) { return clock_ns += 1000; }

static bool rest_wanted;

static bool w_rest(void *c) { return rest_wanted; }
static struct mdm_rest rest_last;

static void w_rest_tell(void *c, const struct mdm_rest *v) { rest_last = *v; }

int main(int argc, char **argv)
{
    const struct mdm_platform *p = &host_platform;
    const uint8_t *info, *v;
    uint8_t in8[512];
    uint32_t status, k, n;

    host_quiet = argc < 2;
    host_platform.say = w_say;
    host_platform.report = w_report;
    host_platform.mbim_take = w_take;
    host_platform.mbim_give = w_give;
    host_platform.net_take = w_net_take;
    host_platform.net_give = w_net_give;
    host_platform.net_link = w_net_link;
    host_platform.ready = w_ready;

    /* as mdm_run() sets out, then the services' announcements as the modem's router sends them */
    in.data = calloc(QUEUE, PACKET);
    mdm_qrtr_init(&qrtr, p, &mhi, 20);
    mdm_dcm_init(&dcm, p, &qrtr, 0);
    mdm_dcm_init(&dcm2, p, &qrtr, 1);
    qrtr.dcm2 = &dcm2;
    qrtr.dcm = &dcm;
    data.mhi = &mhi;
    host = p;
    cell.rssi = 99;
    mdm_mbim_init(&mbim, &cell, &cell_ops);
    other_start();
    run.p = p;
    run.r = &r;
    run.ops = &dev;
    run.ctx = NULL;
    r.uim_result = r.nas_result = 0xffffffffu;
    for (unsigned i = 0; i + 1 < sizeof(services) / sizeof(services[0]); i++) {
        uint8_t pk[16 + 20] = {3, 4, 0, 0, 20, 0, 0, 0, 2, 0, 0xfe, 0xff, 1, 0, 0x00, 0x40};
        uint32_t serv[5] = {4, services[i].service, 1, 3, services[i].port};
        memcpy(pk + 16, serv, 20);
        mdm_qrtr_packet(&qrtr, pk, sizeof(pk));
    }
    modem.mode = 1;
    modem.not_ready = 1;
    modem.card = 1;
    modem.app_state = 1;
    modem.searches = 2;
    modem.roaming_said = true;

    /* before the modem answered: OPEN is refused */
    w_send(1, 0, 0, NULL, 0);
    from_count = 0;
    CHECK(mbim_poll(p, &r) && from_count == 1 && get_le32(from_driver[0]) == 0x80000001u &&
          get_le32(from_driver[0] + 12) == 2);

    /* the start's last step: the device's number, the card; the radio stays as it is */
    read_device_id(p, &r);
    cell.modem = true;
    poll_modem(p, &r);
    CHECK(r.id_result == 0 && r.device_id_digits == 15 && r.uim_result == 0 && r.iccid_result == 0 &&
          r.iccid_digits == 19);
    CHECK(!cell.radio && cell.ready == MDM_READY_OFF && cell.reg == MDM_REG_DEREGISTERED && cell.rssi == 99 &&
          !cell.subscriber_id[0]);
    CHECK(modem.asked[2][0x2e] == 0 && modem.provisions == 0 && modem.asked[3][0x24] == 0 && modem.files == 1);

    /* OPEN, and what Windows asks first */
    w_send(1, 0, 0, NULL, 0);
    from_count = 0;
    CHECK(mbim_poll(p, &r) && from_count == 1 && get_le32(from_driver[0]) == 0x80000001u &&
          get_le32(from_driver[0] + 12) == 0);
    info = w_command(1, 0, NULL, 0, &status, &k);
    CHECK(status == 0 && w_text(info, k, 40, ID_DEVICE));
    info = w_command(2, 0, NULL, 0, &status, &k);
    CHECK(status == 0 && get_le32(info) == 0 && get_le32(info + 8) == 0 && w_text(info, k, 12, ID_CARD));
    info = w_command(3, 0, NULL, 0, &status, &k);
    CHECK(status == 0 && get_le32(info + 4) == 0);
    info = w_command(9, 0, NULL, 0, &status, &k);
    CHECK(status == 0 && get_le32(info + 4) == 1 &&
          modem.asked[3][0x24] == 0); /* (radio off: the network is not asked) */
    info = w_command(13, 0, NULL, 0, &status, &k);
    CHECK(status == 0 && w_text(info + 12, k - 12, 20, APN_MODEM) && get_le32(info + 12 + 28) == 0 &&
          get_le32(info + 12 + 36) == 0 && get_le32(info + 12 + 48) == 1);
    CHECK(!has(&cell, sizeof(cell), "profileuser") && !has(&cell, sizeof(cell), "profilepass") &&
          !has(&qrtr, sizeof(qrtr), "profilepass"));
    /* a connect now is refused without a request to the modem */
    k = connect_info(in8, 1, APN_WIN, "", "", 0);
    info = w_command(12, 1, in8, k, &status, &k);
    CHECK(status == 14 && modem.starts == 0);

    /* Windows turns the radio on: "not ready" once, then accepted */
    p32(in8, 1);
    info = w_command(3, 1, in8, 4, &status, &k);
    CHECK(status == 0 && get_le32(info + 4) == 1 && modem.mode == 0 && modem.asked[2][0x2e] == 2 &&
          r.online_tries == 2 && r.online_result == 0 && cell.radio && poll_at == 0 && radio_at != 0);
    /* the service loop's polls: the USIM made the subscription, read, the home network, searching, registered */
    polls(1);
    CHECK(modem.provisions == 1 && r.provision_result == 0);
    polls(1);
    CHECK(cell.ready == MDM_READY_INITIALIZED && r.imsi_result == 0 && r.imsi_digits == 15 && r.home_result == 0 &&
          r.home_id_digits == 5 && r.home_name_chars == 8);
    v = w_notified(2, &k);
    CHECK(v && get_le32(v) == 1 && w_text(v, k, 4, ID_SUB) && w_text(v, k, 12, ID_CARD));
    { /* the modem will not tell the home network: Windows' first question is answered from the card, at once */
        char id[7], name[21];
        uint32_t files = modem.files;
        memcpy(id, cell.home_id, sizeof(id));
        memcpy(name, cell.home_name, sizeof(name));
        memset(cell.home_id, 0, sizeof(cell.home_id));
        memset(cell.home_name, 0, sizeof(cell.home_name));
        home_tries = 0;
        fresh[MDM_REFRESH_HOME] = 0;
        modem.home_refused = true;
        info = w_command(6, 0, NULL, 0, &status, &k);
        CHECK(status == 0 && w_text(info, k, 0, "00101") && w_text(info, k, 12, "Card Net") &&
              modem.files == files + 2);
        info = w_command(6, 0, NULL, 0, &status, &k);
        CHECK(status == 0 && modem.files == files + 2);
        modem.home_refused = false;
        modem.files = files;
        home_tries = 1;
        memcpy(cell.home_id, id, sizeof(id));
        memcpy(cell.home_name, name, sizeof(name));
        CHECK(mdm_home_text((const uint8_t[4]){0, 0, 0, 3}, 4, "310410123456789", id, 7) == 6 && !strcmp(id, "310410"));
        CHECK(mdm_home_text((const uint8_t[4]){0, 0, 0, 0}, 4, "310410123456789", id, 7) == 0 &&
              mdm_home_text((const uint8_t[3]){0, 0, 0}, 3, "310410123456789", id, 7) == 0 &&
              mdm_home_text((const uint8_t[4]){0, 0, 0, 2}, 4, "", id, 7) == 0);
        CHECK(mdm_spn_text((const uint8_t[5]){1, 0x80, 0x4e, 0x2d, 0xff}, 5, name, 21) == 0 && name[0] == 0);
    }
    CHECK(cell.reg == MDM_REG_SEARCHING || cell.reg == MDM_REG_HOME);
    /* the signal is told as measured, also before (or without) a registration */
    v = w_notified(11, &k);
    CHECK(cell.rssi == 20 && (!v || get_le32(v) == 20) && mbim.told.rssi == 20);
    polls(3);
    CHECK(cell.reg == MDM_REG_HOME && cell.packet == MDM_PACKET_ATTACHED && cell.data_class == MDM_CLASS_LTE &&
          cell.rssi == 20 && !r.roaming);
    CHECK(r.rates_result == 0 && r.rate_up_kbps == 50000 && r.rate_down_kbps == 150000 && modem.asked[1][0x23] == 1);
    v = w_notified(9, &k);
    CHECK(v && get_le32(v + 4) == 3 && get_le32(v + 12) == 0x20 && w_text(v, k, 20, "00101") &&
          w_text(v, k, 28, NAME_NET));
    v = w_notified(10, &k);
    CHECK(v && get_le32(v + 4) == 2 && get_le32(v + 12) == 50000000 && get_le32(v + 20) == 150000000);
    CHECK(!w_notified(11, &k)); /* (told already, and the same) */
    info = w_command(6, 0, NULL, 0, &status, &k);
    CHECK(status == 0 && w_text(info, k, 0, "00101") && w_text(info, k, 12, NAME_NET) && get_le32(info + 8) == 0x11);
    CHECK(modem.provisions == 1 && modem.files == 2);

    /* the session: refused by the network with its cause, then accepted with what Windows named */
    k = connect_info(in8, 1, "wrong.test", "", "", 0);
    info = w_command(12, 1, in8, k, &status, &k);
    CHECK(status == 2 && get_le32(info + 4) == 3 && get_le32(info + 32) == 33 && link_calls == 0 &&
          r.format_result == 0 && r.data_iface == 4 && r.end_type == 6 && r.end_verbose == 33 && !data.up);
    k = connect_info(in8, 1, APN_WIN, "someone", "something", 2);
    info = w_command(12, 1, in8, k, &status, &k);
    CHECK(status == 0 && get_le32(info + 4) == 1 && get_le32(info + 12) == 1 && get_le32(info + 32) == 0 &&
          modem.starts == 2 && modem.session && modem.asked[0x1a][0x20] == 1);
    CHECK(link_calls == 1 && link_state == 1 && data.up && cell.activation == MDM_ACT_ACTIVATED &&
          r.settings_result == 0 && r.address_kind == 1 && r.dns_servers == 2 && r.mtu == 1430);
    v = t_get(modem.start_tlvs, modem.start_n, 0x14, &n);
    CHECK(v && n == 13 && memcmp(v, APN_WIN, 13) == 0);
    v = t_get(modem.start_tlvs, modem.start_n, 0x16, &n);
    CHECK(v && n == 1 && v[0] == 2);
    v = t_get(modem.start_tlvs, modem.start_n, 0x17, &n);
    CHECK(v && n == 7 && memcmp(v, "someone", 7) == 0);
    v = t_get(modem.start_tlvs, modem.start_n, 0x18, &n);
    CHECK(v && n == 9 && memcmp(v, "something", 9) == 0);
    v = t_get(modem.start_tlvs, modem.start_n, 0x19, &n);
    CHECK(v && n == 1 && v[0] == 4);
    v = w_notified(15, &k);
    CHECK(v && k == 80 && get_le32(v + 4) == 15 && get_le32(v + 60) == 30 && v[64] == 10 && v[67] == 41 &&
          v[71] == 42 && v[72] == 198 && get_le32(v + 52) == 1430);

    /* packets: Windows' IPv4 packet to the modem in a QMAP frame of our mux, one that is not IPv4 dropped; the modem's
       packet to Windows as it is */
    {
        uint8_t four[60], six[60], frame[4 + 80];
        memset(four, 0x11, sizeof(four));
        four[0] = 0x45;
        memset(six, 0x22, sizeof(six));
        six[0] = 0x60;
        memcpy(packets_in[pin_head % 8], four, 60);
        pin_n[pin_head++ % 8] = 60;
        memcpy(packets_in[pin_head % 8], six, 60);
        pin_n[pin_head++ % 8] = 60;
        CHECK(run_host_events());
        CHECK(modem.up_frames == 1 && modem.up_last_n == 64 && modem.up_last[0] == 0 &&
              modem.up_last[1] == MDM_DATA_MUX && modem.up_last[2] == 0 && modem.up_last[3] == 60 &&
              memcmp(modem.up_last + 4, four, 60) == 0);
        CHECK(net.from_host == 2 && net.not_ip4 == 1 && net.dropped == 0 && data.to_modem == 1 &&
              data.bytes_to_modem == 60);
        memset(frame, 0x33, sizeof(frame));
        frame[0] = 0;
        frame[1] = MDM_DATA_MUX;
        frame[2] = 0;
        frame[3] = 80;
        frame[4] = 0x45;
        mdm_receive(MDM_DATA_DL, frame, sizeof(frame));
        CHECK(run_host_events() && pout_count == 1 && pout_n == 80 && packet_out[0] == 0x45 && packet_out[79] == 0x33 &&
              data.bytes_from_modem == 80);
        info = w_command(20, 0, NULL, 0, &status, &k);
        CHECK(status == 0 && k == 48 && get_le32(info + 8) == 80 && get_le32(info + 16) == 1 &&
              get_le32(info + 24) == 60 && get_le32(info + 32) == 1);
    }

    /* the network ends the session: the adapter's link goes, Windows is told, the handle is given back */
    modem.session = false;
    polls(1);
    CHECK(r.session_lost == 1 && link_calls == 2 && link_state == 0 && !data.up && modem.stops == 1 &&
          cell.activation == MDM_ACT_DEACTIVATED);
    v = w_notified(12, &k);
    CHECK(v && get_le32(v + 4) == 3);
    v = w_notified(15, &k);
    CHECK(v && k == 60 && get_le32(v + 4) == 0);
    {
        uint8_t four[40];
        memset(four, 0x11, sizeof(four));
        four[0] = 0x45;
        memcpy(packets_in[pin_head % 8], four, 40);
        pin_n[pin_head++ % 8] = 40;
        CHECK(run_host_events() && modem.up_frames == 1 && net.dropped == 1); /* (no session: not sent) */
    }

    /* again with the modem's own access point; Windows turns the radio off: the session ends first */
    k = connect_info(in8, 1, "", "", "", 0);
    info = w_command(12, 1, in8, k, &status, &k);
    CHECK(status == 0 && modem.starts == 3 && modem.asked[0x1a][0x20] == 1 && modem.asked[1][0xa2] == 1 &&
          modem.asked[1][0x4d] == 1 && link_state == 1);
    CHECK(!t_get(modem.start_tlvs, modem.start_n, 0x14, &n) && !t_get(modem.start_tlvs, modem.start_n, 0x16, &n) &&
          !t_get(modem.start_tlvs, modem.start_n, 0x17, &n) && modem.start_n == 4);
    p32(in8, 0);
    info = w_command(3, 1, in8, 4, &status, &k);
    CHECK(status == 0 && get_le32(info + 4) == 0 && modem.mode == 1 && modem.stops == 2 && link_state == 0 &&
          !cell.radio && cell.reg == MDM_REG_DEREGISTERED && cell.packet == MDM_PACKET_DETACHED);
    CHECK(w_notified(12, &k) && w_notified(9, &k) && w_notified(10, &k));
    /* and on again: registered at once this time; a session; Windows ends it */
    p32(in8, 1);
    info = w_command(3, 1, in8, 4, &status, &k);
    CHECK(status == 0 && modem.mode == 0);
    polls(2);
    CHECK(cell.reg == MDM_REG_HOME && modem.provisions == 1);
    { /* the switch off: Windows sees a radio that is off and no
           network, the modem stays online and a message can go; airplane mode: really off, and back when it ends */
        uint32_t stops = modem.stops;
        struct mdm_mbim before = mbim;
        host_platform.airplane = w_airplane;
        k = connect_info(in8, 1, APN_WIN, "", "", 0);
        info = w_command(12, 1, in8, k, &status, &k);
        CHECK(status == 0 && link_state == 1);
        p32(in8, 0);
        info = w_command(3, 1, in8, 4, &status, &k);
        CHECK(status == 0 && get_le32(info + 4) == 0 && modem.mode == 0 && modem.stops == stops + 1 &&
              link_state == 0 && cell.radio && cell.data_off);
        polls(3);
        CHECK(cell.radio && r.registration == 1 && cell.reg == MDM_REG_DEREGISTERED &&
              cell.packet == MDM_PACKET_DETACHED && cell.rssi == 99 && !cell.serving_id[0] && cell.sms_road);
        k = connect_info(in8, 1, APN_WIN, "", "", 0);
        info = w_command(12, 1, in8, k, &status, &k);
        CHECK(status != 0 && link_state == 0);
        radio_step(p, &r);
        airplane_on = true;
        radio_step(p, &r);
        CHECK(modem.mode == 0 && cell.data_off); /* (every 3 s) */
        radio_step_at = 0;
        radio_step(p, &r);
        CHECK(modem.mode == 1 && !cell.radio);
        polls(2);
        CHECK(!cell.sms_road);
        airplane_on = false;
        radio_step_at = 0;
        radio_step(p, &r);
        CHECK(modem.mode == 0 && cell.radio && cell.data_off);
        polls(2);
        CHECK(cell.reg == MDM_REG_DEREGISTERED && cell.sms_road);
        p32(in8, 1);
        info = w_command(3, 1, in8, 4, &status, &k);
        CHECK(status == 0 && get_le32(info + 4) == 1 && !cell.data_off);
        /* a start with the switch off, where Windows never asks: online by itself, shown as off */
        modem.mode = 1;
        cell.radio = false;
        switch_known = false;
        radio_step_at = 0;
        radio_step(p, &r);
        CHECK(modem.mode == 0 && cell.radio && cell.data_off && !switch_known);
        /* the switch on and airplane mode set (Windows allows it): not touched */
        info = w_command(3, 1, in8, 4, &status, &k);
        airplane_on = true;
        radio_step_at = 0;
        radio_step(p, &r);
        CHECK(status == 0 && modem.mode == 0 && !cell.data_off);
        host_platform.airplane = NULL;
        while (mdm_mbim_notify(&mbim, from_driver[0], sizeof(from_driver[0])))
            ;
        polls(2);
        CHECK(cell.reg == MDM_REG_HOME);
        modem.starts--;
        modem.stops = stops;
        mbim.connects = before.connects;
        mbim.radio_sets = before.radio_sets;
        mbim.disconnects = before.disconnects;
        printf("ok the switch ends the data only\n");
    }
    k = connect_info(in8, 1, APN_WIN, "", "", 0);
    info = w_command(12, 1, in8, k, &status, &k);
    CHECK(status == 0 && link_state == 1);
    k = connect_info(in8, 0, "", "", "", 0);
    info = w_command(12, 1, in8, k, &status, &k);
    CHECK(status == 0 && get_le32(info + 4) == 3 && modem.stops == 3 && link_state == 0 && r.stop_result == 0);

    /* a network that does not say whether it is the card's own: told apart by its code */
    modem.roaming_said = false;
    polls(1);
    CHECK(cell.reg == MDM_REG_HOME && !r.roaming);

    /* the card wants its PIN: Windows is told; what Windows sends as a PIN reaches no one */
    modem.app_state = 2;
    modem.bound = false;
    polls(1);
    CHECK(cell.ready == MDM_READY_LOCKED && cell.pin == 1);
    v = w_notified(2, &k);
    CHECK(v && get_le32(v) == 6 && get_le32(v + 8) == 0);
    {
        uint32_t uim = 0, before;
        for (unsigned i = 0; i < 0x100; i++)
            uim += modem.asked[11][i];
        before = uim;
        memset(in8, 0, 64);
        p32(in8, 2);
        k = put_text(in8, 8, 24, "0000");
        info = w_command(4, 1, in8, k, &status, &k);
        CHECK(status == 9);
        uim = 0;
        for (unsigned i = 0; i < 0x100; i++)
            uim += modem.asked[11][i];
        CHECK(uim == before); /* (not one request to the card) */
    }

    /* the card is taken out: what was read from it is gone */
    modem.card = 0;
    polls(1);
    CHECK(cell.ready == MDM_READY_NO_SIM && !cell.iccid[0] && !cell.subscriber_id[0] && !cell.home_id[0] &&
          !cell.home_name[0]);
    v = w_notified(2, &k);
    CHECK(v && get_le32(v) == 2 && k == 28);
    /* and put back, ready: read again */
    modem.card = 1;
    modem.app_state = 1;
    polls(3);
    CHECK(cell.ready == MDM_READY_INITIALIZED && modem.provisions == 2 && modem.files == 4 && r.provision_tries == 1);

    /* the counts and lengths for the result; the identifiers are in neither the result nor the log */
    fill_result(&r, &dev, NULL);
    if (argc > 1)
        printf(
            "opens %u open %u commands %u radio_sets %u radio_on %u connects %u disconnects %u ready %u reg %u packet %u class %#x rssi %u "
            "serving %u/%u profile %u/%u net %u/%u/%u in %u out %u apn %u\n",
            r.mbim_opens, r.mbim_open, r.mbim_commands, r.radio_sets, r.radio_on, r.connects, r.disconnects,
            r.ready_state, r.register_state, r.packet_state, r.data_class, r.rssi_code, r.serving_id_digits,
            r.serving_name_chars, r.profile_result, r.profile_apn_chars, r.net_from_host, r.net_not_ip4, r.net_dropped,
            r.mbim_in, r.mbim_out, r.apn_chars);
    CHECK(r.mbim_opens == 2 && r.mbim_open == 1 && r.mbim_commands >= 15 && r.radio_sets == 3 && r.radio_on == 1 &&
          r.connects == 5 && r.disconnects == 1 && r.ready_state == 1 && r.register_state == 3 && r.packet_state == 2 &&
          r.data_class == 0x20 && r.rssi_code == 20 && r.serving_id_digits == 5 && r.serving_name_chars == 8 &&
          r.profile_result == 0 && r.profile_apn_chars == 12 && r.net_from_host == 3 && r.net_not_ip4 == 1 &&
          r.net_dropped == 1 && r.mbim_in == r.mbim_commands + 2 + 0 && r.mbim_out >= r.mbim_in && r.apn_chars == 13);
    /* the call test: nothing is asked while the switch is off; an incoming call is seen, answered, ended;
       the IMS state is read; the caller's number (in the list and in the IMS answer) reaches nothing */
    CHECK(modem.asked[9][0x2f] == 0 && modem.asked[0x21][0x20] == 0);
    CHECK(voice_list(p) && calls_n == 0 && !voice_list(p));
    modem.call_state = 2;
    CHECK(voice_list(p) && calls_n == 1 && calls[0].id == 5 && calls[0].state == 2 && calls[0].direction == 2 &&
          calls[0].network == 4);
    voice_act(p, 3 - 1);
    CHECK(modem.call_state == 3 && voice_list(p) && calls[0].state == 3 && !voice_list(p));
    voice_act(p, 2); /* (nothing rings: nothing is asked) */
    CHECK(modem.asked[9][0x22] == 1);
    voice_act(p, 3);
    CHECK(modem.call_state == 0 && modem.asked[9][0x21] == 1 && voice_list(p) && calls_n == 0);
    /* IMS. Before its network: bound to the subscription first, not registered, calls by fallback. Our IMS
       data service was announced at the modem's first datagram. The modem's IMS asks for its network: answered with
       the PDP's number, its sequence number and its word; the profile it named is started on the second client on
       mux 3; the indication carries the address and the same word. Then IMS says registered. A second look says
       nothing new. The access point's name, the address and the network's identifier reach no record. */
    CHECK(modem.dcm_announced == 2 && modem.asked[0x21][0x33] == 0);
    CHECK(ims_state(p) && modem.ims_bound && modem.asked[0x21][0x33] == 1 && ims_registration == 0 &&
          has(said, said_n, "ims: bound to the primary subscription: result 0 error 0") &&
          has(said, said_n, "ims 0x20: result 0 error 0 12=0; 0x21: result 0 error 0 11=0") &&
          has(said, said_n, "voice on LTE 1, IMS voice 1, voice domain 3") && !ims_state(p) &&
          modem.asked[0x21][0x33] == 1);
    {
        static const uint8_t ask[] = {0,    0x34, 0x12, 0x20, 0,   49,  0,    0x01, 28,   0,    11,   'i', 'm', 's',
                                      'a',  'p',  'n',  '.',  't', 'e', 's',  't',  0,    0,    0,    0,   2,   0,
                                      0,    0,    0,    0,    0,   0,   2,    0,    0,    0,    0x10, 4,   0,   0x09,
                                      0x03, 0,    0,    0x12, 4,   0,   0x01, 0x00, 0xcd, 0xab, 0x13, 1,   0,   1};
        static const uint8_t want_answer[] = {2,    0x34, 0x12, 0x20, 0, 25, 0,    0x02, 4,    0,   0,
                                              0,    0,    0,    0x10, 1, 0,  0x14, 0x11, 4,    0,   0x09,
                                              0x03, 0,    0,    0x12, 4, 0,  0x01, 0x00, 0xcd, 0xab};
        static const uint8_t want_ind[] = {4,   0,   0,   0x20, 0,   44,   0,  0x01, 1,    0,    0x14, 0x02, 4,
                                           0,   0,   0,   0,    0,   0x10, 4,  0,    0x09, 0x03, 0,    0,    0x11,
                                           16,  0,   0,   0,    0,   0,    11, '1',  '0',  '.',  '9',  '9',  '.',
                                           '8', '8', '.', '7',  '7', 0x12, 4,  0,    0x01, 0x00, 0xcd, 0xab};
        static const uint8_t other[] = {0, 0x35, 0x12, 0x2e, 0, 0, 0},
                             want_other[] = {2, 0x35, 0x12, 0x2e, 0, 14, 0,    0x02, 4, 0, 0,
                                             0, 0,    0,    0x10, 4, 0,  0x5f, 0,    0, 0};
        static const uint8_t drop[] = {0, 0x36, 0x12, 0x21, 0, 0, 0},
                             want_drop[] = {2, 0x36, 0x12, 0x21, 0, 11, 0, 0x02, 4, 0, 0, 0, 0, 0, 0x10, 1, 0, 0x14};
        uint8_t pk[16 + 64] = {3, 1, 0, 0, sizeof(ask), 0, 0, 0, 3, 0, IMS_PORT, 0, 1, 0, 0x06, 0x40};
        uint32_t before = modem.asked[1][0x20];
        CHECK(sizeof(ask) == 7 + 49 && sizeof(want_ind) == 7 + 44);
        memcpy(pk + 16, ask, sizeof(ask));
        mdm_qrtr_packet(&qrtr, pk, 16 + ((sizeof(ask) + 3) & ~3u));
        CHECK(modem.dcm_count == 1 && modem.dcm_n[0] == sizeof(want_answer) &&
              memcmp(modem.dcm_got[0], want_answer, sizeof(want_answer)) == 0);
        CHECK(dcm.activate && !dcm.address && dcm.profile == 2 && dcm.family == 0 && dcm.sequence == 0x309 &&
              dcm.word12 == 0xabcd0001u && dcm.node == 3 && dcm.port == IMS_PORT && modem.ims_starts == 0);
        ims_network(p, &r, &ims_start); /* (the start's answer is not waited for; another request may go in between) */
        CHECK(ims_start.on && modem.dcm_count == 1 && qrtr.client == MDM_QRTR_CLIENT);
        for (int turn = 0; turn < 50 && !ims_wait(p, &ims_start); turn++)
            run_host_events();
        CHECK(!ims_start.on && !ims_wait(p, &ims_start) && !qrtr.later.waiting);
        CHECK(!dcm.activate && modem.ims_starts == 1 && modem.asked[1][0x20] == before + 1 &&
              qrtr.client == MDM_QRTR_CLIENT);
        CHECK(modem.dcm_count == 2 && modem.dcm_n[1] == sizeof(want_ind) &&
              memcmp(modem.dcm_got[1], want_ind, sizeof(want_ind)) == 0);
        CHECK(has(said, said_n, "an access point name of 11 letters, type 0, technology 2, IPv4, profile 2") &&
              has(said, said_n, "start of profile 2 0/0 (handle given), settings 0/0: an address of 11 letters"));
        CHECK(ims_state(p) && ims_registration == 2 &&
              has(said, said_n, "ims 0x20: result 0 error 0 12=2; 0x21: result 0 error 0 11=2") &&
              has(said, said_n, "voice on LTE 1, IMS voice 1, voice domain 1") && !ims_state(p));
        /* its other requests: answered; the network given up: answered at once */
        pk[4] = sizeof(other);
        memcpy(pk + 16, other, sizeof(other));
        mdm_qrtr_packet(&qrtr, pk, 16 + ((sizeof(other) + 3) & ~3u));
        pk[4] = sizeof(drop);
        memcpy(pk + 16, drop, sizeof(drop));
        mdm_qrtr_packet(&qrtr, pk, 16 + ((sizeof(drop) + 3) & ~3u));
        CHECK(modem.dcm_count == 4 && modem.dcm_n[2] == sizeof(want_other) &&
              memcmp(modem.dcm_got[2], want_other, sizeof(want_other)) == 0 && modem.dcm_n[3] == sizeof(want_drop) &&
              memcmp(modem.dcm_got[3], want_drop, sizeof(want_drop)) == 0 && !dcm.activate && dcm.close &&
              modem.ims_up);
        CHECK(!has(qrtr.reply, sizeof(qrtr.reply), "00101") && !has(qrtr.reply, sizeof(qrtr.reply), ID_CALLER) &&
              data.other_mux == 0);
        /* a start the modem refuses: the indication says failed ("call failed", 14) and carries no address */
        {
            static const uint8_t want_failed[] = {4,    0, 0, 0x20, 0, 25, 0,    0x01, 1,    0,   0x14,
                                                  0x02, 4, 0, 1,    0, 14, 0,    0x10, 4,    0,   0x09,
                                                  0x03, 0, 0, 0x12, 4, 0,  0x01, 0x00, 0xcd, 0xab};
            static const uint8_t want_closed[] = {4,    0, 0, 0x20, 0, 25, 0,    0x01, 1,    0,   0x14,
                                                  0x02, 4, 0, 0,    0, 13, 0,    0x10, 4,    0,   0x09,
                                                  0x03, 0, 0, 0x12, 4, 0,  0x01, 0x00, 0xcd, 0xab};
            /* then ended with its handle, and the modem told: no address, result 0, error 13, its number and word */
            uint32_t stops = modem.stops;
            ims_close(p, &ims_start);
            CHECK(!dcm.close && !ims_start.handle && modem.ims_stops == 1 && !modem.ims_up && modem.stops == stops &&
                  qrtr.client == MDM_QRTR_CLIENT);
            CHECK(modem.dcm_count == 5 && modem.dcm_n[4] == sizeof(want_closed) &&
                  memcmp(modem.dcm_got[4], want_closed, sizeof(want_closed)) == 0 && dcm.text[0] == 0 &&
                  has(said, said_n, "dcm: the IMS network ended: stop 0/0; told: 0"));
            modem.dcm_count = 4;
            /* given up again with nothing to stop: told all the same */
            dcm.close = true;
            ims_close(p, &ims_start);
            CHECK(modem.ims_stops == 1 && modem.dcm_count == 5 &&
                  memcmp(modem.dcm_got[4], want_closed, sizeof(want_closed)) == 0 &&
                  has(said, said_n, "nothing to stop 0/0; told: 0"));
            modem.dcm_count = 4;
            /* given up while its start is on its way: no address told; then ended, and only the end told */
            pk[4] = sizeof(ask);
            memcpy(pk + 16, ask, sizeof(ask));
            mdm_qrtr_packet(&qrtr, pk, 16 + ((sizeof(ask) + 3) & ~3u));
            ims_network(p, &r, &ims_start);
            CHECK(ims_start.on && modem.dcm_count == 5);
            pk[4] = sizeof(drop);
            memcpy(pk + 16, drop, sizeof(drop));
            mdm_qrtr_packet(&qrtr, pk, 16 + ((sizeof(drop) + 3) & ~3u));
            CHECK(modem.dcm_count == 6 && dcm.close && !dcm.activate);
            for (int turn = 0; turn < 50 && !ims_wait(p, &ims_start); turn++)
                run_host_events();
            CHECK(!ims_start.on && ims_start.handle == 0x77000001u && modem.dcm_count == 6 && dcm.close);
            ims_close(p, &ims_start);
            CHECK(modem.ims_stops == 2 && !modem.ims_up && modem.dcm_count == 7 &&
                  memcmp(modem.dcm_got[6], want_closed, sizeof(want_closed)) == 0);
            modem.dcm_count = 4;
            modem.ims_refuse = true;
            pk[4] = sizeof(ask);
            memcpy(pk + 16, ask, sizeof(ask));
            mdm_qrtr_packet(&qrtr, pk, 16 + ((sizeof(ask) + 3) & ~3u));
            CHECK(modem.dcm_count == 5 && dcm.activate);
            ims_network(p, &r, &ims_start);
            for (int turn = 0; turn < 50 && !ims_wait(p, &ims_start); turn++)
                run_host_events();
            CHECK(modem.dcm_count == 6 && modem.dcm_n[5] == sizeof(want_failed) &&
                  memcmp(modem.dcm_got[5], want_failed, sizeof(want_failed)) == 0 && dcm.text[0] == 0 &&
                  has(said, said_n, "start of profile 2 1/14 (handle none), settings 1/15: an address of 0 letters"));
            modem.ims_refuse = false;
        }
        /* over Wi-Fi the modem's IMS asks for IPv6 (family 1): the indication carries that address */
        {
            static const uint8_t want_six[] = {4,   0,    0,   0x20, 0,   53,   0,    0x01, 1,    0,    0x14, 0x02,
                                               4,   0,    0,   0,    0,   0,    0x10, 4,    0,    0x09, 0x03, 0,
                                               0,   0x11, 25,  0,    1,   0,    0,    0,    20,   '2',  '0',  '0',
                                               '1', ':',  'd', 'b',  '8', ':',  '7',  ':',  ':',  'a',  ':',  '8',
                                               '0', ':',  '9', '9',  'f', 0x12, 4,    0,    0x01, 0x00, 0xcd, 0xab};
            uint8_t a[16];
            char want[64];
            CHECK(sizeof(want_six) == 7 + 53);
            modem.ims_six = true;
            pk[4] = sizeof(ask);
            memcpy(pk + 16, ask, sizeof(ask));
            pk[16 + 7 + 3 + 1 + 11 + 8] = 1; /* the family */
            mdm_qrtr_packet(&qrtr, pk, 16 + ((sizeof(ask) + 3) & ~3u));
            CHECK(modem.dcm_count == 7 && dcm.activate && dcm.family == 1);
            ims_network(p, &r, &ims_start);
            for (int turn = 0; turn < 50 && !ims_wait(p, &ims_start); turn++)
                run_host_events();
            CHECK(modem.dcm_count == 8 && modem.dcm_n[7] == sizeof(want_six) &&
                  memcmp(modem.dcm_got[7], want_six, sizeof(want_six)) == 0 &&
                  has(said, said_n,
                      "family 6 0/0, start of profile 2 0/0 (handle given), settings 0/0: an address of 20 letters"));
            CHECK(!has(said, said_n, "2001:db8"));
            modem.ims_six = false;
            /* the text is the one the C library writes, whatever groups are zero */
            for (uint32_t i = 0; i < 65536; i++) {
                for (uint32_t g = 0; g < 8; g++) {
                    uint32_t word = i >> (2 * g) & 3; /* 0 and 1: nothing; 2: a short group; 3: a long one */
                    a[2 * g] = word == 3 ? 0xfe : 0;
                    a[2 * g + 1] = word == 3 ? 0x80 : word == 2 ? (uint8_t)(0x0a + g) : 0;
                }
                if (!(i & 0x0fff)) /* (the old forms with an IPv4 address inside are not written so here) */
                    continue;
                CHECK(inet_ntop(AF_INET6, a, want, sizeof(want)));
                mdm_dcm_ipv6(&dcm, a);
                if (strchr(want, '.') == NULL)
                    CHECK(strcmp(dcm.text, want) == 0);
            }
            memset(a, 0xff, 16);
            mdm_dcm_ipv6(&dcm, a);
            CHECK(strlen(dcm.text) == 39 && strlen(dcm.text) < sizeof(dcm.text));
            memset(dcm.text, 0, sizeof(dcm.text));
        }
        /* a packet of the IMS network's mux is the modem's own: counted, never handed to Windows */
        {
            static const uint8_t frame[8] = {0, MDM_IMS_MUX, 0, 4, 0x45, 0, 0, 0};
            uint32_t given = pout_count;
            mdm_data_packet(&data, frame, sizeof(frame));
            CHECK(data.other_mux == 1 && pout_count == given);
        }
    }
    /* ---- messages, dialling, call events, the DSP's road ---- */
    {
        static const uint8_t sms_id[16] = {0x53, 0x3f, 0xbe, 0xeb, 0x14, 0xfe, 0x44, 0x67,
                                           0x9f, 0x90, 0x33, 0xa2, 0x23, 0xe5, 0x6c, 0x3f};
        static const uint8_t tpdu[] = {0x04, 0x0a, 0x81, 0x55, 0x05, 0x10, 0x10, 0x32, 0x00, 0x00, 0x62, 0x21, 0x32,
                                       0x10, 0x00, 0x00, 0x00, 0x08, 'M',  'S',  'G',  'B',  'O',  'D',  'Y',  '1'};
        static uint8_t pk[16 + 7 + 3 + 8 + 64];
        uint8_t rq[64 + 12];
        uint32_t size, at;
        memset(&sms, 0, sizeof(sms));
        mbim.sms = &sms;
        /* the modem is asked once to tell of arrivals and of call events */
        CHECK(!sms.ready && !voice_events);
        events_setup(p);
        events_setup(p);
        CHECK(sms.ready && voice_events && modem.told_arrivals && modem.told_calls && modem.told_ussd &&
              modem.asked[5][0x01] == 1 && modem.asked[9][0x03] == 2);
        from_count = 0;
        CHECK(mbim_poll(p, &r) && (info = w_notified(1, &k)) && k == 24 && get_le32(info) == 1 &&
              memcmp(from_driver[0] + 20, sms_id, 16) == 0);
        /* a message handed over by the network (transaction 0x11223344, to be acknowledged): kept with an empty
           service-centre field, acknowledged, Windows told its place, reads it there */
        memset(pk, 0, sizeof(pk));
        size = 7 + 3 + 8 + sizeof(tpdu);
        pk[0] = 3;
        pk[1] = 1;
        p32(pk + 4, size);
        pk[8] = 3;
        pk[10] = 0x35;
        pk[12] = 1;
        pk[15] = 0x40;
        pk[16] = 4;
        pk[17] = 9;
        pk[19] = 0x01;
        pk[21] = (uint8_t)(3 + 8 + sizeof(tpdu));
        pk[23] = 0x11;
        pk[24] = (uint8_t)(8 + sizeof(tpdu));
        pk[26] = 0;
        p32(pk + 27, 0x11223344);
        pk[31] = 6;
        pk[32] = sizeof(tpdu);
        memcpy(pk + 34, tpdu, sizeof(tpdu));
        mdm_qrtr_packet(&qrtr, pk, 16 + ((size + 3) & ~3u));
        CHECK(events_take(p) && !events_take(p));
        CHECK(sms.slot[0].status == MDM_SMS_NEW && sms.slot[0].length == sizeof(tpdu) + 1 && sms.slot[0].pdu[0] == 0 &&
              memcmp(sms.slot[0].pdu + 1, tpdu, sizeof(tpdu)) == 0 && sms.in == 1);
        CHECK(modem.ack_n == 1 && memcmp(modem.ack, "\x44\x33\x22\x11\x01\x01", 6) == 0);
        CHECK(!has(qrtr.event, sizeof(qrtr.event), "MSGBODY1") && !has(qrtr.reply, sizeof(qrtr.reply), "MSGBODY1"));
        from_count = 0;
        CHECK(mbim_poll(p, &r) && (info = w_notified(5, &k)) && k == 8 && get_le32(info) == 2 &&
              get_le32(info + 4) == 1);
        p32(rq, 0);
        p32(rq + 4, 1);
        p32(rq + 8, 1);
        from_count = 0;
        w_send(3, 2, 0, rq, 12);
        memcpy(to_driver[(to_head - 1) % 8] + 20, sms_id, 16);
        CHECK(mbim_poll(p, &r) && from_count == 1 && get_le32(from_driver[0] + 40) == 0 &&
              get_le32(from_driver[0] + 48 + 4) == 1);
        at = 48 + get_le32(from_driver[0] + 48 + 8);
        CHECK(get_le32(from_driver[0] + at) == 1 && get_le32(from_driver[0] + at + 12) == sizeof(tpdu) + 1 &&
              from_driver[0][at + 16] == 0 && memcmp(from_driver[0] + at + 17, tpdu, sizeof(tpdu)) == 0);
        /* the same with no room (all places hold messages Windows has not read): not kept, and then not acknowledged
         * either */
        for (uint32_t i = 0; i < MDM_SMS_SLOTS; i++)
            sms.slot[i].status = MDM_SMS_NEW;
        mdm_qrtr_packet(&qrtr, pk, 16 + ((size + 3) & ~3u));
        CHECK(events_take(p) && modem.ack_n == 1 && sms.no_room == 1 &&
              has(said, said_n, "NOT kept, slot 0, acknowledgement withheld"));
        memset(sms.slot, 0, sizeof(sms.slot));
        /* one the network does not want acknowledged, one in another format, one cut short */
        pk[26] = 1;
        mdm_qrtr_packet(&qrtr, pk, 16 + ((size + 3) & ~3u));
        CHECK(events_take(p) && modem.ack_n == 1 && sms.slot[0].status == MDM_SMS_NEW && sms.in == 2);
        pk[26] = 0;
        pk[31] = 0;
        mdm_qrtr_packet(&qrtr, pk, 16 + ((size + 3) & ~3u));
        CHECK(events_take(p) && modem.ack_n == 1 && sms.slot[1].status == MDM_SMS_FREE);
        pk[31] = 6;
        pk[32] = sizeof(tpdu) + 9;
        mdm_qrtr_packet(&qrtr, pk, 16 + ((size + 3) & ~3u));
        CHECK(events_take(p) && modem.ack_n == 1 && sms.slot[1].status == MDM_SMS_FREE);
        /* a message the modem stored (storage 1, place 7): read from there with its own service-centre field */
        memcpy(modem.sms_stored, "\x01\x80", 2);
        memcpy(modem.sms_stored + 2, tpdu, sizeof(tpdu));
        modem.sms_stored_n = 2 + sizeof(tpdu);
        size = 7 + 3 + 5;
        p32(pk + 4, size);
        pk[21] = 8;
        pk[23] = 0x10;
        pk[24] = 5;
        pk[26] = 1;
        p32(pk + 27, 7);
        mdm_qrtr_packet(&qrtr, pk, 16 + ((size + 3) & ~3u));
        CHECK(events_take(p) && modem.asked[5][0x22] == 1 && sms.slot[1].status == MDM_SMS_NEW &&
              sms.slot[1].length == 2 + sizeof(tpdu) && sms.slot[1].pdu[0] == 1 &&
              memcmp(sms.slot[1].pdu + 2, tpdu, sizeof(tpdu)) == 0);
        CHECK(!has(qrtr.reply, sizeof(qrtr.reply), "MSGBODY1"));
        /* both in one indication, and the stored one's answer says more octets than it has: the first is kept, the
           other is not, and nothing behind the answer is read as its time */
        {
            uint32_t arrivals = phone.arrivals;
            memset(pk + 23, 0, sizeof(pk) - 23);
            size = 7 + 3 + 8 + sizeof(tpdu) + 3 + 5;
            p32(pk + 4, size);
            pk[21] = (uint8_t)(size - 7);
            pk[23] = 0x11;
            pk[24] = (uint8_t)(8 + sizeof(tpdu));
            pk[26] = 1;
            pk[31] = 6;
            pk[32] = sizeof(tpdu);
            memcpy(pk + 34, tpdu, sizeof(tpdu));
            pk[34 + sizeof(tpdu)] = 0x10;
            pk[35 + sizeof(tpdu)] = 5;
            pk[37 + sizeof(tpdu)] = 1;
            p32(pk + 38 + sizeof(tpdu), 7);
            modem.sms_stored_n = 0;
            modem.sms_claims = sizeof(tpdu);
            mdm_qrtr_packet(&qrtr, pk, 16 + ((size + 3) & ~3u));
            CHECK(events_take(p) && modem.asked[5][0x22] == 2 && sms.slot[2].status == MDM_SMS_NEW &&
                  sms.slot[3].status == MDM_SMS_FREE && phone.arrivals == arrivals + 1 &&
                  has(said, said_n, "a stored message (storage 1) read: result 0 error 0, 26 octets, NOT kept"));
            modem.sms_claims = 0;
            memset(&sms.slot[2], 0, sizeof(sms.slot[2]));
            sms.in--;
        }
        /* a message from Windows: format 6 and its octets as given; the network's reference back; a refusal */
        p32(rq, 0);
        p32(rq + 4, 8);
        p32(rq + 8, 1 + sizeof(tpdu));
        rq[12] = 0;
        memcpy(rq + 13, tpdu, sizeof(tpdu));
        from_count = 0;
        w_send(3, 3, 1, rq, 12 + 1 + sizeof(tpdu));
        memcpy(to_driver[(to_head - 1) % 8] + 20, sms_id, 16);
        CHECK(mbim_poll(p, &r) && get_le32(from_driver[0] + 40) == 0 && get_le32(from_driver[0] + 44) == 4 &&
              get_le32(from_driver[0] + 48) == 0x2a);
        CHECK(modem.sms_sent_n == 1 + sizeof(tpdu) && modem.sms_sent[0] == 0 &&
              memcmp(modem.sms_sent + 1, tpdu, sizeof(tpdu)) == 0 && sms.out == 1);
        modem.sms_refuse = 0x38;
        from_count = 0;
        w_send(3, 3, 1, rq, 12 + 1 + sizeof(tpdu));
        memcpy(to_driver[(to_head - 1) % 8] + 20, sms_id, 16);
        CHECK(mbim_poll(p, &r) && get_le32(from_driver[0] + 40) == 2 && sms.unsent == 1 &&
              has(said, said_n, "from Windows, by the cellular network: result 1 error 56"));
        modem.sms_refuse = 0;
        /* no cellular network, IMS on Wi-Fi: sent by IMS, and one that came by IMS acknowledged by it */
        {
            uint32_t reg = cell.reg, acks = modem.ack_n;
            bool up = modem.ims_up;
            cell.reg = MDM_REG_DENIED;
            cell.sms_road = false;
            from_count = 0;
            w_send(3, 3, 1, rq, 12 + 1 + sizeof(tpdu));
            memcpy(to_driver[(to_head - 1) % 8] + 20, sms_id, 16);
            CHECK(mbim_poll(p, &r) && get_le32(from_driver[0] + 40) == 7 &&
                  sms.unsent == 1); /* (without IMS: not registered) */
            modem.ims_up = modem.sms_on_ims = true;
            ims_state(p);
            CHECK(cell.sms_ims);
            from_count = 0;
            w_send(3, 3, 1, rq, 12 + 1 + sizeof(tpdu));
            memcpy(to_driver[(to_head - 1) % 8] + 20, sms_id, 16);
            CHECK(mbim_poll(p, &r) && get_le32(from_driver[0] + 40) == 0 && sms.out == 2 &&
                  has(said, said_n, "by IMS over Wi-Fi: result 0 error 0"));
            memset(sms.slot, 0, sizeof(sms.slot));
            size = 7 + 3 + 8 + sizeof(tpdu) + 4;
            p32(pk + 4, size);
            pk[21] = (uint8_t)(3 + 8 + sizeof(tpdu) + 4);
            pk[23] = 0x11;
            pk[24] = (uint8_t)(8 + sizeof(tpdu));
            pk[26] = 0;
            p32(pk + 27, 0x11223344);
            pk[31] = 6;
            pk[32] = sizeof(tpdu);
            pk[33] = 0;
            memcpy(pk + 34, tpdu, sizeof(tpdu));
            memcpy(pk + 34 + sizeof(tpdu), "\x16\x01\x00\x01", 4);
            mdm_qrtr_packet(&qrtr, pk, 16 + ((size + 3) & ~3u));
            CHECK(events_take(p) && sms.slot[0].status == MDM_SMS_NEW && modem.ack_n == acks + 1 &&
                  has(said, said_n, "(format 6, by IMS): kept"));
            modem.sms_on_ims = false;
            ims_state(p);
            CHECK(!cell.sms_ims);
            modem.ims_up = up;
            ims_state(p);
            cell.reg = reg;
        }
        CHECK(!has(said, said_n, "MSGBODY1") && !has(&r, sizeof(r), "MSGBODY1"));
        memset(&sms, 0, sizeof(sms));
        sms.ready = true;
    }
    {
        /* the phone device: what a program asks, and what it is told */
        static uint8_t pk2[16 + 7 + 3 + 8 + 4];
        uint32_t size = 7 + 3 + 8;
        calls_said[0] = 0;
        host_platform.phone_take = w_phone_take;
        host_platform.phone_tell = w_phone_tell;
        /* numbers that are not dialled: the modem never sees them */
        phone_ask(MDM_PHONE_DIAL, "112");
        phone_step(p);
        CHECK(phone.dial == MDM_DIAL_BAD && modem.asked[9][0x20] == 0);
        phone_ask(MDM_PHONE_DIAL, "911");
        phone_step(p);
        phone_ask(MDM_PHONE_DIAL, "#31#112");
        phone_step(p);
        phone_ask(MDM_PHONE_DIAL, "*21*5550100#");
        phone_step(p);
        CHECK(phone.dial == MDM_DIAL_BAD && modem.asked[9][0x20] == 0 && modem.dialled[0] == 0);
        { /* USSD: a code out, the network's menu in (all its forms, longer than an event used to hold), an answer
               back, the last word; a refusal; its end wipes the text; a code the driver does not send */
            static uint8_t words[1400];
            uint32_t n2 = 0;
            host_platform.ussd_take = w_ussd_take;
            host_platform.ussd_tell = w_ussd_tell;
            ussd_ask(MDM_USSD_SEND, "*100");
            ussd_step(p);
            CHECK(told_ussd.state == MDM_USSD_BAD && modem.asked[9][0x43] == 0);
            ussd_ask(MDM_USSD_ANSWER, "1");
            ussd_step(p);
            CHECK(told_ussd.state == MDM_USSD_BAD && modem.asked[9][0x3b] == 0);
            ussd_ask(MDM_USSD_SEND, "*100#");
            ussd_step(p);
            CHECK(modem.told_ussd && told_ussd.state == MDM_USSD_WAITING && strcmp(modem.ussd, "*100#") == 0 &&
                  told_ussd.length == 0);
            words[0] = 0x10;
            words[1] = 2;
            n2 = 5;
            voice_says(0x43, words, n2); /* (taken: nothing to show yet) */
            CHECK(events_take(p) && told_ussd.state == MDM_USSD_WAITING);
            memset(words, 0, sizeof(words));
            words[0] = 0x01;
            words[1] = 1;
            words[3] = 2;
            words[4] = 0x10;
            words[5] = 2 + 180;
            words[7] = 1;
            words[8] = 180;
            memset(words + 9, 'M', 180);
            words[189] = 0x11;
            words[190] = (uint8_t)361;
            words[191] = 361 >> 8;
            words[192] = 180;
            for (uint32_t i = 0; i < 180; i++) {
                words[193 + 2 * i] = i ? 0x2d : 'Q';
                words[194 + 2 * i] = i ? 0x4e : 0;
            }
            voice_says(0x3e, words, 553);
            CHECK(events_take(p) && told_ussd.state == MDM_USSD_ASKED && told_ussd.length == 180 &&
                  told_ussd.text[0] == 'Q' && told_ussd.text[179] == 0x4e2d);
            words[189] = 0x7f; /* without the UTF-16 one: the coded one */
            voice_says(0x3e, words, 553);
            CHECK(events_take(p) && told_ussd.length == 180 && told_ussd.text[0] == 'M' && told_ussd.text[179] == 'M');
            words[8] = 200; /* a count longer than what is there: what is there */
            voice_says(0x3e, words, 553);
            CHECK(events_take(p) && told_ussd.length == 180 && told_ussd.text[179] == 'M' && told_ussd.text[180] == 0);
            { /* the coded form alone: UCS-2 high byte first, low byte first, UTF-8, plain
                   8-bit, UCS-2 under another scheme, an odd count, nothing in it */

                static const struct {
                    uint8_t scheme, n;
                    const char *d;
                    uint32_t units;
                    uint16_t first, last;
                } form[] = {{3, 8, "\x67\xe5\x8a\x62\x00\x31\x00\x0a", 4, 0x67e5, 10},
                            {3, 8, "\xe5\x67\x62\x8a\x31\x00\x0a\x00", 4, 0x67e5, 10},
                            {3, 5, "\x67\xe5\x8a\x62\x00", 2, 0x67e5, 0x8a62},
                            {2, 7,
                             "\xe6\x9f\xa5\xe8\xa9\xa2"
                             "1",
                             3, 0x67e5, '1'},
                            {2, 3,
                             "a\xe9"
                             "b",
                             3, 'a', 'b'},
                            {0, 4, "\x67\xe5\x00\x31", 2, 0x67e5, '1'},
                            {1, 3, "1. ", 3, '1', ' '},
                            {2, 4, "\xf0\x9f\x93\xb1", 2, 0xd83d, 0xdcf1},
                            {3, 0, "", 0, 0, 0}};

                for (unsigned i = 0; i < sizeof(form) / sizeof(form[0]); i++) {
                    uint8_t one[4 + 3 + 2 + 16] = {0x01,           1,        0, 2, 0x10, (uint8_t)(2 + form[i].n), 0,
                                                   form[i].scheme, form[i].n};
                    memcpy(one + 9, form[i].d, form[i].n);
                    voice_says(0x3e, one, 9u + form[i].n);
                    CHECK(events_take(p) && told_ussd.state == MDM_USSD_ASKED && told_ussd.length == form[i].units);
                    CHECK(!form[i].units ||
                          (told_ussd.text[0] == form[i].first && told_ussd.text[form[i].units - 1] == form[i].last &&
                           told_ussd.text[form[i].units] == 0));
                }
            }
            ussd_ask(MDM_USSD_ANSWER, "2");
            ussd_step(p);
            CHECK(told_ussd.state == MDM_USSD_WAITING && strcmp(modem.ussd, "2") == 0);
            words[3] = 1;
            words[8] = 4;
            memcpy(words + 9, "MSGB", 4);
            voice_says(0x3e, words, 189);
            CHECK(events_take(p) && told_ussd.state == MDM_USSD_TOLD && told_ussd.length == 4 &&
                  told_ussd.text[3] == 'B');
            ussd_ask(MDM_USSD_CANCEL, "");
            ussd_step(p);
            CHECK(told_ussd.state == MDM_USSD_NONE && told_ussd.text[0] == 0 && modem.asked[9][0x3c] == 0);
            voice_says(0x3e, words, 189); /* (words nobody waits for: not kept) */
            CHECK(events_take(p) && told_ussd.state == MDM_USSD_NONE && told_ussd.text[0] == 0);
            modem.ussd_refuse = 0x5e;
            ussd_ask(MDM_USSD_SEND, "*100#");
            ussd_step(p);
            CHECK(told_ussd.state == MDM_USSD_FAILED && told_ussd.error == 0x5e);
            modem.ussd_refuse = 0;
            ussd_ask(MDM_USSD_SEND, "*100#");
            ussd_step(p);
            memcpy(words, "\x10\x02\x00\x5b\x00\x11\x02\x00\x4f\x00", 10);
            voice_says(0x43, words, 10);
            CHECK(events_take(p) && told_ussd.state == MDM_USSD_FAILED && told_ussd.error == 0x5b &&
                  told_ussd.cause == 0x4f);
            ussd_ask(MDM_USSD_SEND, "*100#");
            ussd_step(p);
            ussd_ask(MDM_USSD_CANCEL, "");
            ussd_step(p);
            CHECK(told_ussd.state == MDM_USSD_NONE && modem.asked[9][0x3c] == 1 && !has(said, said_n, "*100#") &&
                  !has(said, said_n, "MMMM") && !has(said, said_n, "MSGB"));
            host_platform.ussd_take = NULL;
            host_platform.ussd_tell = NULL;
        }
        { /* GPS: off until wanted; the start; satellites, a report without a place, one with; another interval; a
               start refused is not repeated at once; the end wipes the place; nothing of the place in the log */
            static uint8_t sky[3 + 1 + 28 * 80], rep[200];
            uint32_t rn = 0, d;
            const uint8_t *none = (const uint8_t *)"\x01\x04\x00\x01\x00\x00\x00";
            const double lat = 12.3456789, lon = -98.7654321;
            const float err = 7.5f, alt = 21.25f, dop[3] = {1.5f, 0.75f, 1.25f};
            uint64_t bits, utc = 1797000001234ull;
            double back;
            struct mdm_fix f0;
            struct mdm_sky s0;
            uint8_t tl0[32];
            host_platform.loc_want = w_loc_want;
            host_platform.loc_tell = w_loc_tell;
            host_platform.utc_ms = w_utc_ms;
            loc_step(p);
            CHECK(!gnss.on && modem.asked[0x10][0x22] == 0);
            loc_wanted = 1000;
            modem.loc_refuse = 0x29;
            loc_step(p);
            loc_step(p);
            CHECK(!gnss.on && modem.asked[0x10][0x22] == 1);
            modem.loc_refuse = 0;
            gnss.retry_at = 0;
            loc_step(p);
            CHECK(gnss.on && modem.asked[0x10][0x38] == 2 && modem.asked[0x10][0x21] == 2 &&
                  modem.asked[0x10][0x22] == 2 && modem.loc_interval == 1000);
            /* 80 satellites, 5 with a signal, the strongest 41.5 dB-Hz: 64 are kept */
            sky[0] = 0x10;
            d = 1 + 28 * 80;
            sky[1] = (uint8_t)d;
            sky[2] = (uint8_t)(d >> 8);
            sky[3] = 80;
            for (uint32_t i = 0; i < 80; i++) {
                uint8_t *e = sky + 4 + 28 * i;
                float el = 45.5f, az = 300.0f, sn = i == 4 ? 41.5f : 20.0f;
                e[0] = i < 5 ? 0xff : 0x7f;
                e[4] = 1;
                e[8] = (uint8_t)(i + 1);
                memcpy(e + 16, &el, 4);
                memcpy(e + 20, &az, 4);
                memcpy(e + 24, &sn, 4);
            }
            service_says(0x10, 0x46, 0x25, sky, 3 + d);
            CHECK(events_take(p) && fix.sky.n == 64 && fix.sky.signals == 5 && fix.sky.best == 415 && loc_told == 0);
            memcpy(&back, &fix.sky.sat[4].signal, 8);
            CHECK(back == 41.5);
            memcpy(&back, &fix.sky.sat[63].azimuth, 8);
            CHECK(back == 300.0 && fix.sky.sat[63].signal == 0);
            service_says(0x10, 0x46, 0x24, none, 7);
            CHECK(events_take(p) && loc_told == 0 && fix.status == 1 && gnss.reports == 1 && gnss.places == 0);
#define REP(t, v, n) (rep[rn] = (t), rep[rn + 1] = (n), rep[rn + 2] = 0, memcpy(rep + rn + 3, (v), (n)), rn += 3 + (n))
            d = 0;
            REP(0x01, &d, 4);
            REP(0x02, "\x01", 1);
            REP(0x10, &lat, 8);
            REP(0x11, &lon, 8);
            REP(0x12, &err, 4);
            REP(0x16, "\x44", 1);
            REP(0x1b, &alt, 4);
            REP(0x24, dop, 12);
            REP(0x25, &utc, 8);
            REP(0x2c, "\x03\x01\x00\x02\x00\x05\x00", 7);
            service_says(0x10, 0x46, 0x24, rep, rn);
            CHECK(events_take(p) && loc_told == 1 && loc_last.serial == 1 && loc_last.status == 0 &&
                  loc_last.used == 3 && loc_last.confidence == 0x44 && loc_last.utc_ms == utc);
            CHECK(loc_last.sky.sat[0].used && loc_last.sky.sat[1].used && !loc_last.sky.sat[2].used &&
                  loc_last.sky.sat[4].used);
            memcpy(&back, &loc_last.number[MDM_FIX_LATITUDE], 8);
            CHECK(back == lat);
            memcpy(&back, &loc_last.number[MDM_FIX_LONGITUDE], 8);
            CHECK(back == lon);
            memcpy(&back, &loc_last.number[MDM_FIX_ERROR], 8);
            CHECK(back == 7.5);
            memcpy(&back, &loc_last.number[MDM_FIX_ALTITUDE], 8);
            CHECK(back == 21.25);
            memcpy(&back, &loc_last.number[MDM_FIX_VDOP], 8);
            CHECK(back == 1.25);
            CHECK(!(loc_last.has >> MDM_FIX_SPEED & 1));
            loc_wanted = 5000;
            loc_step(p);
            CHECK(gnss.on && gnss.interval == 5000 && modem.loc_interval == 5000 && modem.asked[0x10][0x23] == 1);
            loc_wanted = 0;
            loc_step(p);
            CHECK(!gnss.on && modem.asked[0x10][0x23] == 2 && fix.serial == 0 && fix.number[MDM_FIX_LATITUDE] == 0 &&
                  fix.sky.n == 0);
            service_says(0x10, 0x46, 0x24, rep, rn);
            CHECK(events_take(p) && loc_told == 1 && fix.serial == 0);
            CHECK(!has(said, said_n, "12.34") && !has(said, said_n, "98.76") && !has(said, said_n, "123456") &&
                  !has(said, said_n, "987654"));
            /* a list or a report cut short, coordinates that are none, numbers that are none */
            CHECK(mdm_loc_sky(&s0, sky, sizeof(sky)) && !mdm_loc_sky(&s0, sky, sizeof(sky) - 1) &&
                  !mdm_loc_sky(&s0, sky, 100));
            memset(&f0, 0, sizeof(f0));
            for (uint32_t cut = 0; cut < rn; cut++)
                CHECK(!mdm_loc_report(&f0, rep, cut) || cut >= 7 + 4 + 11 + 11 + 7);
            back = 91.0;
            memcpy(rep + 7 + 4 + 3, &back, 8);
            CHECK(!mdm_loc_report(&f0, rep, rn));
            CHECK(!mdm_loc_double(0x7fc00000, &bits) && !mdm_loc_double(0x7f800000, &bits) &&
                  mdm_loc_double(0, &bits) && bits == 0);
            CHECK(mdm_loc_tenths(0x7fc00000) == 0xffffffffu && mdm_loc_tenths(0xc0000000) == 0xffffffffu &&
                  mdm_loc_tenths(0) == 0 && mdm_loc_tenths(0x3f800000) == 10);
            /* only the driver's own four requests */
            CHECK(!mdm_loc_allowed(0x0022, tl0, mdm_loc_start(tl0, 999)) &&
                  mdm_loc_allowed(0x0022, tl0, mdm_loc_start(tl0, 1000)) && !mdm_loc_allowed(0x003a, tl0, 4) &&
                  !mdm_loc_allowed(0x0023, tl0, 3) && !mdm_loc_allowed(0x0044, tl0, 18));
            tl0[3] = 2;
            CHECK(!mdm_loc_allowed(0x0022, tl0, 25));
            host_platform.loc_want = NULL;
        }
        { /* the sensors listed once, asked one a turn, read and said; the modem let
               go when idle, held for traffic, a call, the DSP and the setting; a wake that failed holds it for good */
            static struct mdm_platform q;
            static uint8_t rp[64], tl0[MDM_HEAT_ASK];
            struct mdm_heat h0;
            float c = 52.75f;
            uint32_t n1;
            q = host_platform;
            q.nanoseconds = w_clock;
            q.rest = w_rest;
            q.rest_tell = w_rest_tell;
            clock_ns = 1000000000000ull;
            memset(&heat, 0, sizeof(heat));
            memset(&resting, 0, sizeof(resting));
            heat_step(&q);
            CHECK(heat.listed && heat.now.sensors == 2 && heat.now.more == 1 &&
                  !strcmp(heat.now.sensor[0].name, "modem_tsens") && heat.now.sensor[1].c == MDM_HEAT_NONE);
            heat_step(&q);
            CHECK(!strcmp(modem.heat_asked, "modem_tsens"));
            heat_step(&q);
            CHECK(!strcmp(modem.heat_asked, "pa") && modem.asked[0x17][0x21] == 2 && modem.asked[0x17][0x20] == 1);
            n1 = 0;
#define HP(t, v, n) (rp[n1] = (t), rp[n1 + 1] = (n), rp[n1 + 2] = 0, memcpy(rp + n1 + 3, (v), (n)), n1 += 3 + (n))
            HP(1, "\x0bmodem_tsens", 12);
            HP(2, "\0\0\0\0", 4);
            HP(0x10, &c, 4);
            service_says(0x17, 0x57, 0x22, rp, n1);
            CHECK(events_take(&q) && heat.now.sensor[0].c == 52 && heat.now.reports == 1);
            CHECK(!has(said, said_n, "heat (C)"));
            heat_step(&q);
            CHECK(has(said, said_n, "heat (C): modem_tsens 52") && heat.next == 0);
            heat_step(&q);
            CHECK(modem.asked[0x17][0x21] == 2); /* (30 s later) */
            clock_ns += 31000000000ull;
            heat_step(&q);
            CHECK(modem.asked[0x17][0x21] == 3);
            /* a report cut short, a sensor that is none, numbers that are none, below zero */
            h0 = heat.now;
            for (uint32_t cut = 0; cut < n1; cut++)
                CHECK(mdm_heat_report(&h0, rp, cut) == -1);
            rp[4] = 'n';
            CHECK(mdm_heat_report(&h0, rp, n1) == -1);
            rp[4] = 'm';
            c = -3.5f;
            memcpy(rp + n1 - 4, &c, 4);
            CHECK(mdm_heat_report(&h0, rp, n1) == 0 && h0.sensor[0].c == -3);
            c = 0.25f;
            memcpy(rp + n1 - 4, &c, 4);
            CHECK(mdm_heat_report(&h0, rp, n1) == 0 && h0.sensor[0].c == 0);
            c = 1.0f / 0.0f;
            memcpy(rp + n1 - 4, &c, 4);
            CHECK(mdm_heat_report(&h0, rp, n1) == -1);
            c = 5000.0f;
            memcpy(rp + n1 - 4, &c, 4);
            CHECK(mdm_heat_report(&h0, rp, n1) == -1);
            /* only these two requests, the second in its one form: no threshold */
            n1 = mdm_heat_ask(tl0, "pa_1");
            CHECK(n1 == 4 + 4 + 11 && mdm_heat_allowed(0x21, tl0, n1) && !mdm_heat_allowed(0x21, tl0, n1 - 1) &&
                  !mdm_heat_allowed(0x20, tl0, n1) && mdm_heat_allowed(0x20, NULL, 0) &&
                  !mdm_heat_allowed(0x1e, NULL, 0) && !mdm_heat_ask(tl0 + 24, "a b") && !mdm_heat_ask(tl0 + 24, ""));
            tl0[8] = 0x10;
            CHECK(!mdm_heat_allowed(0x21, tl0, n1));
            /* resting */
            CHECK(calls_n == 0);
            sat.starts = sat.resets = 0;
            wake_votes = 1;
            wake_gets = wake_puts = 0;
            memset(&mhi, 0, sizeof(mhi));
            resting.held = true;
            resting.on = true;
            resting.since = ms_now(&q);
            rest_wanted = true;
            rest_step(&q, true);
            CHECK(resting.held && wake_votes == 1);
            clock_ns += 99000000;
            rest_step(&q, false);
            CHECK(resting.held);
            clock_ns += 2000000;
            rest_step(&q, false);
            CHECK(!resting.held && wake_votes == 0 && wake_puts == 1);
            rest_step(&q, false);
            CHECK(wake_puts == 1);
            sending = true;
            rest_step(&q, false);
            CHECK(resting.held && wake_votes == 1 && resting.why == MDM_REST_SENDING);
            sending = false;
            clock_ns += 101000000;
            rest_step(&q, false);
            CHECK(!resting.held);
            sat.starts = 2;
            rest_step(&q, false);
            CHECK(resting.held && resting.why == MDM_REST_DSP);
            /* the channels stay started: that alone does not keep it awake */
            clock_ns += 2900000000ull;
            rest_step(&q, false);
            CHECK(resting.held);
            clock_ns += 200000000;
            rest_step(&q, false);
            CHECK(!resting.held && wake_votes == 0);
            sat.resets = 2;
            rest_step(&q, false);
            CHECK(resting.held);
            clock_ns += 3100000000ull;
            rest_step(&q, false);
            CHECK(!resting.held);
            calls_n = 1;
            memset(&calls[0], 0, sizeof(calls[0]));
            rest_step(&q, false);
            CHECK(resting.held && resting.why == MDM_REST_CALL);
            calls_n = 0;
            clock_ns += 3100000000ull;
            rest_step(&q, false);
            CHECK(!resting.held);
            rest_wanted = false;
            clock_ns += 5000000000ull;
            rest_step(&q, false);
            CHECK(resting.held && !resting.off);
            rest_wanted = true;
            clock_ns += 5000000000ull;
            rest_step(&q, false);
            CHECK(!resting.held);
            /* the pump: rings only, everything once a second */
            run.p = &q;
            ring_polls = looks = 0;
            resting.look_at = 0;
            run_host_events();
            CHECK(looks == 1 && ring_polls == 0);
            for (unsigned i = 0; i < 9; i++) {
                clock_ns += 100000000;
                run_host_events();
            }
            CHECK(looks == 1 && ring_polls == 9);
            /* asleep: looked at every second, its doorbells left alone for 30 s, and rung when something is unsent */
            state_now = HK_MHI_STATE_M2;
            clock_ns += 200000000;
            run_host_events();
            CHECK(looks == 1 && resting.looks == 2 && resting.asleep == 1);
            clock_ns += 1000000000;
            sending = true;
            run_host_events();
            CHECK(looks == 2);
            sending = false;
            clock_ns += 1000000000;
            run_host_events();
            CHECK(looks == 2);
            clock_ns += 30000000000ull;
            run_host_events();
            CHECK(looks == 3);
            /* the screen dark: looked at every 10 s */
            {
                uint32_t n = resting.looks;
                screen_dark = true;
                q.dark = is_dark;
                q.screen = light;
                calls_n = 0;
                CHECK(!quiet_step(&q) && resting.quiet);
                for (unsigned i = 0; i < 25; i++) {
                    clock_ns += 1000000000;
                    quiet_step(&q);
                    run_host_events();
                }
                CHECK(resting.looks == n + 2 && resting.dark_looks == 2 && resting.dark_asleep == 2 && lights == 0);
                /* a call that comes in: lit once, everything looked at again; the screen put out while it rings
                 * stays out */
                calls_n = 1;
                calls[0].state = 2;
                calls[0].direction = 2;
                CHECK(quiet_step(&q) && lights == 1 && !resting.quiet);
                CHECK(!quiet_step(&q) && lights == 1 && resting.dark_ms == 25000);
                screen_dark = false;
                quiet_step(&q);
                screen_dark = true;
                quiet_step(&q);
                CHECK(lights == 1);
                calls[0].state = 3;
                quiet_step(&q);
                CHECK(lights == 1 && !resting.quiet);
                calls_n = 0;
                quiet_step(&q);
                CHECK(resting.quiet);
                calls_n = 1;
                calls[0].state = 1;
                quiet_step(&q);
                CHECK(lights == 1);
                calls[0].state = 2;
                quiet_step(&q);
                CHECK(lights == 2 && resting.lit == 2);
                calls_n = 0;
                screen_dark = false;
                quiet_step(&q);
                CHECK(!resting.quiet);
                calls_n = 1;
                calls[0].state = 2;
                quiet_step(&q);
                CHECK(lights == 2);
                calls_n = 0;
                q.dark = NULL;
                quiet_step(&q);
                memset(&calls[0], 0, sizeof(calls[0]));
            }
            state_now = HK_MHI_STATE_M0;
            {
                unsigned n = looks, m = ring_polls;
                resting.on = false;
                run_host_events();
                run_host_events();
                CHECK(looks == n + 2 && ring_polls == m);
            }
            run.p = p;
            mhi.rested_ns = 7000000;
            mhi.rests = 3;
            mhi.wake_us_max = 900;
            rest_tell(&q);
            CHECK(rest_last.version == 6 && rest_last.looks == resting.looks && rest_last.asleep == resting.asleep &&
                  rest_last.dark_looks == 2 && rest_last.lit == 2 && rest_last.dark_stirs == resting.dark_stirs &&
                  rest_last.stirs && rest_last.rested_ms == 7 && rest_last.rests == 3 && rest_last.wake_us_max == 900 &&
                  rest_last.heat.sensors == 2 && rest_last.allowed && !rest_last.off);
            /* the link off and on when asked, once, not in a call */
            q.cycle_asked = cycle_asked;
            q.cycle = cycle_do;
            cycle_want = true;
            calls_n = 1;
            clock_ns += 5000000000ull;
            rest_step(&q, false);
            CHECK(cycle_n == 0 && resting.held);
            calls_n = 0;
            clock_ns += 5000000000ull;
            rest_step(&q, false);
            CHECK(!strcmp(cycle_said, "scr") && wake_votes == 0 && resting.cycles == 1 && !resting.cycle_end);
            clock_ns += 5000000000ull;
            rest_step(&q, false);
            CHECK(cycle_n == 3);
            pause_answer = 60;
            cycle_want = true;
            cycle_n = 0;
            clock_ns += 5000000000ull;
            rest_step(&q, false);
            CHECK(!strcmp(cycle_said, "sr") && resting.cycle_end == MDM_CYCLED_NOTHING && resting.cycle_m3 == 60);
            pause_answer = 0;
            cycle_end = MDM_CYCLED_LOST;
            cycle_want = true;
            cycle_n = 0;
            clock_ns += 5000000000ull;
            rest_step(&q, false);
            CHECK(!strcmp(cycle_said, "sc"));
            rest_tell(&q);
            CHECK(rest_last.cycles == 3 && rest_last.cycle_end == MDM_CYCLED_LOST && !rest_last.cycle_m3);
            q.cycle_asked = NULL;
            q.cycle = NULL;
            mhi.wake_errors = 1;
            rest_step(&q, false);
            CHECK(resting.off && resting.held);
            clock_ns += 60000000000ull;
            rest_step(&q, false);
            CHECK(resting.held);
            memset(&mhi, 0, sizeof(mhi));
            memset(&resting, 0, sizeof(resting));
            memset(&heat, 0, sizeof(heat));
        }
        { /* two cards: both told of; not in a call; the other slot chosen: the first card's
               subscription given back, the second's made it, what was read is that card's; that card pulled: the first
               again; and 5G: beside LTE only while its signal is measured, on its own; none of it told before 2.0 */
            struct mdm_result r2;
            uint32_t provisions = modem.provisions, files = modem.files, calls_were = phone.calls,
                     tells_were = phone_tells;
            uint32_t bound_was = modem.bound, state_was = modem.app_state, searches_was = modem.searches,
                     act = cell.activation, mode_was = modem.mode;
            memset(&r2, 0, sizeof(r2));
            host_platform.slot_keep = w_slot_keep;
            cell.activation = MDM_ACT_DEACTIVATED;
            modem.mode = 0;
            modem.searches = 0;
            slot_one = true;
            poll_modem(p, &r2);
            CHECK(cell.slot == 1 && cell.slot_state[0] == 5 && cell.slot_state[1] == 3 && modem.releases == 0);
            modem.card2 = true;
            poll_modem(p, &r2);
            CHECK(cell.slot == 1 && cell.slot_state[1] == 5 && modem.releases == 0 && cell.iccid[0]);
            struct mdm_result *run_was = run.r;
            const struct mdm_platform *run_p_was = run.p;
            run.p = p;
            run.r = &r2;
            phone.calls = 1;
            CHECK(op_slot(NULL, 2) == EBUSY && slot_want == 0 && modem.releases == 0);
            phone.calls = 0;
            CHECK(op_slot(NULL, 2) == 0 && slot_kept == 18 && cell.slot == 2 && !cell.iccid[0] &&
                  !cell.subscriber_id[0]);
            poll_modem(p, &r2);
            CHECK(modem.releases == 1 && !modem.bound);
            poll_modem(p, &r2);
            poll_modem(p, &r2);
            CHECK(modem.bound && modem.bound_slot == 1 && modem.provisions == provisions + 1 && cell.slot == 2 &&
                  cell.iccid[0] && cell.subscriber_id[0] && cell.ready == MDM_READY_INITIALIZED);
            poll_modem(p, &r2);
            CHECK(modem.releases == 1 && modem.provisions == provisions + 1);
            /* 5G */
            CHECK(cell.data_class == MDM_CLASS_LTE && cell.classes == MDM_CLASS_LTE &&
                  cell.nr_rsrp == MDM_RSRP_UNKNOWN);
            modem.offered = 1;
            poll_modem(p, &r2);
            CHECK(cell.data_class == MDM_CLASS_LTE && cell.classes == (MDM_CLASS_LTE | MDM_CLASS_NSA));
            modem.kept = 1;
            poll_modem(p, &r2);
            CHECK(cell.data_class == MDM_CLASS_LTE && cell.classes == MDM_CLASS_LTE);
            modem.kept = 0;
            modem.nr = -95;
            poll_modem(p, &r2);
            CHECK(cell.data_class == MDM_CLASS_NSA && cell.nr_rsrp == 62 && cell.nr_snr == (125 + 230) / 5 + 1);
            modem.radio = 12;
            poll_modem(p, &r2);
            CHECK(cell.data_class == MDM_CLASS_SA && cell.classes == MDM_CLASS_SA && cell.nr_rsrp == 62);
            modem.radio = 0;
            modem.nr = 0;
            modem.offered = 0;
            /* the second card pulled: the subscription went with it, the first card is taken again */
            modem.card2 = false;
            modem.bound = false;
            modem.app_state = 1;
            poll_modem(p, &r2);
            poll_modem(p, &r2);
            poll_modem(p, &r2);
            CHECK(cell.slot == 1 && modem.bound && modem.bound_slot == 0 && cell.slot_state[1] == 3 &&
                  modem.releases == 1 && cell.ready == MDM_READY_INITIALIZED);
            slot_want = 0;
            slot_kept = 0;
            slot_one = false;
            /* two at once: a modem that takes no second subscription is asked three times, and then the choice still
             * works */
            modem.card2 = true;
            for (int i = 0; i < 5; i++)
                poll_modem(p, &r2);
            CHECK(!modem.second && session_tries[MDM_SIM_TAKE_SECOND] == 3 && cell.slot == 1 && !second_stands() &&
                  modem.binds2 == 0);
            CHECK(op_slot(NULL, 2) == 0);
            for (int i = 0; i < 3; i++)
                poll_modem(p, &r2);
            CHECK(modem.bound_slot == 1 && cell.slot == 2 && modem.releases == 2);
            modem.card2 = false;
            modem.bound = false;
            modem.app_state = 1;
            slot_want = 0;
            for (int i = 0; i < 3; i++)
                poll_modem(p, &r2);
            CHECK(cell.slot == 1 && modem.bound_slot == 0 && modem.bound && session_tries[MDM_SIM_TAKE_SECOND] == 0);
            /* one that takes it: both stand; the second's client is told whose it is; without a network of its own
               the first stays Windows' card; the first refused by its network and the second registered: the second
               is, after three looks */
            modem.dual = true;
            modem.card2 = true;
            modem.reg2 = 2;
            for (int i = 0; i < 3; i++)
                poll_modem(p, &r2);
            CHECK(modem.binds1 == 3 && two.first_voice && two.first_wms);
            CHECK(modem.second && modem.binds2 == 31 && two.events && two.sms && cell.slot == 1 &&
                  modem.releases == 2 && two.reg[1] == 2);
            CHECK(cell.serving_id[0] == '0' && cell.serving_id[4] == '1');
            modem.reg2 = 1;
            for (int i = 0; i < 5; i++)
                poll_modem(p, &r2);
            CHECK(two.reg[0] == 1 && two.reg[1] == 1 && two.service[1] == 2 && cell.slot == 1 && slot_auto == 0);
            {
                uint32_t node, port;
                CHECK(!mdm_qrtr_find(&qrtr, 0x12, &node, &port) && !wifi_second && !modem.settings2);
                qrtr.server[qrtr.servers] = qrtr.server[0]; /* the modem offers the IMS settings now: read once */
                qrtr.server[qrtr.servers].port = 0x47;
                qrtr.server[qrtr.servers++].service = 0x12;
                for (int i = 0; i < 3; i++) {
                    two.ims_at = 0;
                    second_look(p, &r2);
                }
                CHECK(wifi_second == 2 && wifi_setting[1] == 1 && modem.settings2 == 2);
                phone_tell(p);
                CHECK(told_phone.more[0].sub == 1 && told_phone.more[1].sub == 2 && told_phone.more[1].wifi == 1);
                qrtr.servers--;
            }
            modem.searches = 1000;
            for (int i = 0; i < 5; i++)
                poll_modem(p, &r2);
            CHECK(slot_auto == 2 && cell.slot == 2 && card.session == 2 && modem.second && modem.bound &&
                  modem.bound_slot == 0 && modem.releases == 2);
            CHECK(cell.reg == MDM_REG_HOME && cell.serving_id[4] == '2' && cell.iccid[0] && cell.subscriber_id[0] &&
                  cell.home_id[4] == '2' && cell.ready == MDM_READY_INITIALIZED && card_port() == MDM_QRTR_SECOND &&
                  slot_port(1) == MDM_QRTR_CLIENT);
            modem.nr = -95;
            modem.offered = 1;
            poll_modem(p, &r2);
            CHECK(cell.data_class == MDM_CLASS_NSA && cell.nr_rsrp == 62);
            modem.nr = 0;
            modem.offered = 0;
            CHECK(modem.dds == 2 && data_sub == 2); /* data carried by the second subscription */
            poll_modem(p, &r2);
            CHECK(cell.data_class == MDM_CLASS_NSA && cell.nr_rsrp == MDM_RSRP_UNKNOWN); /* (5G stays shown for 30 s) */
            nr[0].at -= nr[0].at > 30000 ? 30000 : nr[0].at;
            poll_modem(p, &r2);
            CHECK(cell.data_class == MDM_CLASS_LTE);
            { /* data by the second card; the slot changed: its session ends by its own client, the cards stay as they are */
                static struct mdm_connect con;
                uint32_t starts = modem.starts;
                CHECK(op_connect(NULL, &con) == 0 && modem.starts2 == 1 && modem.starts == starts &&
                      data_port == MDM_QRTR_SECOND && cell.activation == MDM_ACT_ACTIVATED &&
                      qrtr.client == MDM_QRTR_CLIENT);
                poll_modem(p, &r2);
                CHECK(cell.activation == MDM_ACT_ACTIVATED);
                CHECK(op_slot(NULL, 1) == 0 && modem.stops2 == 1 && cell.slot == 1 &&
                      cell.activation == MDM_ACT_DEACTIVATED && slot_kept == 1);
                poll_modem(p, &r2);
                CHECK(modem.second && modem.bound && modem.releases == 2 && cell.reg == MDM_REG_SEARCHING &&
                      modem.dds == 1);
                CHECK(op_slot(NULL, 2) == 0 && slot_kept == 2);
                calls_n = 1;
                data_card(p);
                calls_n = 0;
                CHECK(modem.dds == 1); /* (not during a call) */
                poll_modem(p, &r2);
                CHECK(cell.slot == 2 && cell.reg == MDM_REG_HOME && modem.second && modem.dds == 2);
            }
            { /* the second interface: the other card, here the first
                   subscription's, whose network refuses it and whose calls go over Wi-Fi */
                static const uint8_t ex[16] = {0x3d, 0x01, 0xdc, 0xc5, 0xfe, 0xf5, 0x4d, 0x05,
                                               0x0d, 0x3a, 0xbe, 0xf7, 0x05, 0x8e, 0x9a, 0xaf};
                const uint8_t *i2;
                uint32_t n2, at, starts = modem.starts + modem.starts2;
                uint8_t open[16] = {1, 0, 0, 0, 16, 0, 0, 0, 77, 0, 0, 0, 0, 16, 0, 0}, sub1[4] = {0},
                        con[60] = {0, 0, 0, 0, 1}, off[4] = {0}, on[4] = {1}, slot1[4] = {1};
                uint8_t map[16] = {1, 0, 0, 0, 12, 0, 0, 0, 4};
                CHECK(!more.shown && !other.device_id[0]);
                CHECK(ims_state(p) >= 0 &&
                      two.wifi[0]); /* (as the modem says it: its calls full, by Wi-Fi; then by cellular) */
                modem.voice1 = modem.voice2 = 1;
                two.ims_at = 0;
                ims_state(p);
                CHECK(!two.wifi[0]);
                w2_wanted = true;
                host_platform.other_take = w2_take;
                host_platform.other_give = w2_give;
                memcpy(w2_in, open, 16);
                w2_n = 16;
                w2_count = 0;
                CHECK(mbim_poll(p, &r2) && w2_count == 1 && get_le32(w2_out[0]) == 0x80000001u &&
                      get_le32(w2_out[0] + 12) != 0); /* (too early: refused) */
                modem.one_device = true;
                poll_modem(p, &r2);
                poll_modem(p, &r2);
                CHECK(!more.shown && more.device_tries == 2 && !other.device_id[0]);
                modem.one_device = false;
                poll_modem(p, &r2);
                poll_modem(p, &r2);
                CHECK(more.shown && !strcmp(other.device_id, "490154203237526") && !strcmp(cell.device_id, ID_DEVICE) &&
                      modem.device_of == 2);
                CHECK(other.ready == MDM_READY_INITIALIZED && other.iccid[0] && other.subscriber_id[0] &&
                      strcmp(other.iccid, cell.iccid) != 0 && other.home_id[4] == '1' && cell.home_id[4] == '2' &&
                      other.reg == MDM_REG_SEARCHING && other.packet == MDM_PACKET_DETACHED &&
                      other.slot_state[0] == cell.slot_state[0] && qrtr.client == MDM_QRTR_CLIENT);
                memcpy(w2_in, open, 16);
                w2_n = 16;
                w2_count = 0;
                CHECK(mbim_poll(p, &r2) && w2_count == 1 && get_le32(w2_out[0]) == 0x80000001u &&
                      get_le32(w2_out[0] + 12) == 0);
                /* the extensions: a modem of its own with one slot */
                CHECK(w2_ask(ex, 15, 0, "\0\1\0\2", 4, &i2, &n2, &r2) == 0 && mbim_other.ex2);
                CHECK(w2_ask(ex, 5, 0, sub1, 0, &i2, &n2, &r2) == 0 && n2 == 20 && get_le32(i2 + 4) == 1 &&
                      get_le32(i2 + 8) == 1 && get_le32(i2 + 12) == 2);
                CHECK(w2_ask(ex, 7, 0, sub1, 0, &i2, &n2, &r2) == 0 && get_le32(i2 + 12) == 0);
                CHECK(w2_ask(ex, 7, 1, map, 16, &i2, &n2, &r2) == 0 && cell.slot == 2);
                map[12] = 1;
                CHECK(w2_ask(ex, 7, 1, map, 16, &i2, &n2, &r2) != 0 && cell.slot == 2);
                CHECK(w2_ask(ex, 8, 0, sub1, 4, &i2, &n2, &r2) == 0 && get_le32(i2 + 4) == cell.slot_state[0] &&
                      w2_ask(ex, 8, 0, slot1, 4, &i2, &n2, &r2) != 0);
                /* no messages and no stored context through it; a session is refused, nothing is asked of the modem */
                CHECK(w2_ask(basic, 1, 0, sub1, 0, &i2, &n2, &r2) == 0 && get_le32(i2 + 20) == 0);
                CHECK(w2_ask(basic, 13, 0, sub1, 0, &i2, &n2, &r2) == 0 && n2 == 4 && get_le32(i2) == 0);
                CHECK(w2_ask(basic, 12, 1, con, 60, &i2, &n2, &r2) != 0 && modem.starts + modem.starts2 == starts);
                /* its signal and its name: Wi-Fi calling is told as the name, the registration stays what it is */
                CHECK(w2_ask(basic, 11, 0, sub1, 0, &i2, &n2, &r2) == 0 && get_le32(i2) == other.rssi &&
                      other.rssi != 99);
                CHECK(!other.wifi_calls && w2_ask(basic, 9, 0, sub1, 0, &i2, &n2, &r2) == 0 &&
                      get_le32(i2 + 4) == MDM_REG_SEARCHING && get_le32(i2 + 32) == 0);
                two.wifi[0] = true;
                poll_modem(p, &r2);
                w2_count = 0;
                CHECK(other.wifi_calls && !cell.wifi_calls && mbim_poll(p, &r2) && w2_count >= 1 &&
                      get_le32(w2_out[0]) == 0x80000007u && get_le32(w2_out[0] + 36) == 9);
                CHECK(w2_ask(basic, 6, 0, sub1, 0, &i2, &n2, &r2) == 0);
                at = get_le32(i2 + 12);
                n = get_le32(i2 + 16) / 2;
                CHECK(n > 10 && n <= 20 && i2[at] == (uint8_t)other.home_name[0]);
                for (uint32_t i = 0; i < 10; i++)
                    CHECK(i2[at + 2 * (n - 10 + i)] == (uint8_t)" Wifi Call"[i]);
                w2_count = 0;
                mbim_poll(p, &r2);
                CHECK(w2_count == 0); /* (said once) */
                CHECK(w2_ask(basic, 9, 0, sub1, 0, &i2, &n2, &r2) == 0 && get_le32(i2 + 4) == MDM_REG_SEARCHING &&
                      get_le32(i2 + 24) == 0);
                at = get_le32(i2 + 28);
                n = get_le32(i2 + 32) / 2;
                CHECK(n > 10 && n <= 20 && i2[at] == (uint8_t)other.home_name[0]);
                for (uint32_t i = 0; i < 10; i++)
                    CHECK(i2[at + 2 * (n - 10 + i)] == (uint8_t)" Wifi Call"[i] && i2[at + 2 * (n - 10 + i) + 1] == 0);
                /* its switch: only what it shows; the first interface and the modem stay as they are */
                CHECK(w2_ask(basic, 3, 1, off, 4, &i2, &n2, &r2) == 0 && get_le32(i2 + 4) == 0 &&
                      other.reg == MDM_REG_DEREGISTERED && modem.mode == 0 && !cell.data_off);
                poll_modem(p, &r2);
                CHECK(other.reg == MDM_REG_DEREGISTERED && other.rssi == 99 && cell.reg == MDM_REG_HOME &&
                      two.reg[1] == 1);
                CHECK(w2_ask(basic, 3, 1, on, 4, &i2, &n2, &r2) == 0 && get_le32(i2 + 4) == 1);
                /* the first interface's switch off (data): this one shows nothing either */
                cell.data_off = true;
                poll_modem(p, &r2);
                CHECK(other.data_off && other.reg == MDM_REG_DEREGISTERED);
                cell.data_off = false;
                poll_modem(p, &r2);
                CHECK(!other.data_off && other.reg == MDM_REG_SEARCHING && more.shown);
                /* the other card becomes Windows' card: the two change places, each with its own card's numbers */
                {
                    char was[21], its[21];
                    memcpy(was, cell.iccid, sizeof(was));
                    memcpy(its, other.iccid, sizeof(its));
                    modem.voice2 = 0;
                    CHECK(op_slot(NULL, 1) == 0);
                    two.ims_at = 0;
                    poll_modem(p, &r2);
                    CHECK(cell.slot == 1 && !strcmp(cell.iccid, its) && !strcmp(other.iccid, was) &&
                          other.reg == MDM_REG_HOME && other.home_id[4] == '2' && other.packet == MDM_PACKET_DETACHED &&
                          other.data_class == MDM_CLASS_LTE && other.wifi_calls && cell.wifi_calls);
                    CHECK(w2_ask(basic, 10, 0, sub1, 0, &i2, &n2, &r2) == 0 && get_le32(i2 + 4) == MDM_PACKET_DETACHED);
                    CHECK(w2_ask(basic, 9, 0, sub1, 0, &i2, &n2, &r2) == 0 && get_le32(i2 + 4) == MDM_REG_HOME &&
                          get_le32(i2 + 24) == 10);
                    modem.voice2 = 1;
                    CHECK(op_slot(NULL, 2) == 0);
                    two.ims_at = 0;
                    poll_modem(p, &r2);
                    CHECK(cell.slot == 2 && !strcmp(cell.iccid, was) && !strcmp(other.iccid, its) && !cell.wifi_calls &&
                          other.wifi_calls);
                }
                two.wifi[0] = false;
                CHECK(!strstr(said, "490154203237526") && !strstr(said, ID_DEVICE));
                printf("ok the other card's interface\n");
            }
            { /* a call to the second card: answered and ended by its client; one dialled by either card; a message to it, one by it */
                static const uint8_t ring[8] = {1, 9, 2, 2, 2, 4, 0, 0};
                uint8_t tl2[16] = {0x01, 8, 0}, msg[3 + 8 + 4] = {0x11, 12, 0, 0, 7, 0, 0, 0, 6, 4, 0, 0x04, 1, 2, 3};
                uint32_t marks = phone.arrivals, reference = 0, kept_were = sms.in, dialled = modem.asked[9][0x20],
                         call_was = modem.call_state;
                modem.call_state = 0;
                voice_list(p);
                memcpy(tl2 + 3, ring, 8);
                modem.call2 = 2;
                says_to = (uint8_t)MDM_QRTR_SECOND;
                voice_says(0x2e, tl2, 11);
                CHECK(events_take(p) && calls_n == 1 && calls[0].port == MDM_QRTR_SECOND && calls[0].state == 2);
                phone_tell(p);
                CHECK(phone.calls == 1 && phone.call[0].reserved[0] == 2 && phone.data_slot == 2 &&
                      phone.card[1].reg == 1 && phone.card[1].ims == 2);
                voice_act(p, 2);
                CHECK(modem.answers2 == 1);
                voice_list(p);
                CHECK(calls_n == 1 && calls[0].state == 3 && phone.calls == 1 && op_slot(NULL, 1) == EBUSY);
                voice_act(p, 3);
                CHECK(modem.ends2 == 1 && voice_list(p) && calls_n == 0);
                phone_tell(p);
                service_says(5, 0x35, 0x0001, msg, sizeof(msg));
                CHECK(events_take(p) && sms.in == kept_were + 1 && modem.acks2 == 1 &&
                      phone.arrivals == marks); /* (too short for a mark) */
                { /* a whole one: a sender of 5 digits, the network's time behind the coding: marked as the second card's */
                    static const uint8_t whole[3 + 8 + 17] = {0x11, 25,   0,    0,    8,    0,    0,    0,   6, 17,
                                                              0,    0x04, 5,    0x81, 0x21, 0x43, 0xf5, 0,   0, 0x62,
                                                              0x21, 0x32, 0x02, 0x95, 0x54, 0x23, 1,    0x41};
                    service_says(5, 0x35, 0x0001, whole, sizeof(whole));
                    CHECK(events_take(p) && sms.in == kept_were + 2 && phone.arrivals == marks + 1 &&
                          phone.arrival[marks % 16].slot == 2 &&
                          memcmp(phone.arrival[marks % 16].stamp, whole + 19, 7) == 0);
                    says_to = 0;
                    service_says(5, 0x35, 0x0001, whole, sizeof(whole));
                    CHECK(events_take(p) && phone.arrivals == marks + 2 && phone.arrival[(marks + 1) % 16].slot == 1);
                }
                says_to = 0;
                for (uint32_t i = 0; i < MDM_SMS_SLOTS; i++)
                    if (sms.slot[i].status == MDM_SMS_NEW && (sms.slot[i].length == 5 || sms.slot[i].length == 18))
                        memset(&sms.slot[i], 0, sizeof(sms.slot[i]));
                sms.in = kept_were;
                CHECK(op_sms_send(NULL, msg, 8, &reference) == 0 && modem.sms2 == 1 && reference == 0x2b);
                sms.out--;
                { /* the modem lists the second card's call to a first client that is about both, by the same
                       number: it is one call, the second card's, whichever list comes first */
                    static const uint8_t both[8] = {1, 9, 3, 2, 1, 4, 0, 0};
                    two.first_voice = false;
                    calls_read(p, MDM_QRTR_CLIENT, both, 8, 0, 0);
                    CHECK(calls_n == 1 && call_sound() == 1);
                    calls_read(p, MDM_QRTR_SECOND, both, 8, 0, 0);
                    CHECK(calls_n == 1 && calls[0].port == MDM_QRTR_SECOND && call_sound() == 2);
                    calls_read(p, MDM_QRTR_CLIENT, both, 8, 0, 0);
                    CHECK(calls_n == 1 && calls[0].port == MDM_QRTR_SECOND && call_sound() == 2);
                    two.first_voice =
                        true; /* told whose it is: each list is its card's, and the numbers are each card's own */
                    calls_read(p, MDM_QRTR_CLIENT, both, 8, 0, 0);
                    CHECK(calls_n == 2);
                    calls_read(p, MDM_QRTR_CLIENT, NULL, 0, 0, 0);
                    calls_read(p, MDM_QRTR_SECOND, NULL, 0, 0, 0);
                    CHECK(calls_n == 0);
                }
                phone_ask(MDM_PHONE_DIAL, ID_CALLEE);
                phone_step(p);
                CHECK(modem.dials2 == 1 && modem.asked[9][0x20] == dialled && phone.dial == MDM_DIAL_DONE);
                modem.call2 = 0;
                voice_list(p);
                phone_ask(MDM_PHONE_LINE_1, "");
                phone_step(p);
                CHECK(phone.line == 1 && line_port() == MDM_QRTR_CLIENT && card_port() == MDM_QRTR_SECOND &&
                      slot_kept == (2 | 1 << 8));
                phone_ask(MDM_PHONE_LINE_ANY, "");
                phone_step(p);
                CHECK(phone.line == 0 && line_port() == MDM_QRTR_SECOND && slot_kept == 2);
                phone.dial = 0;
                modem.call_state = call_was;
                voice_list(p);
            }
            { /* the second card's IMS asks our second instance for its network: a client of its own, mux 4; the first's untouched */
                static uint8_t ask2[] = {0,    0x44, 0x12, 0x20, 0,    56,   0,    0x11, 4,   0,    1,    0,   0,
                                         0,    0x01, 28,   0,    11,   'i',  'm',  's',  'a', 'p',  'n',  '.', 't',
                                         'e',  's',  't',  0,    0,    0,    0,    2,    0,   0,    0,    0,   0,
                                         0,    0,    2,    0,    0,    0,    0x10, 4,    0,   0x0a, 0x03, 0,   0,
                                         0x12, 4,    0,    0x02, 0x00, 0xcd, 0xab, 0x13, 1,   0,    1};
                uint8_t pk[16 + 64] = {3, 1, 0, 0, sizeof(ask2), 0, 0, 0, 3, 0, IMS_PORT + 1, 0, 1, 0, 0x12, 0x40};
                struct ims_net first = ims_start;
                struct mdm_dcm first_dcm = dcm, dcm_was = dcm;
                uint32_t count = modem.dcm_count = 10;
                memcpy(pk + 16, ask2, sizeof(ask2));
                mdm_qrtr_packet(&qrtr, pk, 16 + ((sizeof(ask2) + 3) & ~3u));
                CHECK(modem.dcm_count == count + 1 && modem.dcm_got[count][17] == MDM_DCM_PDP2 && dcm2.activate &&
                      dcm2.word12 == 0xabcd0002u);
                ims_network(p, &r2, &ims_second);
                CHECK(ims_second.on && (modem.binds2 & 32) && qrtr.client == MDM_QRTR_CLIENT);
                for (int i = 0; i < 100 && ims_second.on; i++) {
                    run_host_events();
                    ims_wait(p, &ims_second);
                }
                CHECK(!ims_second.on && modem.ims2 == 1 && modem.dcm_count == count + 2 &&
                      ims_second.handle == 0x88000002u && dcm2.text[0]);
                CHECK(memcmp(&first, &ims_start, sizeof(first)) == 0 && memcmp(&first_dcm, &dcm, sizeof(dcm)) == 0);
                ims_close(p, &ims_second);
                CHECK(modem.stops2 == 2 && !dcm2.text[0]);
                /* the first card's request comes to the same service: it is the first's, answered from there;
                   an end by its network's number, too */
                count = modem.dcm_count = 10;
                first_dcm = dcm2;
                ask2[10] = 0;
                memcpy(pk + 16, ask2, sizeof(ask2));
                mdm_qrtr_packet(&qrtr, pk, 16 + ((sizeof(ask2) + 3) & ~3u));
                CHECK(modem.dcm_count == count + 1 && modem.dcm_got[count][17] == MDM_DCM_PDP && dcm.activate &&
                      dcm.from == MDM_DCM_PORT2 && memcmp(&first_dcm, &dcm2, sizeof(dcm)) == 0);
                dcm.activate = false;
                for (int second = 0; second < 2; second++) {
                    uint8_t end[16 + 20] = {3,
                                            1,
                                            0,
                                            0,
                                            18,
                                            0,
                                            0,
                                            0,
                                            3,
                                            0,
                                            IMS_PORT + 1,
                                            0,
                                            1,
                                            0,
                                            0x12,
                                            0x40,
                                            0,
                                            0x45,
                                            0x12,
                                            0x21,
                                            0,
                                            11,
                                            0,
                                            0x01,
                                            1,
                                            0,
                                            (uint8_t)(second ? MDM_DCM_PDP2 : MDM_DCM_PDP),
                                            0x10,
                                            4,
                                            0,
                                            9,
                                            0,
                                            0,
                                            0};
                    dcm.close = dcm2.close = false;
                    mdm_qrtr_packet(&qrtr, end, sizeof(end));
                    CHECK(dcm.close == !second && dcm2.close == !!second);
                }
                dcm.close = dcm2.close = false;
                dcm = dcm_was;
            }
            /* the second card pulled: back to the first */
            modem.card2 = modem.second = modem.dual = false;
            modem.searches = 0;
            slot_want = 0;
            slot_kept = 0;
            for (int i = 0; i < 3; i++)
                poll_modem(p, &r2);
            CHECK(cell.slot == 1 && card_port() == MDM_QRTR_CLIENT && two.reg[1] == 0 && cell.reg == MDM_REG_HOME &&
                  slot_auto == 0);
            CHECK(other.ready == MDM_READY_NO_SIM && !other.iccid[0] && !other.subscriber_id[0] && !other.home_id[0] &&
                  other.reg == MDM_REG_DEREGISTERED);
            modem.provisions = provisions;
            modem.files = files;
            phone.calls = calls_were;
            modem.bound = bound_was;
            modem.app_state = state_was;
            modem.searches = searches_was;
            cell.activation = act;
            modem.mode = mode_was;
            run.r = run_was;
            run.p = run_p_was;
            host_platform.slot_keep = NULL;
            phone_tells = tells_were;
            printf("ok two cards and 5G\n");
        }
        /* one that is: the number alone goes to the modem; the call is there, dialling, out */
        phone_ask(MDM_PHONE_DIAL, ID_CALLEE);
        phone_step(p);
        CHECK(phone.dial == MDM_DIAL_DONE && modem.asked[9][0x20] == 1 && strcmp(modem.dialled, ID_CALLEE) == 0 &&
              phone_asked == 0);
        CHECK(voice_list(p) && calls_n == 1 && calls[0].state == 1 && calls[0].direction == 1 && !call_sound());
        phone_tell(p);
        CHECK(told_phone.calls == 1 && told_phone.call[0].id == 5 && told_phone.call[0].state == 1 &&
              told_phone.call[0].direction == 1 && told_phone.dial == MDM_DIAL_DONE &&
              told_phone.ims == ims_registration && phone_tells == 1);
        phone_tell(p);
        CHECK(phone_tells == 1); /* (nothing changed: not told again) */
        /* the other party's number goes to the dialer's own request, and only there (the log is looked through
           for it at the end of all tests); without a taker it is not read; the state does not hold it */
        CHECK(party_tells == 0 && calls[0].n == 0 && !has(&told_phone, sizeof(told_phone), ID_CALLER));
        host_platform.party_tell = w_party_tell;
        voice_list(p);
        phone_tell(p);
        CHECK(party_tells == 1 && phone_tells == 1 && told_parties.call[0].id == 5 && told_parties.call[0].how == 0 &&
              told_parties.call[0].n == sizeof(ID_CALLER) - 1 && !strcmp(told_parties.call[0].number, ID_CALLER));
        {
            /* withheld; a length past the answer's end; a call that is not there: nothing is taken */
            static const uint8_t hidden[] = {1, 5, 1, 3, '5', '5', '5'}, cut[] = {1, 5, 0, 9, '5', '5'},
                                 no_call[] = {1, 6, 0, 2, '5', '5'}, odd[] = {1, 5, 0, 5, '+', 'a', '5', 0, '6'};
            uint8_t longest[4 + 200] = {1, 5, 0, 200};
            memset(longest + 4, '7', 200);
            calls[0].n = 0;
            calls[0].how = 2;
            memset(calls[0].who, 0, sizeof(calls[0].who));
            calls_who(calls[0].port, cut, sizeof(cut));
            calls_who(calls[0].port, no_call, sizeof(no_call));
            calls_who(MDM_QRTR_SECOND, odd, sizeof(odd));
            CHECK(calls[0].n == 0 && calls[0].how == 2);
            calls_who(calls[0].port, hidden, sizeof(hidden));
            CHECK(calls[0].n == 0 && calls[0].how == 1);
            calls_who(calls[0].port, odd, sizeof(odd));
            CHECK(calls[0].n == 3 && !strcmp(calls[0].who, "+56"));
            calls[0].n = 0;
            calls_who(calls[0].port, longest, sizeof(longest));
            CHECK(calls[0].n == MDM_PARTY_DIGITS && calls[0].who[MDM_PARTY_DIGITS] == 0);
            voice_list(p);
        }
        party_tells = 0;
        /* a second dial while it is there is not sent */
        phone_ask(MDM_PHONE_DIAL, ID_CALLEE);
        phone_step(p);
        CHECK(phone.dial == MDM_DIAL_BUSY && modem.asked[9][0x20] == 1);
        /* the modem's own word of the call: alerting (its sound is wanted from here on), talking */
        memset(pk2, 0, sizeof(pk2));
        pk2[0] = 3;
        pk2[1] = 1;
        p32(pk2 + 4, size);
        pk2[8] = 3;
        pk2[10] = 0x36;
        pk2[12] = 1;
        pk2[15] = 0x40;
        pk2[16] = 4;
        pk2[17] = 3;
        pk2[19] = 0x2e;
        pk2[21] = 3 + 8;
        memcpy(pk2 + 23, "\x01\x08\x00\x01\x05\x05\x02\x01\x04\x00\x00", 11);
        mdm_qrtr_packet(&qrtr, pk2, 16 + ((size + 3) & ~3u));
        modem.call_state = 5;
        CHECK(events_take(p) && calls_n == 1 && calls[0].state == 5 && call_sound());
        pk2[28] = 3;
        modem.call_state = 3;
        mdm_qrtr_packet(&qrtr, pk2, 16 + ((size + 3) & ~3u));
        CHECK(events_take(p) && calls[0].state == 3 && call_sound());
        /* keys in the talking call: each started and ended at the modem and counted, a thing that is no key
           refused, none of them said */
        {
            static const uint8_t no_key[5] = {0x01, 0x02, 0x00, 5, 'A'};
            CHECK(mdm_key_allowed('0') && mdm_key_allowed('9') && mdm_key_allowed('*') && mdm_key_allowed('#') &&
                  !mdm_key_allowed('A') && !mdm_key_allowed('+') && !mdm_key_allowed(0));
            CHECK(mdm_qmi_request(&qrtr, 9, 0x0029, no_key, sizeof(no_key)) == EINVAL && modem.asked[9][0x29] == 0);
        }
        phone_ask(MDM_PHONE_KEYS, "7#x");
        phone_step(p);
        CHECK(keys_n == 2 && keys_failed == 1 && phone_asked == 0);
        CHECK(keys_step(p) && modem.asked[9][0x29] == 1 && modem.key == '7' && modem.key_on && key_on && keys_n == 1 &&
              keys_sent == 1);
        CHECK(!keys_step(p) && modem.key_on); /* (the key is held for 150 ms) */
        keys_at = 0;
        CHECK(keys_step(p) && modem.asked[9][0x2a] == 1 && !modem.key_on && !key_on);
        CHECK(!keys_step(p)); /* (100 ms to the next) */
        keys_at = 0;
        CHECK(keys_step(p) && modem.key == '#' && keys_sent == 2 && keys_n == 0 && keys[0] == 0 && keys[1] == 0);
        keys_at = 0;
        CHECK(keys_step(p) && modem.asked[9][0x2a] == 2 && !keys_step(p));
        phone_tell(p);
        CHECK((told_phone.sound >> 24 & 15) == 2 && told_phone.sound >> 28 == 1 && !has(said, said_n, "7#"));
        /* hung up from here */
        phone_ask(MDM_PHONE_END, NULL);
        phone_step(p);
        CHECK(modem.call_state == 0 && modem.asked[9][0x21] == 2 && voice_list(p) && calls_n == 0 && !call_sound());
        /* keys with no talking call are not kept for the next one */
        phone_ask(MDM_PHONE_KEYS, "12");
        phone_step(p);
        CHECK(keys_n == 0 && keys_failed == 3 && !keys_step(p) && modem.asked[9][0x29] == 2);
        /* an incoming one wants its sound only once it is answered; answered from here */
        modem.call_state = 2;
        CHECK(voice_list(p) && calls[0].direction == 2 && !call_sound());
        phone_ask(MDM_PHONE_ANSWER, NULL);
        phone_step(p);
        CHECK(modem.call_state == 3 && voice_list(p) && call_sound());
        /* another call comes: nothing changes by a press that fits no call; answering takes it and holds the first;
           swapped; the other one ended; with one call left there is no other to end */
        phone_ask(MDM_PHONE_DROP_OTHER, NULL);
        phone_step(p);
        CHECK(modem.asked[9][0x31] == 0 && has(said, said_n, "calls not changed (1)"));
        modem.second_state = 7;
        CHECK(voice_list(p) && calls_n == 2 && calls[1].state == 7);
        phone_ask(MDM_PHONE_ANSWER, NULL);
        phone_step(p);
        CHECK(modem.managed == 3 && modem.second_state == 6 && modem.asked[9][0x31] == 1 && voice_list(p) &&
              calls[1].state == 6 && call_sound());
        phone_ask(MDM_PHONE_SWAP, NULL);
        phone_step(p);
        CHECK(modem.managed == 3 && modem.asked[9][0x31] == 2);
        phone_ask(MDM_PHONE_DROP_THIS, NULL);
        phone_step(p);
        CHECK(modem.managed == 2 && modem.second_state == 0 && modem.asked[9][0x31] == 3);
        modem.second_state = 7;
        phone_ask(MDM_PHONE_DROP_OTHER, NULL);
        phone_step(p);
        CHECK(modem.managed == 1 && modem.second_state == 0 && modem.asked[9][0x31] == 4 && voice_list(p) &&
              calls_n == 1);
        phone_ask(MDM_PHONE_DROP_THIS, NULL);
        phone_step(p);
        CHECK(modem.asked[9][0x31] == 4 && modem.call_state == 3);
        phone_ask(MDM_PHONE_END, NULL);
        phone_step(p);
        CHECK(modem.call_state == 0 && voice_list(p) && !call_sound());
        /* a dial the modem refuses, one it does not answer */
        modem.dial_refuse = 0x5e;
        phone_ask(MDM_PHONE_DIAL, ID_CALLEE);
        phone_step(p);
        CHECK(phone.dial == MDM_DIAL_REFUSED && phone.dial_error == 0x5e && modem.call_state == 0);
        modem.dial_refuse = 0;
        /* a call out that the modem made an emergency call is ended at once */
        modem.call_state = 1;
        modem.call_out = 1;
        modem.call_kind = 9;
        CHECK(voice_list(p) && calls[0].kind == 9);
        calls_guard(p);
        CHECK(modem.call_state == 0 && has(said, said_n, "(an emergency call): ENDED, result 0"));
        CHECK(voice_list(p) && calls_n == 0);
        /* the loudspeakers asked for, and the earpiece again */
        phone_ask(MDM_PHONE_SPEAKER, NULL);
        phone_step(p);
        CHECK(speaker);
        phone_ask(MDM_PHONE_EARPIECE, NULL);
        phone_step(p);
        CHECK(!speaker);
        CHECK(!has(said, said_n, ID_CALLEE) && !has(&r, sizeof(r), ID_CALLEE) &&
              !has(&phone, sizeof(phone), ID_CALLEE) && !has(qrtr.reply, sizeof(qrtr.reply), ID_CALLEE));
    }
    {
        /* the DSP's road: nothing while its channel is closed; the hello when it opens; its request answered; the
           driver of the DSP told the run and whether a call wants its sound; again a hello after it closed */
        static uint8_t ask[24 + 16];
        mdm_sat_init(&sat, p, &mhi);
        run_id = 0x1235;
        host_platform.bar_address = 0x40100000ull;
        host_platform.dma_start = 0;
        host_platform.dma_stop = 0xffffffffull;
        CHECK(!sat_step(p)); /* (no road: the functions are not there) */
        host_platform.sat_open = w_sat_open;
        host_platform.sat_take = w_sat_take;
        host_platform.sat_give = w_sat_give;
        host_platform.sat_call = w_sat_call;
        sat_step(p);
        CHECK(sat_given == 0 && !sat.hello && sat_calls == 1 && sat_run == 0x1235 && !sat_sound);
        sat_is_open = true;
        CHECK(sat_step(p) && sat_given == 1 && sat_last_n == 72 && sat_last[4] == 0xe && sat.hello);
        CHECK(!sat_step(p) && sat_given == 1);
        ask[0] = 1;
        ask[4] = 0xc;
        ask[6] = 9;
        ask[8] = 0xff;
        ask[9] = 0xff;
        ask[10] = 16;
        ask[24 + 14] = 0x12;
        ask[24 + 15] = 50;
        sat_pending = ask;
        sat_pending_n = sizeof(ask);
        CHECK(sat_step(p) && sat_given == 2 && sat_last_n == 40 && sat_last[4] == 0xe && sat_last[8] == 9 &&
              sat_last[24 + 11] == 1 && sat_commands == 1);
        modem.call_state = 3;
        CHECK(voice_list(p) && call_sound());
        sat_step(p);
        CHECK(sat_sound && sat_of == 1 && sat_calls == 2 && phone.sound == 1 && !sat_spk);
        { /* a call of the second card has the second subscription's voice; the one talked on goes before a held one */
            uint32_t port = calls[0].port, state = calls[0].state;
            calls[0].port = MDM_QRTR_SECOND;
            CHECK(call_sound() == 2);
            calls[0].state = 6;
            CHECK(call_sound() == 2);
            calls[1] = calls[0];
            calls[1].port = port;
            calls[1].state = 3;
            calls_n = 2;
            CHECK(call_sound() == 1);
            calls_n = 1;
            calls[0].state = 2;
            calls[0].direction = 2;
            CHECK(call_sound() == 0);
            calls[0].state = (uint8_t)state;
            calls[0].port = port;
            CHECK(call_sound() == 1);
        }
        /* hands-free asked in the call reaches the DSP's driver; the call's end puts the earpiece back */
        phone_ask(MDM_PHONE_SPEAKER, NULL);
        phone_step(p);
        sat_step(p);
        CHECK(sat_sound && sat_spk && sat_calls == 3 && speaker);
        modem.call_state = 0;
        CHECK(voice_list(p));
        sat_step(p);
        CHECK(!sat_sound && !sat_spk && sat_calls == 4 && !speaker);
        sat_is_open = false;
        sat_step(p);
        CHECK(!sat.hello && sat_given == 2);
        sat_is_open = true;
        sat_at = 0;
        CHECK(sat_step(p) && sat_given == 3 && sat.hellos == 2);
        host_platform.sat_open = NULL;
        printf("ok (%u arrivals acknowledged, %u dials reached the modem, %u calls ended, %u answers to the DSP)\n",
               modem.ack_n, modem.asked[9][0x20], modem.asked[9][0x21], sat.answers);
    }
    CHECK(has(said, said_n, "voice: call 5 state 2") && has(said, said_n, "voice: call 5 answered: result 0") &&
          has(said, said_n, "voice: call 5 ended: result 0") && !has(qrtr.reply, sizeof(qrtr.reply), ID_CALLER));
    {
        /* why the network refuses: said once, with numbers only; an answer without a refusal says "not said" */
        uint32_t before, asked = modem.asked[3][0x4d];
        refusal_look(p);
        CHECK(has(said, said_n, "nas refusal: result 0 error 0; card 255\n"));
        modem.refused = true;
        refusal_look(p);
        CHECK(has(said, said_n,
                  "nas refusal: result 0 error 0; card 1; WCDMA service 0; LTE service 1 forbidden 0 refused 2/11\n"));
        before = said_n;
        refusal_look(p);
        CHECK(said_n == before && modem.asked[3][0x4d] == asked + 3 && !has(qrtr.reply, sizeof(qrtr.reply), "00101"));
        modem.refused = false;
        printf("ok (the refusal is said once, in numbers)\n");
    }
    {
        /* Wi-Fi calling's first step. With no Wi-Fi device, and with one that said nothing: nothing is sent.
           A link told: the reverse link is bound (mux 18, reversed) from its own client and asked for requests, then
           the modem is told the access point, the address, one name server and the name; nothing of them is said. */
        static const uint8_t ap[6] = {0x02, 0x9a, 0x4b, 0x7c, 0x11, 0xfe};
        static const uint8_t want[] = {0x01, 6, 0,   0x02, 0x9a, 0x4b, 0x7c, 0x11, 0xfe, 0x10, 4,   0,
                                       23,   1, 168, 192,  0x13, 4,    0,    1,    1,    168,  192, 0x1b,
                                       8,    0, 7,   'H',  'o',  'm',  'e',  'N',  'e',  't'};
        uint8_t pk[16 + 64], frame[4 + 64];
        uint32_t size, before = said_n, asked = modem.asked[1][0xa2], given = pout_count, other = data.other_mux;
        CHECK(!wifi_step(p, &r) && modem.asked[0x2a][0x20] == 0);
        host_platform.wifi_take = w_wifi_take;
        CHECK(!wifi_step(p, &r) && modem.asked[0x2a][0x20] == 0 && modem.asked[1][0x8d] == 0 && said_n == before);
        wifi_said.state = 1;
        memcpy(wifi_said.ap, ap, 6);
        wifi_said.address = 192u << 24 | 168u << 16 | 1u << 8 | 23;
        wifi_said.dns[0] = 192u << 24 | 168u << 16 | 1u << 8 | 1;
        wifi_said.ssid_n = 7;
        memcpy(wifi_said.ssid, "HomeNet", 7);
        CHECK(wifi_step(p, &r) && modem.rev_binds == MDM_REV_PORTS && modem.rev_told == MDM_REV_PORTS &&
              modem.rev_families == MDM_REV_PORTS && modem.asked[1][0xa2] == asked + MDM_REV_PORTS && rev_state == 1 &&
              rev_bound == 0xff && !wifi_full && modem.wifi_ups == 1 && modem.wifi_n == sizeof(want) &&
              memcmp(modem.wifi_tlvs, want, sizeof(want)) == 0 && wifi_state == 1 && modem.asked[0x2a][0x23] == 1 &&
              qrtr.client == MDM_QRTR_CLIENT && wifi.state == 0 && wifi.address == 0);
        CHECK(
            has(said, said_n,
                "wifi calling: reverse links, mux 18-21, IPv4 and IPv6 clients: bound 0xff of 0xff, family taken by 8; 0 steps refused (first: client 0 step 0 error 0)\n") &&
            has(said, said_n, "wifi calling: that was told not in full: not asked\n") &&
            has(said, said_n,
                "wifi calling: the modem told that Wi-Fi is up: result 0 error 0 (address kind 1, 1 name servers, a name of 7 letters)\n") &&
            has(said, said_n,
                "wifi calling: the modem's Wi-Fi preference: result 0 error 0, value 1 (-1 not said)\n") &&
            !has(said, said_n, "HomeNet") && !has(said, said_n, "192.168") && !has(&r, sizeof(r), "HomeNet"));
        /* the modem asks for a reverse link (to the first reverse client): said in numbers; nobody holds the pipe:
         * not answered */
        memset(pk, 0, sizeof(pk));
        size = 7 + 7 + 7 + 5 + 4 + 7;
        pk[0] = 3;
        pk[1] = 1;
        p32(pk + 4, size);
        pk[8] = 3;
        pk[10] = 0x31;
        pk[12] = 1;
        pk[14] = 0x08;
        pk[15] = 0x40;
        pk[16] = 4;
        pk[17] = 7;
        pk[19] = 0x8e;
        pk[21] = (uint8_t)(size - 7);
        pk[23] = 0x01;
        pk[24] = 4;
        p32(pk + 26, 1);
        pk[30] = 0x02;
        pk[31] = 4;
        p32(pk + 33, 0x55667788);
        pk[37] = 0x10;
        pk[38] = 2;
        pk[40] = 0x20;
        pk[41] = 0x80;
        pk[42] = 0x11;
        pk[43] = 1;
        pk[45] = 0;
        pk[46] = 0x12;
        pk[47] = 4;
        p32(pk + 49, 192u << 24 | 168u << 16 | 1u << 8 | 23);
        mdm_qrtr_packet(&qrtr, pk, 16 + ((size + 3) & ~3u));
        CHECK(events_take(p) && !events_take(p) && rev_asks == 1 && modem.asked[1][0x90] == 0 &&
              modem.asked[1][0x8f] == 0);
        CHECK(has(
            said, said_n,
            "wifi calling: reverse link request 1, client 0 (mux 18, IPv4): status 1, technology 0x8020, shared 0, IPv4 given, IPv6 none; "
            "nobody holds the pipe: not answered\n"));
        /* what the modem sends on the reverse link is counted by kind and goes nowhere: a key exchange, a name
         * question */
        memset(frame, 0, sizeof(frame));
        frame[1] = MDM_REV_MUX;
        frame[3] = 28;
        frame[4] = 0x45;
        frame[13] = 17;
        frame[26] = 500 >> 8;
        frame[27] = 500 & 0xff;
        mdm_data_packet(&data, frame, 4 + 28);
        frame[26] = 0;
        frame[27] = 53;
        mdm_data_packet(&data, frame, 4 + 28);
        CHECK(data.rev_packets == 2 && data.rev_kind[1] == 1 && data.rev_kind[0] == 1 && data.rev_bytes == 56 &&
              pout_count == given && data.other_mux == other && data.rev_dropped == 2 && data.rev_carried == 0);
        rev_at = 0;
        CHECK(
            !wifi_step(p, &r) &&
            has(said, said_n,
                "wifi calling: reverse links: 2 packets from the modem (56 bytes): 1 name server, 1 key exchange, 0 port 4500, 0 other; "
                "0 carried, 2 dropped; 0 back\n"));
        /* a telling the modem refuses changes nothing; the link gone is told with nothing else; the bind is not
         * redone */
        wifi_said.state = 1;
        memcpy(wifi_said.ap, ap, 6);
        wifi_said.address = 10u << 24 | 5;
        modem.wifi_refuse = 0x30;
        CHECK(wifi_step(p, &r) && modem.wifi_ups == 1 && wifi_state == 1 && modem.rev_binds == MDM_REV_PORTS);
        modem.wifi_refuse = 0;
        wifi_said.state = 2;
        CHECK(wifi_step(p, &r) && modem.wifi_gones == 1 && wifi_state == 2 && modem.rev_binds == MDM_REV_PORTS &&
              has(said, said_n, "wifi calling: the modem told that Wi-Fi is gone: result 0 error 0\n"));
        printf("ok (Wi-Fi told to the modem %u times, gone %u, %u reverse link request said)\n", modem.wifi_ups,
               modem.wifi_gones, rev_asks);
        /* The first telling also asked for the data systems' changes, once, and said the systems. */
        CHECK(
            modem.sys_told == 1 && sys_told == 1 && modem.wifi_switch == 0 && modem.wifi_quality == 0 &&
            modem.wifi_able == 0 &&
            has(said, said_n, "wifi calling: asked to be told when the data systems change: result 0 error 0\n") &&
            has(said, said_n,
                "wifi calling: data systems (asked): 1: 0/5, -1/-1, -1/-1 (network/technology, -1 none); first's options 0; "
                "0 access points, 0 with WLAN, 0 WLAN first\n"));
        /* A link told with "also the switch": only that is added. With all three: all three, each once more. */
        wifi_said.state = 1;
        memcpy(wifi_said.ap, ap, 6);
        wifi_said.address = 10u << 24 | 5;
        wifi_said.also = MDM_WIFI_SWITCH;
        CHECK(wifi_step(p, &r) && modem.wifi_ups == 2 && modem.wifi_switch == 1 && modem.wifi_quality == 0 &&
              modem.wifi_able == 0 &&
              has(said, said_n,
                  "wifi calling: also told: the Wi-Fi switch is on: 0/0; Wi-Fi service capability 1: "
                  "-1/0 (result/error, -1 not told)\n"));
        modem.wlan_seen = true;
        wifi_said.state = 1;
        memcpy(wifi_said.ap, ap, 6);
        wifi_said.address = 10u << 24 | 5;
        wifi_said.also = MDM_WIFI_SWITCH | MDM_WIFI_QUALITY | MDM_WIFI_ABLE;
        CHECK(
            wifi_step(p, &r) && modem.wifi_ups == 3 && modem.wifi_switch == 2 && modem.wifi_quality == 0 &&
            modem.wifi_able == 1 && modem.questions == 1 && quality_heard && quality_good && !quality_due &&
            has(said, said_n,
                "wifi calling: first told: questions for the Wi-Fi's quality wanted: 0/0; the link is good\n") &&
            modem.sys_told == 1 && wifi.also == 0 &&
            has(said, said_n,
                "wifi calling: also told: the Wi-Fi switch is on: 0/0; Wi-Fi service capability 1: "
                "0/0 (result/error, -1 not told)\n") &&
            has(said, said_n,
                "wifi calling: data systems (asked): 2: 2/5, 0/3, -1/-1 (network/technology, -1 none); first's options 0x40; "
                "2 access points, 1 with WLAN, 1 WLAN first\n") &&
            !has(said, said_n, "apnone"));
        {
            /* the modem's question for the quality is answered once per profile, with its token: met as long
               as the program says so, not met after a telling without it; a question for nothing is not answered; the
               operator's code in it is not said */
            static uint8_t pk5[16 + 7 + 64];
            uint8_t *m = pk5 + 16;
            uint32_t size = 7 + 11 + 9 + 11, ups = modem.wifi_ups;
            memset(pk5, 0, sizeof(pk5));
            pk5[0] = 3;
            pk5[1] = 1;
            p32(pk5 + 4, size);
            pk5[8] = 3;
            pk5[10] = 0x3c;
            pk5[12] = 1;
            pk5[14] = 0x00;
            pk5[15] = 0x40;
            m[0] = 4;
            m[1] = 31;
            m[3] = 0x3f;
            m[5] = (uint8_t)(size - 7);
            m[7] = 0x01;
            m[8] = 8;
            m[10] = 1;
            m[14] = 6; /* bits 0, 33 and 34 */
            m[18] = 0x10;
            m[19] = 6;
            m[21] = 5;
            memcpy(m + 22, "\4\5\4\0\0", 5);
            m[27] = 0x11;
            m[28] = 8;
            m[30] = 7;
            m[34] = 1;
            mdm_qrtr_packet(&qrtr, pk5, 16 + ((size + 3) & ~3u));
            CHECK(
                events_take(p) && quality_due && modem.wifi_quality == 0 &&
                has(said, said_n,
                    "wifi calling: the modem asks for the Wi-Fi's quality: profiles 0x0000000600000001, with a token\n"));
            CHECK(wifi_step(p, &r) && !quality_due && modem.wifi_quality == 3 && modem.quality[0] == 1 << 1 &&
                  modem.quality[1] == 5 << 1 && modem.quality[2] == 6 << 1 &&
                  has(said, said_n,
                      "wifi calling: the Wi-Fi's quality answered: met, 3 profiles, 0 refused (error 0)\n"));
            CHECK(quality_profile(2) == 3 && quality_profile(3) == 36 && quality_profile(9) == 42 &&
                  quality_profile(10) == 0 && quality_profile(31) == 0 && quality_profile(32) == 4 &&
                  quality_profile(63) == 35);
            wifi_said.state = 1;
            memcpy(wifi_said.ap, ap, 6);
            wifi_said.address = 10u << 24 | 5;
            wifi_said.also = MDM_WIFI_STATION;
            modem.wifi_quality = 0;
            CHECK(wifi_step(p, &r) && modem.wifi_ups == ups + 1 && quality_due && !quality_good && wifi_step(p, &r) &&
                  modem.wifi_quality == 3 && modem.quality[0] == (1 << 1 | 1) && modem.quality[2] == (6 << 1 | 1) &&
                  has(said, said_n,
                      "wifi calling: the Wi-Fi's quality answered: not met, 3 profiles, 0 refused (error 0)\n"));
            m[1] = 32;
            m[10] = 0;
            m[14] = 0;
            mdm_qrtr_packet(&qrtr, pk5, 16 + ((size + 3) & ~3u));
            CHECK(events_take(p) && !quality_due && !quality_asked && modem.wifi_quality == 3);
        }
        /* "only look" tells nothing and says where things stand */
        wifi_said.state = 3;
        before = modem.asked[0x2a][0x20] + modem.asked[0x2a][0x21];
        CHECK(
            wifi_step(p, &r) && modem.asked[0x2a][0x20] + modem.asked[0x2a][0x21] == before && wifi_state == 1 &&
            has(said, said_n,
                "wifi calling: now: told 1 (1 up, 2 gone; in full 0), reverse clients 0xff, 1 requests, 0 answers \"it works\", the pipe not held, "
                "0 odd records, 0 changes lost\n") &&
            has(said, said_n,
                "wifi calling: now: packets from the modem 2 (0 carried, 2 dropped), to it 0 (0 dropped)\n"));
        /* the modem says its systems changed: a short one is said from what it carries; one too long to keep is a
           notice, and the systems are read */
        {
            static const uint8_t short_one[3 + 17] = {0x10, 17, 0, 1, 2, 0, 0, 0, 5};
            static uint8_t pk2[16 + 7 + MDM_QMI_EVENT + 8];
            uint32_t reads = modem.asked[0x2a][0x24];
            memset(pk2, 0, sizeof(pk2));
            pk2[0] = 3;
            pk2[1] = 1;
            p32(pk2 + 4, 7 + sizeof(short_one));
            pk2[8] = 3;
            pk2[10] = 0x3c;
            pk2[12] = 1;
            pk2[14] = 0x00;
            pk2[15] = 0x40;
            pk2[16] = 4;
            pk2[17] = 9;
            pk2[19] = 0x26;
            pk2[21] = sizeof(short_one);
            memcpy(pk2 + 23, short_one, sizeof(short_one));
            mdm_qrtr_packet(&qrtr, pk2, 16 + ((7 + (uint32_t)sizeof(short_one) + 3) & ~3u));
            CHECK(
                events_take(p) &&
                has(said, said_n,
                    "wifi calling: data systems (said by the modem): 1: 2/5, -1/-1, -1/-1 (network/technology, -1 none); "
                    "first's options 0; 0 access points, 0 with WLAN, 0 WLAN first\n") &&
                modem.asked[0x2a][0x24] == reads && !sys_changed);
            memset(pk2 + 16, 0, sizeof(pk2) - 16);
            p32(pk2 + 4, 7 + (MDM_QMI_EVENT + 1));
            pk2[16] = 4;
            pk2[17] = 10;
            pk2[19] = 0x26;
            pk2[21] = (uint8_t)(MDM_QMI_EVENT + 1);
            pk2[22] = (MDM_QMI_EVENT + 1) >> 8;
            pk2[23] = 0x11;
            pk2[24] = (uint8_t)(MDM_QMI_EVENT - 2);
            pk2[25] = (MDM_QMI_EVENT - 2) >> 8;
            mdm_qrtr_packet(&qrtr, pk2, 16 + ((7 + (MDM_QMI_EVENT + 1) + 3) & ~3u));
            CHECK(events_take(p) && sys_changed == 1 && modem.asked[0x2a][0x24] == reads && qrtr.event_dropped == 0);
            CHECK(wifi_step(p, &r) && !sys_changed && modem.asked[0x2a][0x24] == reads + 1 &&
                  has(said, said_n, "wifi calling: data systems (after a change): 2: 2/5, 0/3, -1/-1"));
        }
        {
            /* each telling also asked which carrier configuration is selected. Its answer comes by itself:
               the active id is kept, its information asked once, and that answer said in numbers (no description). */
            static uint8_t pk3[16 + 7 + 64];
            uint8_t *m = pk3 + 16;
            uint32_t asked = modem.asked[0x24][0x22], size;
            CHECK(asked >= 1 && pdc_step == 1 && modem.asked[0x24][0x28] == 0 && !pdc_next(p));
            memset(pk3, 0, sizeof(pk3));
            size = 7 + 5 + 3 + 21;
            pk3[0] = 3;
            pk3[1] = 1;
            p32(pk3 + 4, size);
            pk3[8] = 3;
            pk3[10] = 0x3d;
            pk3[12] = 1;
            pk3[14] = 0x00;
            pk3[15] = 0x40;
            m[0] = 4;
            m[1] = 11;
            m[3] = 0x22;
            m[5] = (uint8_t)(size - 7);
            m[7] = 0x01;
            m[8] = 2; /* error 0 */
            m[12] = 0x11;
            m[13] = 21;
            m[15] = 20;
            m[16] = 0xa1;
            m[35] = 0xb4;
            mdm_qrtr_packet(&qrtr, pk3, 16 + ((size + 3) & ~3u));
            CHECK(
                events_take(p) && pdc_step == 2 && pdc_id_n == 20 &&
                has(said, said_n,
                    "carrier config: selected: error 0; the active one's id has 20 bytes, one waiting to be activated 0 bytes (0: none)\n"));
            CHECK(wifi_step(p, &r) && modem.asked[0x24][0x28] == 1 && pdc_step == 3 && !pdc_next(p));
            memset(pk3 + 16, 0, sizeof(pk3) - 16);
            size = 7 + 5 + 7 + 3 + 9 + 7;
            p32(pk3 + 4, size);
            m[0] = 4;
            m[1] = 12;
            m[3] = 0x28;
            m[5] = (uint8_t)(size - 7);
            m[7] = 0x01;
            m[8] = 2;
            m[12] = 0x11;
            m[13] = 4;
            p32(m + 15, 51496);
            m[19] = 0x12;
            m[20] = 9;
            m[22] = 8;
            memcpy(m + 23, "SomeName", 8);
            m[31] = 0x13;
            m[32] = 4;
            p32(m + 34, 0x0a010838);
            mdm_qrtr_packet(&qrtr, pk3, 16 + ((size + 3) & ~3u));
            CHECK(
                events_take(p) && pdc_step == 0 && !has(said, said_n, "SomeName") &&
                has(said, said_n,
                    "carrier config: the active one: error 0, 51496 bytes, version 0xa010838, a description of 8 letters\n"));
        }
        {
            /* "this side picks the systems" and "it carries the packets" go out before "Wi-Fi is up", only when
               asked for; the modem's wish and a pick's result are said without the access points' names; "gone" takes
               both back; "only look" also says the services' numbers. */
            static uint8_t pk4[16 + 7 + 80];
            uint8_t *m = pk4 + 16;
            uint32_t ups = modem.wifi_ups, size;
            CHECK(modem.assist == 0 && modem.wishes == 0 && modem.carry == 0 && !carry_told && !assist_told);
            wifi_said.state = 1;
            memcpy(wifi_said.ap, ap, 6);
            wifi_said.address = 10u << 24 | 5;
            wifi_said.also = MDM_WIFI_SWITCH | MDM_WIFI_CARRY;
            CHECK(
                wifi_step(p, &r) && modem.wifi_ups == ups + 1 && modem.carry == 1 && modem.assist == 0 &&
                modem.wishes == 0 && carry_told &&
                has(said, said_n,
                    "wifi calling: first told: this side picks the systems: -1/0 (the modem's answer -1, -1); wishes wanted: -1/0; "
                    "it carries the packets: 0/0 (-1 not told, -2 no such service)\n"));
            wifi_said.state = 1;
            memcpy(wifi_said.ap, ap, 6);
            wifi_said.address = 10u << 24 | 5;
            wifi_said.also = 31;
            CHECK(
                wifi_step(p, &r) && modem.wifi_ups == ups + 2 && modem.carry == 1 && modem.assist == 1 &&
                modem.wishes == 1 && assist_told &&
                has(said, said_n,
                    "wifi calling: first told: this side picks the systems: 0/0 (the modem's answer 1, 3); wishes wanted: 0/0; "
                    "it carries the packets: 0/0 (-1 not told, -2 no such service)\n"));
            memset(pk4, 0, sizeof(pk4));
            size = 7 + 3 + 1 + (1 + 6 + 24) + (1 + 3 + 24);
            pk4[0] = 3;
            pk4[1] = 1;
            p32(pk4 + 4, size);
            pk4[8] = 3;
            pk4[10] = 0x3c;
            pk4[12] = 1;
            pk4[14] = 0x00;
            pk4[15] = 0x40;
            m[0] = 4;
            m[1] = 21;
            m[3] = 0x66;
            m[5] = (uint8_t)(size - 7);
            m[7] = 0x01;
            m[8] = (uint8_t)(size - 10);
            m[10] = 2;
            m[11] = 6;
            memcpy(m + 12, "apnone", 6);
            p32(m + 18, 2);
            p32(m + 22, 5);
            p32(m + 26, 0x400);
            m[42] = 3;
            memcpy(m + 43, "two", 3);
            p32(m + 46, 0);
            p32(m + 50, 3);
            p32(m + 54, 0x1000);
            mdm_qrtr_packet(&qrtr, pk4, 16 + ((size + 3) & ~3u));
            CHECK(
                events_take(p) && !has(said, said_n, "apnone") &&
                has(said, said_n,
                    "wifi calling: the modem's wish, 2 access points (letters:system/number/options): 6:2/5/0x400 3:0/3/0x1000\n"));
            memset(pk4 + 16, 0, sizeof(pk4) - 16);
            size = 7 + 3 + 4 + 1 + 6 + 4;
            p32(pk4 + 4, size);
            m[0] = 4;
            m[1] = 22;
            m[3] = 0x67;
            m[5] = (uint8_t)(size - 7);
            m[7] = 0x01;
            m[8] = 15;
            p32(m + 10, 0);
            m[14] = 6;
            memcpy(m + 15, "apnone", 6);
            p32(m + 21, 2);
            mdm_qrtr_packet(&qrtr, pk4, 16 + ((size + 3) & ~3u));
            CHECK(events_take(p) && !has(said, said_n, "apnone") &&
                  has(said, said_n, "wifi calling: a pick's result: 0, for an access point of 6 letters, system 2\n"));
            wifi_said.state = 3;
            CHECK(wifi_step(p, &r) && modem.carry == 1 && modem.assist == 1 &&
                  has(said, said_n, "wifi calling: services 1-") && has(said, said_n, " 49\n"));
            wifi_said.state = 2;
            CHECK(
                wifi_step(p, &r) && modem.carry == 0 && modem.assist == 0 && modem.wishes == 0 && !carry_told &&
                !assist_told && modem.questions == 0 && !quality_heard &&
                has(said, said_n, "wifi calling: taken back: questions for the Wi-Fi's quality wanted: 0/0\n") &&
                has(said, said_n,
                    "wifi calling: taken back: this side picks the systems: 0/0; wishes wanted: 0/0; it carries the packets: "
                    "0/0 (-1 was not told)\n"));
            wifi_said.state = 2; /* a second "gone" takes nothing back twice */
            before = modem.asked[0x49 & 0x3f][0x2b] + modem.asked[0x2a][0x65];
            CHECK(wifi_step(p, &r) && modem.asked[0x49 & 0x3f][0x2b] + modem.asked[0x2a][0x65] == before);
            printf("ok (first told and taken back: %u capability messages, %u picks-the-systems)\n",
                   modem.asked[0x49 & 0x3f][0x2b], modem.asked[0x2a][0x65]);
        }
        {
            /* a tried request goes out though the list of requests does not hold it, its answer is said in
               brief; a dump hides the names; a service that may not be tried is refused and nothing is sent */
            static const uint8_t two[8] = {0x12, 1, 0, 1, 0x14, 1, 0, 1};
            host_platform.try_take = w_try_take;
            CHECK(!try_step(p) && mdm_qmi_request(&qrtr, 0x2a, 0x0038, two, 8) == EINVAL && !qrtr.door);
            memset(&try_said, 0, sizeof(try_said));
            try_said.service = 0x2a;
            try_said.message = 0x0038;
            try_said.n = 8;
            memcpy(try_said.tlvs, two, 8);
            try_set = true;
            CHECK(try_step(p) && modem.tried == 1 && !qrtr.door &&
                  has(said, said_n, "try: 0x2a/0x0038 with 8 bytes: result 0 error 0; the answer's 7 bytes: 2=0\n"));
            modem.wlan_seen = true;
            memset(&try_said, 0, sizeof(try_said));
            try_said.service = 0x2a;
            try_said.message = 0x0024;
            try_said.show = 0x11;
            try_set = true;
            CHECK(
                try_step(p) && !has(said, said_n, "apnone") && !has(said, said_n, "61706e") &&
                has(said, said_n, "try: 0x2a/0x0024 with 0 bytes: result 0 error 0; the answer's ") &&
                has(said, said_n,
                    "try: TLV 0x11 of it, 62 bytes, the first 62 (letters and digits hidden): 0206............0202000000050000"));
            memset(&try_said, 0, sizeof(try_said));
            try_said.service = 1;
            try_said.message = 0x008f;
            try_set = true;
            before = modem.asked[1][0x8f];
            CHECK(try_step(p) && modem.asked[1][0x8f] == before &&
                  has(said, said_n, "try: 0x1/0x008f is not one that may be tried\n"));
            host_platform.try_take = NULL;
            printf("ok (a tried request, a dump with the names hidden, a refusal)\n");
        }
        { /* silent until a program asks; then three masks, an allowed message kept, another dropped, the masks taken back */
            uint8_t f[26], wire[64];
            uint32_t n, on_list = mdm_diag_allow_at(0);
            mdm_diag_init(&diag, p, &mhi); /* (as mdm_run does at the modem's start) */
            CHECK(!diag_step(p) && modem.diag_requests == 0);
            host_platform.diag_take = w_diag_take;
            host_platform.diag_keep = w_diag_keep;
            CHECK(!diag_step(p) && modem.diag_requests == 0);
            diag_set = 1;
            CHECK(diag_step(p) && diag.on && modem.diag_requests == 4 && modem.diag_masks_on == 3 &&
                  has(said, said_n, "diag: the modem is asked for the messages of subsystems 91, 5000 and 5005: 0\n"));
            memset(f, 0, sizeof(f));
            f[0] = 0x99;
            f[2] = 0x42;
            f[12] = (uint8_t)on_list;
            f[13] = (uint8_t)(on_list >> 8);
            f[14] = (uint8_t)(on_list >> 16);
            f[15] = (uint8_t)(on_list >> 24);
            f[18] = 9;
            f[22] = 1;
            n = mdm_diag_frame(wire, sizeof(wire), f, sizeof(f));
            mdm_receive(MDM_DIAG_DL, wire, n);
            f[12] ^= 0xff;
            f[15] = 0x77;
            n = mdm_diag_frame(wire, sizeof(wire), f, sizeof(f));
            mdm_receive(MDM_DIAG_DL, wire, n);
            CHECK(diag_kept == 2 && diag_last.kind == 1 && diag_last.n == 0 && diag_last.a[0] == 0 &&
                  diag_last.a[1] == 0); /* (the second: its number only) */
            CHECK(mdm_diag_allow_count() ? diag.kept == 1 && diag.bare == 1 : diag.kept == 0 && diag.bare == 2);
            diag_set = 3;
            CHECK(diag_step(p) && has(said, said_n, "diag: asking; 2 frames, "));
            diag_set = 2;
            CHECK(diag_step(p) && !diag.on && modem.diag_requests == 7 && modem.diag_masks_off == 3 &&
                  has(said, said_n, "diag: not asking; 2 frames, "));
            /* the trace stream on, sent, flushed and off; on and forgotten: off by itself */
            diag_set = 4;
            CHECK(diag_step(p) && diag.tracing && modem.diag_requests == 8 &&
                  has(said, said_n, "diag: the modem is asked for its trace stream on for clients 52 and 89: 0\n"));
            CHECK(!diag_step(p) && diag.tracing);
            diag_set = 5;
            CHECK(diag_step(p) && modem.diag_requests == 9);
            diag_set = 6;
            CHECK(diag_step(p) && modem.diag_requests == 12 && diag.tracing);
            trace_until = ms_now(p);
            CHECK(diag_step(p) && !diag.tracing && modem.diag_requests == 13 &&
                  has(said, said_n, "trace stream off: 0\n") && !diag_step(p));
            host_platform.diag_take = NULL;
            host_platform.diag_keep = NULL;
            printf(
                "ok (the debug reader: silent until asked, three masks, %u with numbers, %u by number only, the masks taken back)\n",
                diag.kept, diag.bare);
        }
        {
            /* "Wi-Fi is up" in full only while a program holds the pipe. What the modem says
               to a reverse client goes to that program whole; its answer and its read of the keys go to the modem
               from that client, and nothing of the keys is said; packets pass both ways on the reverse muxes only.
               The program gone for 10 s: the modem is told that Wi-Fi is gone. */
            static const uint8_t tail[] = {0x1f, 4, 0, 2, 0, 0, 0, 0x21, 4, 0, 2, 0, 0, 0, 0x24, 1, 0, 1};
            static const uint8_t done[13] = {0x90, 0, 0x01, 1, 0, 1, 0x02, 4, 0, 0x88, 0x77, 0x66, 0x55};
            static uint8_t pk5[16 + 7 + 64];
            uint8_t rec[16], *m = pk5 + 16, fr[4 + 64];
            uint32_t ups = modem.wifi_ups, gones = modem.wifi_gones, up = modem.up_frames, starts = modem.starts, size,
                     odd, carried, other;
            wifi_said.state = 1;
            memcpy(wifi_said.ap, ap, 6);
            wifi_said.address = 10u << 24 | 5;
            wifi_said.also = MDM_WIFI_STATION;
            CHECK(wifi_step(p, &r) && modem.wifi_ups == ups + 1 && !wifi_full && modem.wifi_n == 9 + 7 &&
                  has(said, said_n,
                      "wifi calling: that was told not in full: no program holds the pipe, or no reverse link\n"));
            host_platform.pipe_held = w_pipe_held;
            host_platform.pipe_give = w_pipe_give;
            host_platform.pipe_take = w_pipe_take;
            wifi_said.state = 1;
            memcpy(wifi_said.ap, ap, 6);
            wifi_said.address = 10u << 24 | 5;
            wifi_said.also = MDM_WIFI_STATION;
            CHECK(wifi_step(p, &r) && modem.wifi_ups == ups + 2 && !wifi_full && modem.wifi_n == 9 + 7);
            pipe_is_held = true;
            wifi_said.state = 1;
            memcpy(wifi_said.ap, ap, 6);
            wifi_said.address = 10u << 24 | 5;
            wifi_said.also = MDM_WIFI_STATION;
            CHECK(wifi_step(p, &r) && modem.wifi_ups == ups + 3 && wifi_full && wifi_state == 1 &&
                  modem.wifi_n == 9 + 7 + sizeof(tail) && memcmp(modem.wifi_tlvs + 16, tail, sizeof(tail)) == 0 &&
                  has(said, said_n, "wifi calling: that was told in full: a station, connected, the default route\n"));
            /* the modem asks for a link on client 2 (mux 19, IPv4) */
            memset(pk5, 0, sizeof(pk5));
            size = 7 + 7 + 7 + 5 + 7;
            pk5[0] = 3;
            pk5[1] = 1;
            p32(pk5 + 4, size);
            pk5[8] = 3;
            pk5[10] = 0x31;
            pk5[12] = 1;
            pk5[14] = 0x0a;
            pk5[15] = 0x40;
            m[0] = 4;
            m[1] = 21;
            m[3] = 0x8e;
            m[5] = (uint8_t)(size - 7);
            m[7] = 0x01;
            m[8] = 4;
            p32(m + 10, 1);
            m[14] = 0x02;
            m[15] = 4;
            p32(m + 17, 0x55667788);
            m[21] = 0x10;
            m[22] = 2;
            m[24] = 0x20;
            m[25] = 0x80;
            m[26] = 0x12;
            m[27] = 4;
            p32(m + 29, 10u << 24 | 5);
            mdm_qrtr_packet(&qrtr, pk5, 16 + ((size + 3) & ~3u));
            pipe_got_n = 0;
            CHECK(events_take(p) && pipe_got_n == 1 && pipe_got[0].kind == MDM_PIPE_QMI && pipe_got[0].link == 2 &&
                  pipe_got[0].n == 2 + size - 7 && pipe_got[0].d[0] == 0x8e && pipe_got[0].d[1] == 0 &&
                  memcmp(pipe_got[0].d + 2, m + 7, size - 7) == 0 && modem.rev_dones == 0);
            CHECK(has(
                said, said_n,
                "client 2 (mux 19, IPv4): status 1, technology 0x8020, shared -1, IPv4 given, IPv6 none; handed to the program\n"));
            /* the program's answer, "it works" */
            pipe_write(MDM_PIPE_QMI, 2, done, sizeof(done));
            pipe_got_n = 0;
            CHECK(pipe_step(p) && modem.rev_dones == 1 && modem.rev_done_result == 1 &&
                  modem.rev_done_txn == 0x55667788 && modem.rev_done_from == MDM_QRTR_REV + 2 && rev_works == 1 &&
                  qrtr.client == MDM_QRTR_CLIENT && !qrtr.carry && !pipe_step(p));
            CHECK(
                pipe_got_n == 1 && pipe_got[0].kind == MDM_PIPE_ANSWER && pipe_got[0].link == 2 &&
                pipe_got[0].n == 4 + 7 && pipe_got[0].d[0] == 0x90 && pipe_got[0].d[2] == 0 &&
                pipe_got[0].d[4] == 0x02 &&
                has(said, said_n,
                    "wifi calling: reverse client 2: the program's answer to the modem, \"it works\": result 0 error 0\n"));
            /* the keys: to the program, and nowhere else */
            rec[0] = 0x8f;
            rec[1] = 0;
            pipe_write(MDM_PIPE_QMI, 2, rec, 2);
            pipe_got_n = 0;
            CHECK(pipe_step(p) && modem.asked[1][0x8f] == 1 && pipe_got_n == 1 && pipe_got[0].kind == MDM_PIPE_ANSWER &&
                  pipe_got[0].d[0] == 0x8f && has(pipe_got[0].d, pipe_got[0].n, "KEYKEYKEYKEYKEY!") &&
                  !has(said, said_n, "KEYKEY") && !has(qrtr.reply, sizeof(qrtr.reply), "KEYKEY") &&
                  !has(&r, sizeof(r), "KEYKEY") &&
                  has(said, said_n,
                      "wifi calling: reverse client 2: the tunnel's keys asked for the program: result 0 error 0, "));
            /* another request, a client that is not there, a request while nobody holds the pipe: not passed on */
            odd = pipe_odd;
            rec[0] = 0x20;
            pipe_write(MDM_PIPE_QMI, 2, rec, 2);
            rec[0] = 0x8f;
            pipe_write(MDM_PIPE_QMI, 9, rec, 2);
            CHECK(pipe_step(p) && pipe_odd == odd + 2 && modem.asked[1][0x8f] == 1 && modem.starts == starts);
            pipe_is_held = false;
            pipe_write(MDM_PIPE_QMI, 2, done, sizeof(done));
            CHECK(pipe_step(p) && pipe_odd == odd + 3 && modem.rev_dones == 1);
            pipe_is_held = true;
            /* packets (the hand-over as mdm_run() sets it) */
            data.rev_deliver = rev_deliver;
            data.rev_ctx = (void *)p;
            memset(fr, 0, sizeof(fr));
            fr[1] = MDM_REV_MUX + 1;
            fr[3] = 28;
            fr[4] = 0x45;
            fr[13] = 17;
            fr[26] = 4500 >> 8;
            fr[27] = 4500 & 0xff;
            pipe_got_n = 0;
            carried = data.rev_carried;
            mdm_data_packet(&data, fr, 4 + 28);
            CHECK(data.rev_carried == carried + 1 && pipe_got_n == 1 && pipe_got[0].kind == MDM_PIPE_PACKET &&
                  pipe_got[0].link == MDM_REV_MUX + 1 && pipe_got[0].n == 28 && pipe_got[0].d[0] == 0x45);
            fr[1] = MDM_REV_MUX + MDM_REV_LINKS;
            other = data.other_mux;
            mdm_data_packet(&data, fr, 4 + 28);
            CHECK(data.other_mux == other + 1 && pipe_got_n == 1);
            pipe_write(MDM_PIPE_PACKET, MDM_REV_MUX + 1, fr + 4, 28);
            CHECK(pipe_step(p) && modem.up_frames == up + 1 && modem.up_last_n == 32 &&
                  modem.up_last[1] == MDM_REV_MUX + 1 && modem.up_last[3] == 28 && modem.up_last[4] == 0x45 &&
                  data.rev_back == 1);
            odd = pipe_odd;
            pipe_write(MDM_PIPE_PACKET, MDM_DATA_MUX, fr + 4,
                       28); /* (Windows' own session is not the program's to write on) */
            pipe_write(MDM_PIPE_PACKET, MDM_REV_MUX + MDM_REV_LINKS, fr + 4, 28);
            pipe_write(9, MDM_REV_MUX, fr + 4, 28);
            CHECK(pipe_step(p) && modem.up_frames == up + 1 && pipe_odd == odd + 3);
            { /* a message by IMS over Wi-Fi is answered by the modem only after the network's
                   packet came back through the program: packets go to the modem while the driver waits for that answer. A
                   request of the program's in between is kept for afterwards, and is not lost. */
                static const uint8_t one[12] = {0, 1, 0, 8, 0x81, 1, 2, 3, 4, 0, 0, 0};
                uint64_t t0 = ms_now(p);
                uint32_t reference = 0, keys_read = modem.asked[1][0x8f];
                bool on = modem.sms_on_ims, was = cell.sms_ims;
                modem.sms_waits = modem.sms_on_ims = cell.sms_ims = true;
                rec[0] = 0x8f;
                rec[1] = 0;
                pipe_write(MDM_PIPE_QMI, 2, rec, 2);
                pipe_write(MDM_PIPE_PACKET, MDM_REV_MUX + 1, fr + 4, 28);
                CHECK(op_sms_send(NULL, one, sizeof(one), &reference) == 0 && reference == 0x2a &&
                      ms_now(p) - t0 < 1000 && modem.up_frames == up + 2);
                CHECK(modem.asked[1][0x8f] == keys_read && pipe_step(p) && modem.asked[1][0x8f] == keys_read + 1 &&
                      !pipe_step(p));
                modem.sms_waits = false;
                modem.sms_on_ims = on;
                cell.sms_ims = was;
            }
            /* the program goes away */
            CHECK(!pipe_watch(p) && wifi_state == 1);
            pipe_is_held = false;
            CHECK(!pipe_watch(p) && wifi_state == 1 && modem.wifi_gones == gones);
            pipe_seen = ms_now(p) - 10001;
            CHECK(
                pipe_watch(p) && wifi_state == 2 && !wifi_full && modem.wifi_gones == gones + 1 && !pipe_watch(p) &&
                has(said, said_n,
                    "wifi calling: the program that carries the packets is gone: the modem told that Wi-Fi is gone: result 0 error 0\n"));
            host_platform.pipe_held = NULL;
            host_platform.pipe_give = NULL;
            host_platform.pipe_take = NULL;
            printf(
                "ok (%u reverse clients bound; in full only with the pipe held; %u answer and %u key read passed on, %u records refused; "
                "packets both ways; gone told when the program left)\n",
                modem.rev_binds, modem.rev_dones, modem.asked[1][0x8f], pipe_odd);
        }
        modem.wlan_seen = false;
        host_platform.wifi_take = NULL;
        printf("ok (also told: switch %u, quality %u, capability %u; the systems' changes asked for %u time)\n",
               modem.wifi_switch, modem.wifi_quality, modem.wifi_able, modem.sys_told);
    }
    {
        static const char *const never[] = {ID_DEVICE,     ID_CARD,       ID_SUB,       "00101",    NAME_NET,
                                            APN_WIN,       APN_MODEM,     "wrong.test", "someone",  "something",
                                            "profileuser", "profilepass", ID_CALLER,    "ims.test", "imsapn",
                                            ADDR_IMS,      ID_CALLEE,     "MSGBODY1"};
        for (unsigned i = 0; i < sizeof(never) / sizeof(never[0]); i++) {
            CHECK(!has(said, said_n, never[i]));
            CHECK(!has(&r, sizeof(r), never[i]));
        }
        CHECK(said_n > 500 && has(said, said_n, "15 digits") && has(said, said_n, "19 digits") &&
              has(said, said_n, "with an access point name"));
    }
    CHECK(modem.unknown == 0 && modem.asked[2][0x24] == 0 && modem.asked[11][0x26] == 0 && modem.asked[11][0x47] == 0);

    /* a modem that stops answering: a query is still answered, with what was known; nothing hangs for long */
    modem.silent = true;
    {
        uint64_t t0 = ms_now(p);
        info = w_command(11, 0, NULL, 0, &status, &k);
        CHECK(status == 0 && ms_now(p) - t0 < 8000);
        /* that answer waited for nothing; and while the modem is awaited, Windows' questions are answered, up to
           the first that needs the modem, which is held with those behind it, in order */
        CHECK(ms_now(p) - t0 < 100);
        from_count = 0;
        uint8_t rq2[4] = {1, 0, 0, 0};
        w_send(3, 11, 0, NULL, 0);
        w_send(3, 9, 0, NULL, 0);
        w_send(3, 3, 1, rq2, 4);
        w_send(3, 11, 0, NULL, 0);
        CHECK(qmi_at(p, 3, 0x0024, NULL, 0, 1200, false) == ETIMEDOUT && from_count == 2 && windows[0].held_n == 52 &&
              to_head - to_tail == 1);
        CHECK(get_le32(from_driver[0] + 8) == tid - 3 && get_le32(from_driver[1] + 8) == tid - 2 &&
              get_le32(from_driver[0] + 40) == 0);
        CHECK(has(said, said_n, "qmi: service 3 message 0x0024: no answer after 12"));
    }
    modem.silent = false;
    from_count = 0;
    CHECK(mbim_poll(p, &r));
    CHECK(!windows[0].held_n && to_head == to_tail);
    {
        /* both answered; the question behind the command may come first: it is answered while the command is carried
         * out */
        unsigned set = 0, question = 0;
        for (uint32_t i = 0; i < from_count; i++) {
            set += get_le32(from_driver[i]) == 0x80000003u && get_le32(from_driver[i] + 8) == tid - 1 &&
                   get_le32(from_driver[i] + 36) == 3;
            question += get_le32(from_driver[i]) == 0x80000003u && get_le32(from_driver[i] + 8) == tid &&
                        get_le32(from_driver[i] + 36) == 11;
        }
        CHECK(set == 1 && question == 1);
    }

    /* the end of mdm_run(), as its last lines do it; then no modem: OPEN is refused until the driver stops */
    session_down(p, &r, true);
    memset(&cell, 0, sizeof(cell));
    mdm_mbim_init(&mbim, &cell, &cell_ops);
    host_platform.stopping = stopping;
    stop_in = 3;
    w_send(1, 0, 0, NULL, 0);
    from_count = 0;
    mdm_idle(&r, p);
    CHECK(from_count == 1 && get_le32(from_driver[0]) == 0x80000001u && get_le32(from_driver[0] + 12) == 2 &&
          r.mbim_opens == 1 && r.mbim_open == 0);
    printf("PASS test_cell (%u QMI card-file reads, %u provisions, %u starts, %u stops)\n", modem.files,
           modem.provisions, modem.starts, modem.stops);
    return 0;
}
