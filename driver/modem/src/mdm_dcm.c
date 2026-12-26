/* SPDX-License-Identifier: APSL-2.0 */
/*
 * The "IMS data" QMI service (QMI IMS DCM, 0x302), ported from the same phone's XNU path. This modem's IMS runs
 * "hybrid": its connection manager is the CLIENT of a service the application processor must host (Android:
 * imsdatadaemon). With no such service it gives its "ims" network up again every 5 s and never registers: no VoLTE,
 * so no call reaches the phone.
 *
 * Requests and their answers, as measured on this phone under XNU:
 *   0x20 PDP_ACTIVATE_REQ    TLV 0x01: the access point's name (a length byte and its letters), then four 32-bit words:
 *                            its type, the radio technology, the family (0 IPv4, 1 IPv6), the profile; TLV 0x10 a
 *                            sequence number; TLV 0x12 a word. Answer: success, TLV 0x10 the PDP's number, 0x11 the
 *                            sequence number, 0x12 the word. mdm_run's thread then starts that profile's network on a
 *                            QMI client of its own and mdm_dcm_indicate() says how it went.
 *   0x21 PDP_DEACTIVATE_REQ  answer: success, TLV 0x10 the PDP's number. mdm_run's thread then ends the network, and
 *                            mdm_dcm_closed() says so .
 *   0x22 GET_IP_ADDRESS      answer: success; the address follows as an indication.
 *   0x2e                     answer: success, TLV 0x10 = 0x5f.
 *   the others (0x23, 0x33, 0x34 were seen)  answer: success.
 * The indication 0x20 needs TLV 0x12 with the request's own word: without it this modem drops the indication silently.
 * Interface: Qualcomm's public ip_multimedia_subsystem_dcm_v01.h and the public imsd write-up (facts only).
 * The access point's name and the address are never logged: their lengths are.
 * IPv6 too, as Android's daemon answers it (family 1, the address as inet_ntop writes it). Over
 * Wi-Fi this modem's IMS asked for IPv6 only; over LTE another card's asked for IPv4. The technology was 2 both times.
 * A network given up has to be really ended, and the modem told so with the indication 0x20 without an address, as
 * Android's daemon does. When it is only answered, the modem's IMS waits for the end for good and never registers
 * again.
 */
#include "mdm.h"
#include "mdm_qrtr.h"
#include "mdm_dcm.h"

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

void mdm_dcm_init(struct mdm_dcm *d, const struct mdm_platform *p, struct mdm_qrtr *q, uint32_t instance)
{
    memset(d, 0, sizeof(*d));
    d->p = p;
    d->q = q;
    d->from = instance ? MDM_DCM_PORT2 : MDM_DCM_PORT;
    d->pdp = instance ? MDM_DCM_PDP2 : MDM_DCM_PDP;
}

/* the value of one TLV of a message's body, or NULL */
static const uint8_t *find_tlv(const uint8_t *b, uint32_t n, uint8_t type, uint32_t *length)
{
    for (uint32_t at = 0; at + 3 <= n;) {
        uint32_t l = (uint32_t)(b[at + 1] | b[at + 2] << 8);
        if (at + 3 + l > n)
            break;
        if (b[at] == type) {
            *length = l;
            return b + at + 3;
        }
        at += 3 + l;
    }
    return NULL;
}

void mdm_dcm_packet(struct mdm_dcm *d, uint32_t node, uint32_t port, const uint8_t *m, uint32_t size)
{
    uint8_t r[7 + 7 + 18];
    uint32_t tl, n = 7, l = 0;
    uint16_t message;
    const uint8_t *v;
    int e;

    if (size < 7)
        return;
    message = (uint16_t)(m[3] | m[4] << 8);
    tl = (uint32_t)(m[5] | m[6] << 8);
    if (7 + tl > size)
        tl = size - 7;
    if (m[0] != 0) { /* (not a request: nothing to answer) */
        if (d->said++ < 40)
            mdm_say(d->p, "dcm: type %u message %#06x of %u bytes from node %u port %#x: not a request", m[0], message,
                    7 + tl, node, port);
        return;
    }
    d->node = node;
    d->port = port;
    d->requests++;
    r[0] = 2;
    memcpy(r + 1, m + 1, 4); /* the request's transaction and message */
    r[n++] = 0x02;           /* the result: success */
    r[n++] = 4;
    r[n++] = 0;
    put_le32(r + n, 0);
    n += 4;
    if (message == 0x002e) {
        static const uint8_t more[7] = {0x10, 0x04, 0x00, 0x5f, 0, 0, 0};
        memcpy(r + n, more, sizeof(more));
        n += sizeof(more);
    } else if (message == 0x0020) {
        /* (without the request's TLVs: sequence 100 and word 1, the values Android's daemon was seen to answer) */
        uint8_t more[18] = {0x10, 0x01, 0x00, d->pdp, 0x11, 0x04, 0x00, 100, 0, 0, 0, 0x12, 0x04, 0x00, 1, 0, 0, 0};
        uint32_t name = 0, type = 0, technology = 0, mark[2] = {0xff, 0xff};
        d->sequence = 100;
        d->word12 = 1;
        d->family = d->profile = 0;
        if ((v = find_tlv(m + 7, tl, 0x10, &l)) && l == 4)
            d->sequence = get_le32(v);
        if ((v = find_tlv(m + 7, tl, 0x12, &l)) && l == 4)
            d->word12 = get_le32(v);
        for (uint32_t i = 0; i < 2; i++) /* (the card's marks, as numbers: which card asks) */
            if ((v = find_tlv(m + 7, tl, i ? 0x13 : 0x11, &l)) && l >= 1)
                mark[i] = v[0];
        if ((v = find_tlv(m + 7, tl, 0x01, &l)) && l >= 17 && l >= 1u + v[0] + 16) {
            const uint8_t *w = v + 1 + v[0];
            name = v[0];
            type = get_le32(w);
            technology = get_le32(w + 4);
            d->family = get_le32(w + 8);
            d->profile = get_le32(w + 12);
        }
        put_le32(more + 7, d->sequence);
        put_le32(more + 14, d->word12);
        memcpy(r + n, more, sizeof(more));
        n += sizeof(more);
        d->activations++;
        d->activate = true; /* (a network still to be ended is ended first) */
        if (d->activations <= 8)
            mdm_say(d->p,
                    "dcm: the modem's IMS asks for its network (%u so far): an access point name of %u letters, "
                    "type %u, technology %u, IPv%u, profile %u; card %u, mark %u, service %u",
                    d->activations, name, type, technology, d->family == 1 ? 6 : 4, d->profile & 0xffff, mark[0],
                    mark[1], d->from == MDM_DCM_PORT2);
    } else if (message == 0x0021) {
        const uint8_t more[4] = {0x10, 0x01, 0x00, d->pdp};
        memcpy(r + n, more, sizeof(more));
        n += sizeof(more);
        d->close = true;
        d->activate = d->address = false;
        d->deactivations++;
        if (d->deactivations <= 8)
            mdm_say(d->p, "dcm: the modem's IMS gives its network up (%u so far)", d->deactivations);
    } else if (message == 0x0022) {
        d->address = true;
    }
    r[5] = (uint8_t)(n - 7);
    r[6] = 0;
    e = mdm_qrtr_send_data(d->q, d->from, node, port, r, n);
    if (d->said++ < 40)
        mdm_say(d->p, "dcm: request %#06x of %u bytes from node %u port %#x answered with %u bytes: %d", message,
                7 + tl, node, port, n, e);
}

void mdm_dcm_request(struct mdm_dcm *first, struct mdm_dcm *second, uint32_t to, uint32_t node, uint32_t port,
                     const uint8_t *m, uint32_t size)
{
    struct mdm_dcm *d = first;
    uint32_t tl, l = 0;
    const uint8_t *v = NULL;
    if (second && size >= 7 && m[0] == 0) {
        uint16_t message = (uint16_t)(m[3] | m[4] << 8);
        tl = (uint32_t)(m[5] | m[6] << 8);
        if (7 + tl > size)
            tl = size - 7;
        if (message == 0x0020)
            d = (v = find_tlv(m + 7, tl, 0x11, &l)) && l >= 1 && v[0] == 1 ? second : first;
        else if (message == 0x0021 || message == 0x0022)
            d = (v = find_tlv(m + 7, tl, 0x01, &l)) && l >= 1 && v[0] == second->pdp ? second : first;
    }
    d->from = to; /* (answered from the port it was asked at, and the indications go from there too) */
    mdm_dcm_packet(d, node, port, m, size);
}

/* an IPv6 address in its usual short text: the longest run of two or more zero groups becomes "::" */
void mdm_dcm_ipv6(struct mdm_dcm *d, const uint8_t a[16])
{
    static const char hex[] = "0123456789abcdef";
    uint32_t n = 0, best = 8, most = 1;

    for (uint32_t i = 0; i < 8; i++) {
        uint32_t run = 0;
        while (i + run < 8 && !a[2 * (i + run)] && !a[2 * (i + run) + 1])
            run++;
        if (run > most) {
            most = run;
            best = i;
        }
        i += run;
    }
    for (uint32_t i = 0; i < 8; i++) {
        uint32_t v = (uint32_t)a[2 * i] << 8 | a[2 * i + 1], shift = 12;
        if (i == best) {
            d->text[n++] = ':';
            if (i + most == 8)
                d->text[n++] = ':';
            i += most - 1;
            continue;
        }
        if (i)
            d->text[n++] = ':';
        while (shift && !(v >> shift))
            shift -= 4;
        for (;; shift -= 4) {
            d->text[n++] = hex[v >> shift & 15];
            if (!shift)
                break;
        }
    }
    d->text[n] = 0;
}

/* how: 0 the network's start or, with no address, its failure; 1 its address again; 2 its end */
static int send_indication(struct mdm_dcm *d, unsigned how)
{
    bool activate = how != 1;
    uint8_t ind[7 + 4 + 7 + 7 + 8 + sizeof(d->text) + 7];
    uint32_t n = 7, al = (uint32_t)strlen(d->text);
    int e;

    if (!d->port)
        return ENOENT_MDM;
    ind[0] = 4; /* an indication: transaction 0 */
    ind[1] = ind[2] = 0;
    ind[3] = activate ? 0x20 : 0x22;
    ind[4] = 0;
    ind[n++] = 0x01;
    ind[n++] = 1;
    ind[n++] = 0;
    ind[n++] = d->pdp;
    if (activate) {
        /* how the start went: success, or failure with "call failed" (14); of an end Android's daemon says 0 and 13 */
        ind[n++] = 0x02;
        ind[n++] = 4;
        ind[n++] = 0;
        ind[n++] = al || how == 2 ? 0 : 1;
        ind[n++] = 0;
        ind[n++] = al ? 0 : how == 2 ? 13 : 14;
        ind[n++] = 0;
        ind[n++] = 0x10;
        ind[n++] = 4;
        ind[n++] = 0;
        put_le32(ind + n, d->sequence);
        n += 4;
    }
    if (al) {
        ind[n++] = activate ? 0x11 : 0x10;
        ind[n++] = (uint8_t)(5 + al);
        ind[n++] = 0;
        put_le32(ind + n, d->family == 1);
        n += 4;
        ind[n++] = (uint8_t)al;
        memcpy(ind + n, d->text, al);
        n += al;
    }
    if (activate) {
        ind[n++] = 0x12;
        ind[n++] = 4;
        ind[n++] = 0;
        put_le32(ind + n, d->word12);
        n += 4;
    }
    ind[5] = (uint8_t)(n - 7);
    ind[6] = 0;
    e = mdm_qrtr_send_data(d->q, d->from, d->node, d->port, ind, n);
    memset(ind, 0, sizeof(ind));
    d->indications++;
    return e;
}

int mdm_dcm_indicate(struct mdm_dcm *d, bool activate) { return send_indication(d, activate ? 0 : 1); }

int mdm_dcm_closed(struct mdm_dcm *d)
{
    memset(d->text, 0, sizeof(d->text));
    return send_indication(d, 2);
}
